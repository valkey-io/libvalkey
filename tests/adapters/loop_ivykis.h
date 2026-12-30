/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_IVYKIS_H
#define CT_ADAPTERS_LOOP_IVYKIS_H

#include "adapters/ivykis.h"

static const char *loop_name = "ivykis";
static const int loop_has_timers = 0;
/* ivykis has one event loop per thread, so it is initialized only once. */
static int ivykis_initialized;

static void loop_init(void) {
    if (!ivykis_initialized) {
        iv_init();
        ivykis_initialized = 1;
    }
}
static void loop_free(void) {}
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseIvykis(o);
}
static int loop_attach(valkeyAsyncContext *ac) { return valkeyIvykisAttach(ac); }
static void loop_stop(void) { iv_quit(); }

static void guard_cb(void *cookie) {
    UNUSED(cookie);
    loop_timed_out = 1;
    loop_stop();
}

static void loop_run(int max_ms) {
    struct iv_timer guard;
    loop_timed_out = 0;
    IV_TIMER_INIT(&guard);
    iv_validate_now();
    guard.expires = iv_now;
    guard.expires.tv_sec += max_ms / 1000;
    guard.expires.tv_nsec += (long)(max_ms % 1000) * 1000000;
    if (guard.expires.tv_nsec >= 1000000000) {
        guard.expires.tv_sec++;
        guard.expires.tv_nsec -= 1000000000;
    }
    guard.handler = guard_cb;
    iv_timer_register(&guard);
    iv_main();
    if (iv_timer_registered(&guard))
        iv_timer_unregister(&guard);
}

#endif /* CT_ADAPTERS_LOOP_IVYKIS_H */
