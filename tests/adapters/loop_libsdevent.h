/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_LIBSDEVENT_H
#define CT_ADAPTERS_LOOP_LIBSDEVENT_H

#include "adapters/libsdevent.h"

static const char *loop_name = "libsdevent";
static const int loop_has_timers = 1;
static sd_event *sdevent;
static int loop_stopped;

static void loop_init(void) {
    int rc = sd_event_new(&sdevent);
    assert(rc >= 0);
}
static void loop_free(void) { sd_event_unref(sdevent); }
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseLibsdevent(o, sdevent);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyLibsdeventAttach(ac, sdevent);
}
static void loop_stop(void) { loop_stopped = 1; }

static int guard_cb(sd_event_source *s, uint64_t usec, void *userdata) {
    UNUSED(s);
    UNUSED(usec);
    UNUSED(userdata);
    loop_timed_out = 1;
    loop_stop();
    return 0;
}

/* sd_event_exit() finishes an sd_event for good, so loop_run() runs single
 * iterations until loop_stop() instead, allowing several runs per case. */
static void loop_run(int max_ms) {
    sd_event_source *guard = NULL;
    loop_timed_out = 0;
    loop_stopped = 0;
    int rc = sd_event_add_time_relative(sdevent, &guard, CLOCK_MONOTONIC,
                                        (uint64_t)max_ms * 1000, 0, guard_cb, NULL);
    assert(rc >= 0);
    while (!loop_stopped) {
        rc = sd_event_run(sdevent, UINT64_MAX);
        assert(rc >= 0);
    }
    sd_event_source_disable_unref(guard);
}

#endif /* CT_ADAPTERS_LOOP_LIBSDEVENT_H */
