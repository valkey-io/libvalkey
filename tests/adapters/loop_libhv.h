/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_LIBHV_H
#define CT_ADAPTERS_LOOP_LIBHV_H

#include "adapters/libhv.h"

static const char *loop_name = "libhv";
static const int loop_has_timers = 1;
static hloop_t *hvloop;
static htimer_t *hvguard;

static void loop_init(void) { hvloop = hloop_new(0); }
static void loop_free(void) { hloop_free(&hvloop); }
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseLibhv(o, hvloop);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyLibhvAttach(ac, hvloop);
}
static void loop_stop(void) { hloop_stop(hvloop); }

static void guard_cb(htimer_t *t) {
    UNUSED(t);
    hvguard = NULL; /* A timer with one repeat is deleted after it fires. */
    loop_timed_out = 1;
    loop_stop();
}

static void loop_run(int max_ms) {
    loop_timed_out = 0;
    hvguard = htimer_add(hvloop, guard_cb, (uint32_t)max_ms, 1);
    hloop_run(hvloop);
    if (hvguard != NULL)
        htimer_del(hvguard);
}

#endif /* CT_ADAPTERS_LOOP_LIBHV_H */
