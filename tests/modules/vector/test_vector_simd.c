#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/drivers/vector.h"

void* _csilk_aligned_alloc(size_t alignment, size_t size);
void  _csilk_aligned_free(void* ptr);
float _csilk_simd_cosine_distance(const float* a, const float* b, size_t dim);
float _csilk_simd_l2_distance(const float* a, const float* b, size_t dim);
float _csilk_simd_dot_product(const float* a, const float* b, size_t dim);

static void
test_simd_aligned_alloc_and_distance(void)
{
    size_t dim = 128;
    float* v1 = (float*)_csilk_aligned_alloc(32, dim * sizeof(float));
    float* v2 = (float*)_csilk_aligned_alloc(32, dim * sizeof(float));

    assert(v1 != nullptr);
    assert(v2 != nullptr);
    assert(((uintptr_t)v1 % 32) == 0);
    assert(((uintptr_t)v2 % 32) == 0);

    for (size_t i = 0; i < dim; i++) {
        v1[i] = 1.0f;
        v2[i] = (i % 2 == 0) ? 1.0f : 0.0f;
    }

    float cos_dist = _csilk_simd_cosine_distance(v1, v2, dim);
    assert(cos_dist >= 0.0f && cos_dist <= 1.0f);

    float l2_dist = _csilk_simd_l2_distance(v1, v2, dim);
    assert(l2_dist > 0.0f);

    float dot_dist = _csilk_simd_dot_product(v1, v2, dim);
    assert(dot_dist < 0.0f);

    _csilk_aligned_free(v1);
    _csilk_aligned_free(v2);
    printf("test_simd_aligned_alloc_and_distance passed\n");
}

static void
test_simd_edge_and_tail_dimensions(void)
{
    float dummy[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    /* Guard cases */
    assert(_csilk_simd_cosine_distance(nullptr, dummy, 4) == 1.0f);
    assert(_csilk_simd_cosine_distance(dummy, nullptr, 4) == 1.0f);
    assert(_csilk_simd_cosine_distance(dummy, dummy, 0) == 1.0f);
    assert(_csilk_simd_l2_distance(nullptr, dummy, 4) == 0.0f);
    assert(_csilk_simd_l2_distance(dummy, dummy, 0) == 0.0f);
    assert(_csilk_simd_dot_product(nullptr, dummy, 4) == 0.0f);
    assert(_csilk_simd_dot_product(dummy, dummy, 0) == 0.0f);

    /* Zero-norm vector */
    float zeros[11] = {0};
    float ones[11];
    float neg[11];
    for (size_t i = 0; i < 11; i++) {
        ones[i] = 1.0f;
        neg[i] = -1.0f;
    }
    assert(_csilk_simd_cosine_distance(zeros, ones, 11) == 1.0f);
    assert(fabsf(_csilk_simd_cosine_distance(ones, ones, 11)) < 1e-5f);
    assert(fabsf(_csilk_simd_cosine_distance(ones, neg, 11) - 2.0f) < 1e-5f);

    /* Tail / non-AVX2-multiple dims */
    const size_t dims[] = {1, 3, 7, 15, 33};
    for (size_t k = 0; k < sizeof(dims) / sizeof(dims[0]); k++) {
        size_t d = dims[k];
        float* a = calloc(d, sizeof(float));
        float* b = calloc(d, sizeof(float));
        assert(a && b);
        for (size_t i = 0; i < d; i++) {
            a[i] = (float)(i + 1);
            b[i] = (float)(i + 2);
        }
        assert(_csilk_simd_cosine_distance(a, b, d) >= 0.0f);
        assert(_csilk_simd_l2_distance(a, b, d) > 0.0f);
        assert(_csilk_simd_dot_product(a, b, d) < 0.0f);
        free(a);
        free(b);
    }

    printf("test_simd_edge_and_tail_dimensions passed\n");
}

int
main(void)
{
    test_simd_aligned_alloc_and_distance();
    test_simd_edge_and_tail_dimensions();
    printf("All test_vector_simd tests passed successfully!\n");
    return 0;
}
