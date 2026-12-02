#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <csilk/core/sys_io.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"
#include "modules/mq/mq_internal.h"

static void
test_mq_monitoring_logic(void)
{
    printf("Testing MQ real-time monitoring logic...\n");

    csilk_mq_t* mq = _csilk_mq_new(csilk_io_default_loop());

    /* Register 5 mock contexts to exercise capacity growth and unregistration. */
    csilk_ctx_t* ctxs[5];
    for (int i = 0; i < 5; i++) {
        ctxs[i] = csilk_test_ctx_new();
        assert(ctxs[i] != nullptr);
        csilk_mq_register_monitor(mq, ctxs[i]);
    }
    assert(csilk_ctx_get_mq(ctxs[0]) == nullptr);
    csilk_mq_register_monitor(nullptr, ctxs[0]);
    csilk_mq_register_monitor(mq, nullptr);
    csilk_mq_unregister_monitor(nullptr, ctxs[0]);
    csilk_mq_unregister_monitor(mq, nullptr);

    csilk_mq_publish(mq, "test.topic", (uint8_t*)"payload", 7);
    csilk_io_run((csilk_io_loop_t*)csilk_io_default_loop(), CSILK_IO_RUN_NOWAIT);

    csilk_mq_unregister_monitor(mq, ctxs[2]);
    csilk_mq_unregister_monitor(mq, ctxs[0]);

    _csilk_mq_free(mq);
    csilk_io_run((csilk_io_loop_t*)csilk_io_default_loop(), CSILK_IO_RUN_NOWAIT);
    for (int i = 0; i < 5; i++) {
        csilk_test_ctx_free(ctxs[i]);
    }
    printf("test_mq_monitoring_logic: PASS\n");
}

int
main()
{
    test_mq_monitoring_logic();
    return 0;
}
