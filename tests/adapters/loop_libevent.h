/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_LIBEVENT_H
#define CT_ADAPTERS_LOOP_LIBEVENT_H

#include "adapters/libevent.h"

static const char *loop_name = "libevent";
static const int loop_has_timers = 1;
static struct event_base *base;

static void loop_init(void) { base = event_base_new(); }
static void loop_free(void) { event_base_free(base); }
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseLibevent(o, base);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyLibeventAttach(ac, base);
}
static void loop_stop(void) { event_base_loopbreak(base); }

static void guard_cb(evutil_socket_t fd, short what, void *arg) {
    UNUSED(fd);
    UNUSED(what);
    UNUSED(arg);
    loop_timed_out = 1;
    loop_stop();
}

static void loop_run(int max_ms) {
    struct timeval tv = {max_ms / 1000, (max_ms % 1000) * 1000};
    struct event *guard = evtimer_new(base, guard_cb, NULL);
    loop_timed_out = 0;
    evtimer_add(guard, &tv);
    event_base_dispatch(base);
    event_free(guard);
}

#endif /* CT_ADAPTERS_LOOP_LIBEVENT_H */
