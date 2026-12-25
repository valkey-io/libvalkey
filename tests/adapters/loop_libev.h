/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_LIBEV_H
#define CT_ADAPTERS_LOOP_LIBEV_H

#include "adapters/libev.h"

static const char *loop_name = "libev";
static const int loop_has_timers = 1;
static struct ev_loop *evloop;

static void loop_init(void) { evloop = ev_loop_new(EVFLAG_AUTO); }
static void loop_free(void) { ev_loop_destroy(evloop); }
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseLibev(o, evloop);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyLibevAttach(evloop, ac);
}
static void loop_stop(void) { ev_break(evloop, EVBREAK_ALL); }

static void guard_cb(struct ev_loop *loop, ev_timer *w, int revents) {
    UNUSED(loop);
    UNUSED(w);
    UNUSED(revents);
    loop_timed_out = 1;
    loop_stop();
}

static void loop_run(int max_ms) {
    ev_timer guard;
    loop_timed_out = 0;
    ev_timer_init(&guard, guard_cb, max_ms / 1000.0, 0);
    ev_timer_start(evloop, &guard);
    ev_run(evloop, 0);
    ev_timer_stop(evloop, &guard);
}

#endif /* CT_ADAPTERS_LOOP_LIBEV_H */
