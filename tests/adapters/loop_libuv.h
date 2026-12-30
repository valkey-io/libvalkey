/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_LIBUV_H
#define CT_ADAPTERS_LOOP_LIBUV_H

#include "adapters/libuv.h"

static const char *loop_name = "libuv";
static const int loop_has_timers = 1;
static uv_loop_t uvloop;

static void loop_init(void) { uv_loop_init(&uvloop); }
static void loop_free(void) {
    /* Let the adapter's closed handles finish before closing the loop. */
    uv_run(&uvloop, UV_RUN_DEFAULT);
    int rc = uv_loop_close(&uvloop);
    ASSERT_MSG(rc == 0, "libuv loop still has open handles");
}
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseLibuv(o, &uvloop);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyLibuvAttach(ac, &uvloop);
}
static void loop_stop(void) { uv_stop(&uvloop); }

static void guard_cb(uv_timer_t *t) {
    UNUSED(t);
    loop_timed_out = 1;
    loop_stop();
}

static void loop_run(int max_ms) {
    uv_timer_t guard;
    loop_timed_out = 0;
    uv_timer_init(&uvloop, &guard);
    uv_timer_start(&guard, guard_cb, (uint64_t)max_ms, 0);
    uv_run(&uvloop, UV_RUN_DEFAULT);
    uv_close((uv_handle_t *)&guard, NULL);
    uv_run(&uvloop, UV_RUN_NOWAIT); /* Completes the close of guard. */
}

#endif /* CT_ADAPTERS_LOOP_LIBUV_H */
