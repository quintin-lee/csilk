#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "csilk/csilk.h"
#include "csilk/reflection/reflect.h"
#include "csilk/test/test.h"

// Mock handler
void
dummy_handler(csilk_ctx_t* c)
{
    csilk_status(c, CSILK_STATUS_OK);
}

#define NUM_THREADS 5
#define LOGS_PER_THREAD 10

void*
thread_func(void* arg)
{
    int id = *(int*)arg;
    for (int i = 0; i < LOGS_PER_THREAD; i++) {
        CSILK_LOG_I("Thread %d: log message %d", id, i);
        usleep(1000); // 1ms
    }
    return nullptr;
}

int
main()
{
    printf("Initializing logger...\n");
    csilk_log_config_t cfg = {.level = CSILK_LOG_TRACE, // Set to TRACE to see all
                              .file_path = nullptr,
                              .max_file_size = 0,
                              .use_colors = -1};
    assert(csilk_log_init(cfg) == 0);

    // 1. Test all levels
    printf("Testing all log levels...\n");
    CSILK_LOG_T("This is a TRACE message");
    CSILK_LOG_D("This is a DEBUG message");
    CSILK_LOG_I("This is an INFO message");
    CSILK_LOG_W("This is a WARN message");
    CSILK_LOG_E("This is an ERROR message");
    CSILK_LOG_F("This is a FATAL message");

    // 2. Test basic middleware logging
    csilk_ctx_t* c = csilk_test_ctx_new();
    csilk_test_ctx_set_request(c, "GET", "/test");
    csilk_handler_t handlers[] = {csilk_logger_handler, dummy_handler, nullptr};
    csilk_test_ctx_set_handlers(c, handlers);

    printf("Testing middleware logging...\n");
    csilk_next(c);
    assert(csilk_ctx_get_status(c) == CSILK_STATUS_OK);
    csilk_test_ctx_free(c);

    // 2. Test multi-threaded logging
    printf("Testing multi-threaded logging...\n");
    pthread_t threads[NUM_THREADS];
    int       thread_ids[NUM_THREADS];

    for (int i = 0; i < NUM_THREADS; i++) {
        thread_ids[i] = i;
        pthread_create(&threads[i], nullptr, thread_func, &thread_ids[i]);
    }

    for (int i = 0; i < NUM_THREADS; i++) {
        pthread_join(threads[i], nullptr);
    }

    // 3. Test logging to file & rotation
    printf("Testing file logging & rotation...\n");
    csilk_log_close();
    const char* log_file = "test.log";

    csilk_log_config_t rot_cfg = {.level = CSILK_LOG_INFO,
                                  .file_path = log_file,
                                  .max_file_size = 100, // Very small for rotation test
                                  .use_colors = 0};
    assert(csilk_log_init(rot_cfg) == 0);

    CSILK_LOG_I("Message 1: This is a test message to trigger rotation.");
    CSILK_LOG_I("Message 2: This should be in a rotated file if size exceeded.");

    csilk_log_close();

    // Verify file existence
    struct stat st;
    assert(stat(log_file, &st) == 0);
    assert(stat("test.log.1", &st) == 0); // Rotation should have happened

    remove(log_file);
    remove("test.log.1");

    // 4. Test JSON structured middleware logging (decoupled from reflection)
    printf("Testing JSON middleware logging...\n");
    assert(csilk_reflect_find("csilk_req_log_t") == nullptr);

    const char*        json_log_file = "test_json.log";
    csilk_log_config_t json_cfg = {
        .level = CSILK_LOG_INFO,
        .file_path = json_log_file,
        .max_file_size = 0,
        .use_colors = 0,
        .json_format = 1,
    };
    assert(csilk_log_init(json_cfg) == 0);

    csilk_ctx_t* jc = csilk_test_ctx_new();
    csilk_test_ctx_set_request(jc, "GET", "/test-json");
    csilk_handler_t jhandlers[] = {csilk_logger_handler, dummy_handler, nullptr};
    csilk_test_ctx_set_handlers(jc, jhandlers);
    csilk_next(jc);
    assert(csilk_ctx_get_status(jc) == CSILK_STATUS_OK);
    csilk_test_ctx_free(jc);

    csilk_log_close();

    FILE* jf = fopen(json_log_file, "r");
    assert(jf != nullptr);
    char   jbuf[4096];
    size_t nread = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
    fclose(jf);
    jbuf[nread] = '\0';
    assert(strstr(jbuf, "\"method\":\"GET\"") != nullptr);
    assert(strstr(jbuf, "\"path\":\"/test-json\"") != nullptr);
    assert(strstr(jbuf, "\"status\":200") != nullptr);
    assert(strstr(jbuf, "\"duration\"") != nullptr);
    assert(strstr(jbuf, "\"remote_addr\"") != nullptr);
    remove(json_log_file);

    printf("test_logger: PASS\n");
    return 0;
}
