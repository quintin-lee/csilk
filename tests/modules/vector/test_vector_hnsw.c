#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "csilk/drivers/vector.h"

typedef struct csilk_hnsw_index_s csilk_hnsw_index_t;
csilk_hnsw_index_t*               _csilk_hnsw_index_new(size_t dim, int metric);
void                              _csilk_hnsw_index_free(csilk_hnsw_index_t* index);
int _csilk_hnsw_insert(csilk_hnsw_index_t* index, const char* doc_id, const float* vector);
int _csilk_hnsw_search(csilk_hnsw_index_t* index,
                       const float*        query_vector,
                       size_t              top_k,
                       char***             out_doc_ids,
                       float**             out_scores,
                       size_t*             out_count);
int _csilk_hnsw_save(const csilk_hnsw_index_t* index, const char* filepath);
csilk_hnsw_index_t* _csilk_hnsw_load(const char* filepath);
csilk_hnsw_index_t* _csilk_hnsw_mmap_open(const char* filepath);

static void
test_hnsw_index_insertion_and_search(void)
{
    size_t              dim = 64;
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(dim, 0);
    assert(idx != nullptr);

    float* v1 = calloc(dim, sizeof(float));
    float* v2 = calloc(dim, sizeof(float));
    float* v3 = calloc(dim, sizeof(float));

    for (size_t i = 0; i < dim; i++) {
        v1[i] = 1.0f;
        v2[i] = (i % 2 == 0) ? 1.0f : 0.0f;
        v3[i] = -1.0f; /* opposite direction — farthest from v1 */
    }

    /* Insert farthest first, closest last to verify true Top-K ranking */
    assert(_csilk_hnsw_insert(idx, "doc_far", v3) == 0);
    assert(_csilk_hnsw_insert(idx, "doc_2", v2) == 0);
    assert(_csilk_hnsw_insert(idx, "doc_1", v1) == 0);

    char** res_ids = nullptr;
    float* res_scores = nullptr;
    size_t count = 0;

    int res = _csilk_hnsw_search(idx, v1, 2, &res_ids, &res_scores, &count);
    assert(res == 0);
    assert(count == 2);
    assert(res_ids != nullptr);
    assert(strcmp(res_ids[0], "doc_1") == 0);
    assert(strcmp(res_ids[1], "doc_2") == 0);
    assert(res_scores[0] <= res_scores[1]);

    for (size_t i = 0; i < count; i++) {
        free(res_ids[i]);
    }
    free(res_ids);
    free(res_scores);
    free(v1);
    free(v2);
    free(v3);

    _csilk_hnsw_index_free(idx);
    printf("test_hnsw_index_insertion_and_search passed\n");
}

static float
exact_l2_sq(const float* a, const float* b, size_t dim)
{
    float sum = 0.0f;
    for (size_t i = 0; i < dim; i++) {
        float d = a[i] - b[i];
        sum += d * d;
    }
    return sum;
}

static void
test_hnsw_multilayer_recall_and_l2(void)
{
    enum { N = 400, DIM = 32, K = 5 };
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(DIM, 1); /* L2 metric */
    assert(idx != nullptr);

    float*   vectors = calloc((size_t)N * DIM, sizeof(float));
    char     id_buf[32];
    uint64_t seed = 0x123456789abcdef0ULL;

    for (int i = 0; i < N; i++) {
        for (int d = 0; d < DIM; d++) {
            seed ^= seed >> 12;
            seed ^= seed << 25;
            seed ^= seed >> 27;
            float val = (float)((seed * 2685821657736338717ULL) & 0xFFFF) / 65535.0f;
            vectors[(size_t)i * DIM + (size_t)d] = val * 2.0f - 1.0f;
        }
        snprintf(id_buf, sizeof(id_buf), "vec_%d", i);
        assert(_csilk_hnsw_insert(idx, id_buf, &vectors[(size_t)i * DIM]) == 0);
    }

    /* Verify multiple queries against exact brute-force Top-K ground truth. */
    int hits = 0;
    int queries = 10;
    for (int q = 0; q < queries; q++) {
        float query[DIM];
        for (int d = 0; d < DIM; d++) {
            seed ^= seed >> 12;
            seed ^= seed << 25;
            seed ^= seed >> 27;
            float val = (float)((seed * 2685821657736338717ULL) & 0xFFFF) / 65535.0f;
            query[d] = val * 2.0f - 1.0f;
        }

        /* Exact best match */
        int   best_idx = 0;
        float best_d = exact_l2_sq(query, &vectors[0], DIM);
        for (int i = 1; i < N; i++) {
            float d = exact_l2_sq(query, &vectors[(size_t)i * DIM], DIM);
            if (d < best_d) {
                best_d = d;
                best_idx = i;
            }
        }
        snprintf(id_buf, sizeof(id_buf), "vec_%d", best_idx);

        char** res_ids = nullptr;
        float* res_scores = nullptr;
        size_t count = 0;
        assert(_csilk_hnsw_search(idx, query, K, &res_ids, &res_scores, &count) == 0);
        assert(count == K);
        for (size_t i = 0; i < count; i++) {
            if (i > 0) {
                assert(res_scores[i - 1] <= res_scores[i]);
            }
            if (strcmp(res_ids[i], id_buf) == 0) {
                hits++;
            }
            free(res_ids[i]);
        }
        free(res_ids);
        free(res_scores);
    }
    assert(hits >= 9);

    /* Also verify top_k > ef_search (ef_search=64, top_k=80). */
    char** res_ids = nullptr;
    float* res_scores = nullptr;
    size_t count = 0;
    assert(_csilk_hnsw_search(idx, &vectors[0], 80, &res_ids, &res_scores, &count) == 0);
    assert(count == 80);
    assert(strcmp(res_ids[0], "vec_0") == 0);
    for (size_t i = 0; i < count; i++) {
        if (i > 0) {
            assert(res_scores[i - 1] <= res_scores[i]);
        }
        free(res_ids[i]);
    }
    free(res_ids);
    free(res_scores);

    free(vectors);
    _csilk_hnsw_index_free(idx);
    printf(
        "test_hnsw_multilayer_recall_and_l2 passed (top-1 in top-%d: %d/%d)\n", K, hits, queries);
}

static void
test_hnsw_save_load_persistence(void)
{
    size_t              dim = 16;
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(dim, 0);
    assert(idx != nullptr);

    float* vectors = calloc(20 * dim, sizeof(float));
    for (int i = 0; i < 20; i++) {
        char doc[32];
        snprintf(doc, sizeof(doc), "doc_%d", i);
        for (size_t d = 0; d < dim; d++) {
            vectors[i * dim + d] = (float)(i * 10 + d);
        }
        assert(_csilk_hnsw_insert(idx, doc, &vectors[i * dim]) == 0);
    }

    char** orig_ids = nullptr;
    float* orig_scores = nullptr;
    size_t orig_count = 0;
    assert(_csilk_hnsw_search(idx, &vectors[0], 3, &orig_ids, &orig_scores, &orig_count) == 0);
    assert(orig_count == 3);

    const char* snap_path = "/tmp/test_hnsw_snapshot.bin";
    remove(snap_path);
    assert(_csilk_hnsw_save(idx, snap_path) == 0);
    _csilk_hnsw_index_free(idx);

    csilk_hnsw_index_t* loaded = _csilk_hnsw_load(snap_path);
    assert(loaded != nullptr);

    char** loaded_ids = nullptr;
    float* loaded_scores = nullptr;
    size_t loaded_count = 0;
    assert(_csilk_hnsw_search(loaded, &vectors[0], 3, &loaded_ids, &loaded_scores, &loaded_count) ==
           0);
    assert(loaded_count == orig_count);

    for (size_t i = 0; i < loaded_count; i++) {
        assert(strcmp(loaded_ids[i], orig_ids[i]) == 0);
        assert(loaded_scores[i] == orig_scores[i]);
        free(orig_ids[i]);
        free(loaded_ids[i]);
    }
    free(orig_ids);
    free(orig_scores);
    free(loaded_ids);
    free(loaded_scores);
    free(vectors);

    _csilk_hnsw_index_free(loaded);
    remove(snap_path);
    printf("test_hnsw_save_load_persistence passed\n");
}

static void
test_hnsw_1000dim_recall_95pct(void)
{
    printf("Testing HNSW 1000x128 recall >95%%...\n");
    enum {
        N = 1000,
        DIM = 128,
        K = 10,
        Q = 20                                               /* queries to verify */
    };
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(DIM, 0); /* cosine */
    assert(idx != nullptr);

    float*   vectors = calloc((size_t)N * DIM, sizeof(float));
    char     id_buf[32];
    uint64_t seed = 0xDEADBEEFCAFEBABEULL;

    for (int i = 0; i < N; i++) {
        for (int d = 0; d < DIM; d++) {
            seed ^= seed >> 12;
            seed ^= seed << 25;
            seed ^= seed >> 27;
            float val = (float)((seed * 2685821657736338717ULL) & 0xFFFF) / 65535.0f;
            vectors[(size_t)i * DIM + (size_t)d] = val * 2.0f - 1.0f;
        }
        /* Normalize for cosine */
        float norm = 0.0f;
        for (int d = 0; d < DIM; d++) {
            norm += vectors[(size_t)i * DIM + (size_t)d] * vectors[(size_t)i * DIM + (size_t)d];
        }
        norm = 1.0f / (float)sqrt((double)norm + 1e-9);
        for (int d = 0; d < DIM; d++) {
            vectors[(size_t)i * DIM + (size_t)d] *= norm;
        }
        snprintf(id_buf, sizeof(id_buf), "v_%04d", i);
        assert(_csilk_hnsw_insert(idx, id_buf, &vectors[(size_t)i * DIM]) == 0);
    }

    /* Query with each of the N vectors and verify the vector itself is in top-K */
    int total_hits = 0;
    int total_checks = 0;
    for (int q = 0; q < Q; q++) {
        int    qi = (q * N) / Q; /* spread queries across the dataset */
        char** res_ids = nullptr;
        float* res_scores = nullptr;
        size_t count = 0;
        assert(_csilk_hnsw_search(
                   idx, &vectors[(size_t)qi * DIM], K, &res_ids, &res_scores, &count) == 0);
        assert(count == K);
        snprintf(id_buf, sizeof(id_buf), "v_%04d", qi);
        int found = 0;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(res_ids[i], id_buf) == 0) {
                found = 1;
                break;
            }
        }
        /* Free every doc_id string regardless of where (or whether) the hit
         * occurred — the early break above leaves the remaining entries
         * un-freed, which LSAN detects as a leak. */
        for (size_t i = 0; i < count; i++) {
            free(res_ids[i]);
        }
        free(res_ids);
        free(res_scores);
        total_hits += found;
        total_checks++;
    }

    float recall = (float)total_hits / (float)total_checks;
    printf("  HNSW 1000x128 recall: %d/%d (%.1f%%)\n", total_hits, total_checks, recall * 100.0f);
    assert(recall >= 0.95f); /* >95% recall requirement */

    free(vectors);
    _csilk_hnsw_index_free(idx);
    printf("test_hnsw_1000dim_recall_95pct passed\n");
}

static void
test_hnsw_mmap_cold_start_and_db_api(void)
{
    printf("Testing HNSW zero-copy mmap cold start & vector db persistence API...\n");
    size_t              dim = 32;
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(dim, 0);
    assert(idx != nullptr);

    float* vectors = calloc(50 * dim, sizeof(float));
    for (int i = 0; i < 50; i++) {
        char doc[32];
        snprintf(doc, sizeof(doc), "doc_mmap_%d", i);
        for (size_t d = 0; d < dim; d++) {
            vectors[i * dim + d] = (float)((i + 1) * 3 + d);
        }
        assert(_csilk_hnsw_insert(idx, doc, &vectors[i * dim]) == 0);
    }

    char** orig_ids = nullptr;
    float* orig_scores = nullptr;
    size_t orig_count = 0;
    assert(_csilk_hnsw_search(idx, &vectors[0], 5, &orig_ids, &orig_scores, &orig_count) == 0);
    assert(orig_count == 5);

    const char* snap_path = "/tmp/test_hnsw_mmap_snapshot.bin";
    remove(snap_path);
    assert(_csilk_hnsw_save(idx, snap_path) == 0);
    _csilk_hnsw_index_free(idx);

    /* 1. Test _csilk_hnsw_mmap_open zero-copy load */
    csilk_hnsw_index_t* mmapped = _csilk_hnsw_mmap_open(snap_path);
    assert(mmapped != nullptr);

    /* Mmapped index is read-only: insert must be rejected */
    float dummy_vec[32] = {0};
    assert(_csilk_hnsw_insert(mmapped, "illegal_insert", dummy_vec) == -1);

    char** mmap_ids = nullptr;
    float* mmap_scores = nullptr;
    size_t mmap_count = 0;
    assert(_csilk_hnsw_search(mmapped, &vectors[0], 5, &mmap_ids, &mmap_scores, &mmap_count) == 0);
    assert(mmap_count == orig_count);

    for (size_t i = 0; i < mmap_count; i++) {
        assert(strcmp(mmap_ids[i], orig_ids[i]) == 0);
        assert(fabsf(mmap_scores[i] - orig_scores[i]) < 1e-5f);
        free(orig_ids[i]);
        free(mmap_ids[i]);
    }
    free(orig_ids);
    free(orig_scores);
    free(mmap_ids);
    free(mmap_scores);

    _csilk_hnsw_index_free(mmapped);

    /* 2. Test high-level csilk_vector_db_new_embedded_mmap and csilk_vector_db_save_embedded */
    csilk_vector_db_t* vdb = csilk_vector_db_new_embedded_mmap(snap_path);
    assert(vdb != nullptr);

    csilk_vector_search_response_t res = {0};
    assert(csilk_vector_db_search(vdb, "default", &vectors[0], dim, 3, &res) == 0);
    assert(res.count == 3);
    assert(res.results != nullptr);
    assert(strcmp(res.results[0].id, "doc_mmap_0") == 0);
    csilk_vector_search_response_free(&res);

    /* Test saving existing db through high-level API */
    const char* snap_path2 = "/tmp/test_hnsw_mmap_snapshot2.bin";
    remove(snap_path2);
    assert(csilk_vector_db_save_embedded(vdb, snap_path2) == 0);

    csilk_vector_db_free(vdb);

    /* Load second snapshot to verify re-saving works */
    csilk_vector_db_t* vdb2 = csilk_vector_db_new_embedded_mmap(snap_path2);
    assert(vdb2 != nullptr);
    csilk_vector_search_response_t res2 = {0};
    assert(csilk_vector_db_search(vdb2, "default", &vectors[0], dim, 3, &res2) == 0);
    assert(res2.count == 3);
    assert(strcmp(res2.results[0].id, "doc_mmap_0") == 0);
    csilk_vector_search_response_free(&res2);
    csilk_vector_db_free(vdb2);

    free(vectors);
    remove(snap_path);
    remove(snap_path2);
    printf("test_hnsw_mmap_cold_start_and_db_api passed\n");
}

static void
test_hnsw_corrupt_snapshot_rejected(void)
{
    /* Craft a minimal truncated/corrupt v2 snapshot header with reversed string/graph
     * offsets and out-of-bounds neighbor/string offsets — both load and mmap_open
     * must reject it cleanly without OOB reads or huge allocations. */
    const char* bad_path = "/tmp/test_hnsw_bad_v2.bin";
    uint8_t     buf[256];
    memset(buf, 0, sizeof(buf));

    uint32_t magic = 0x57534E48U; /* CSILK_HNSW_MAGIC */
    uint32_t ver = 2;
    uint32_t dim = 4;
    uint32_t metric = 0;
    uint32_t m = 8;
    uint32_t ef_c = 16;
    uint32_t ef_s = 16;
    uint32_t enter_id = 0;
    int32_t  max_level = 0;
    uint32_t node_count = 1;
    uint32_t stride = 16;
    FILE*    fp = fopen(bad_path, "wb");
    assert(fp != nullptr);
    uint32_t words[12] = {magic,
                          ver,
                          dim,
                          metric,
                          m,
                          ef_c,
                          ef_s,
                          enter_id,
                          (uint32_t)max_level,
                          node_count,
                          stride,
                          1};
    memset(buf, 0, sizeof(buf));
    memcpy(buf, words, sizeof(words));
    fwrite(buf, 1, sizeof(buf), fp);
    fclose(fp);

    /* Non-existent / corrupt headers return NULL cleanly without crash */
    assert(_csilk_hnsw_load(bad_path) == nullptr);
    assert(_csilk_hnsw_mmap_open(bad_path) == nullptr);

    /* Valid snapshot mutated to invert string_offset > graph_offset (bytes 64..79) must be rejected */
    csilk_hnsw_index_t* idx = _csilk_hnsw_index_new(4, 0);
    assert(idx != nullptr);
    float vec[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    assert(_csilk_hnsw_insert(idx, "n0", vec) == 0);
    assert(_csilk_hnsw_save(idx, bad_path) == 0);
    _csilk_hnsw_index_free(idx);

    FILE* fp2 = fopen(bad_path, "r+b");
    assert(fp2 != nullptr);
    uint8_t raw[128];
    size_t  nr = fread(raw, 1, sizeof(raw), fp2);
    assert(nr == 128);
    /* Set string_offset = 0x00FF.. and graph_offset = 0x00FF.. (out of bounds + underflow) */
    uint64_t bad_str_off = 200;
    uint64_t bad_graph_off = 150;
    memcpy(raw + 64, &bad_str_off, sizeof(bad_str_off));
    memcpy(raw + 72, &bad_graph_off, sizeof(bad_graph_off));
    fseek(fp2, 0, SEEK_SET);
    fwrite(raw, 1, sizeof(raw), fp2);
    fclose(fp2);

    assert(_csilk_hnsw_load(bad_path) == nullptr);
    assert(_csilk_hnsw_mmap_open(bad_path) == nullptr);
    remove(bad_path);
    printf("test_hnsw_corrupt_snapshot_rejected passed\n");
}

static void
test_hnsw_load_v1_legacy_and_error_paths(void)
{
    assert(_csilk_hnsw_load(nullptr) == nullptr);
    assert(_csilk_hnsw_load("/tmp/nonexistent_hnsw_file_xyz.bin") == nullptr);
    assert(_csilk_hnsw_mmap_open(nullptr) == nullptr);
    assert(_csilk_hnsw_mmap_open("/tmp/nonexistent_hnsw_file_xyz.bin") == nullptr);

    /* 1. Empty index (node_count == 0) & dot-product (metric == 2) save/load/mmap */
    {
        char empty_path[] = "/tmp/csilk_hnsw_empty_XXXXXX";
        int  fd = mkstemp(empty_path);
        assert(fd >= 0);
        close(fd);

        csilk_hnsw_index_t* empty_idx = _csilk_hnsw_index_new(4, 2);
        assert(empty_idx != nullptr);
        assert(_csilk_hnsw_save(empty_idx, empty_path) == 0);
        _csilk_hnsw_index_free(empty_idx);

        csilk_hnsw_index_t* loaded_empty = _csilk_hnsw_load(empty_path);
        assert(loaded_empty != nullptr);
        _csilk_hnsw_index_free(loaded_empty);

        csilk_hnsw_index_t* mmap_empty = _csilk_hnsw_mmap_open(empty_path);
        assert(mmap_empty != nullptr);
        _csilk_hnsw_index_free(mmap_empty);
        unlink(empty_path);
    }

    /* 2. Dot-product non-empty index save/load/mmap/search */
    {
        char dot_path[] = "/tmp/csilk_hnsw_dot_XXXXXX";
        int  fd = mkstemp(dot_path);
        assert(fd >= 0);
        close(fd);

        csilk_hnsw_index_t* dot_idx = _csilk_hnsw_index_new(5, 2);
        assert(dot_idx != nullptr);
        float va[5] = {1.0f, 0.5f, 0.25f, 0.0f, 1.0f};
        float vb[5] = {0.1f, 0.1f, 0.1f, 0.0f, 0.1f};
        assert(_csilk_hnsw_insert(dot_idx, "dot_a", va) == 0);
        assert(_csilk_hnsw_insert(dot_idx, "dot_b", vb) == 0);
        assert(_csilk_hnsw_save(dot_idx, dot_path) == 0);
        _csilk_hnsw_index_free(dot_idx);

        csilk_hnsw_index_t* mmap_dot = _csilk_hnsw_mmap_open(dot_path);
        assert(mmap_dot != nullptr);
        char** ids = nullptr;
        float* scores = nullptr;
        size_t cnt = 0;
        assert(_csilk_hnsw_search(mmap_dot, va, 1, &ids, &scores, &cnt) == 0);
        assert(cnt == 1 && strcmp(ids[0], "dot_a") == 0);
        free(ids[0]);
        free(ids);
        free(scores);
        _csilk_hnsw_index_free(mmap_dot);
        unlink(dot_path);
    }

    /* 3. Valid Version 1 legacy binary snapshot load + search */
    char v1_path[] = "/tmp/csilk_hnsw_v1_XXXXXX";
    int  v1_fd = mkstemp(v1_path);
    assert(v1_fd >= 0);
    FILE* fp = fdopen(v1_fd, "wb");
    assert(fp != nullptr);

    uint32_t magic = 0x57534E48U;
    uint32_t ver = 1U;
    uint32_t dim = 4U;
    int32_t  metric = 1;
    uint32_t m = 4U;
    uint32_t ef_c = 16U;
    uint32_t ef_s = 16U;
    uint32_t enter_id = 0U;
    int32_t  max_level = 0;
    uint32_t node_count = 2U;

    fwrite(&magic, sizeof(magic), 1, fp);
    fwrite(&ver, sizeof(ver), 1, fp);
    fwrite(&dim, sizeof(dim), 1, fp);
    fwrite(&metric, sizeof(metric), 1, fp);
    fwrite(&m, sizeof(m), 1, fp);
    fwrite(&ef_c, sizeof(ef_c), 1, fp);
    fwrite(&ef_s, sizeof(ef_s), 1, fp);
    fwrite(&enter_id, sizeof(enter_id), 1, fp);
    fwrite(&max_level, sizeof(max_level), 1, fp);
    fwrite(&node_count, sizeof(node_count), 1, fp);

    const char* names[2] = {"v1_doc0", "v1_doc1"};
    float       vecs[2][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f}
    };
    uint32_t nbs[2] = {1U, 0U};
    for (uint32_t i = 0; i < node_count; i++) {
        int32_t  lvl = 0;
        uint32_t doc_len = (uint32_t)strlen(names[i]);
        uint16_t deg = 1U;
        fwrite(&i, sizeof(i), 1, fp);
        fwrite(&lvl, sizeof(lvl), 1, fp);
        fwrite(&doc_len, sizeof(doc_len), 1, fp);
        fwrite(names[i], 1, doc_len, fp);
        fwrite(vecs[i], sizeof(float), dim, fp);
        fwrite(&deg, sizeof(deg), 1, fp);
        fwrite(&nbs[i], sizeof(uint32_t), 1, fp);
    }
    fclose(fp);

    csilk_hnsw_index_t* v1_idx = _csilk_hnsw_load(v1_path);
    assert(v1_idx != nullptr);
    char** v1_ids = nullptr;
    float* v1_scores = nullptr;
    size_t v1_cnt = 0;
    assert(_csilk_hnsw_search(v1_idx, vecs[0], 2, &v1_ids, &v1_scores, &v1_cnt) == 0);
    assert(v1_cnt == 2 && strcmp(v1_ids[0], "v1_doc0") == 0);
    for (size_t i = 0; i < v1_cnt; i++) {
        free(v1_ids[i]);
    }
    free(v1_ids);
    free(v1_scores);
    _csilk_hnsw_index_free(v1_idx);
    unlink(v1_path);

    /* 4. Reject unknown version, bad magic, and corrupt V1 headers */
    {
        char bad_path[] = "/tmp/csilk_hnsw_badfmt_XXXXXX";
        int  bfd = mkstemp(bad_path);
        assert(bfd >= 0);
        FILE* bfp = fdopen(bfd, "wb");
        assert(bfp != nullptr);
        uint32_t bad_magic = 0x12345678U;
        uint32_t bad_ver = 99U;
        fwrite(&bad_magic, sizeof(bad_magic), 1, bfp);
        fwrite(&bad_ver, sizeof(bad_ver), 1, bfp);
        fclose(bfp);
        assert(_csilk_hnsw_load(bad_path) == nullptr);
        assert(_csilk_hnsw_mmap_open(bad_path) == nullptr);

        bfp = fopen(bad_path, "wb");
        assert(bfp != nullptr);
        fwrite(&magic, sizeof(magic), 1, bfp);
        fwrite(&bad_ver, sizeof(bad_ver), 1, bfp);
        fclose(bfp);
        assert(_csilk_hnsw_load(bad_path) == nullptr);

        /* V1 header with invalid dim == 0 */
        bfp = fopen(bad_path, "wb");
        assert(bfp != nullptr);
        uint32_t zero_dim = 0U;
        fwrite(&magic, sizeof(magic), 1, bfp);
        fwrite(&ver, sizeof(ver), 1, bfp);
        fwrite(&zero_dim, sizeof(zero_dim), 1, bfp);
        fwrite(&metric, sizeof(metric), 1, bfp);
        fwrite(&m, sizeof(m), 1, bfp);
        fwrite(&ef_c, sizeof(ef_c), 1, bfp);
        fwrite(&ef_s, sizeof(ef_s), 1, bfp);
        fwrite(&enter_id, sizeof(enter_id), 1, bfp);
        fwrite(&max_level, sizeof(max_level), 1, bfp);
        fwrite(&node_count, sizeof(node_count), 1, bfp);
        fclose(bfp);
        assert(_csilk_hnsw_load(bad_path) == nullptr);
        unlink(bad_path);
    }

    printf("test_hnsw_load_v1_legacy_and_error_paths passed\n");
}

int
main(void)
{
    test_hnsw_index_insertion_and_search();
    test_hnsw_multilayer_recall_and_l2();
    test_hnsw_save_load_persistence();
    test_hnsw_1000dim_recall_95pct();
    test_hnsw_mmap_cold_start_and_db_api();
    test_hnsw_corrupt_snapshot_rejected();
    test_hnsw_load_v1_legacy_and_error_paths();
    printf("All test_vector_hnsw tests passed successfully!\n");
    return 0;
}
