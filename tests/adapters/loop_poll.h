/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_POLL_H
#define CT_ADAPTERS_LOOP_POLL_H

#include "adapters/poll.h"

/* The poll adapter has no loop of its own: a standalone context is ticked
 * with valkeyPollTick() and a cluster context with valkeyClusterPollTick(). */
#define LOOP_TICKS_CONTEXTS
static const char *loop_name = "poll";
static const int loop_has_timers = 1;
static valkeyAsyncContext *poll_ac;
static valkeyClusterAsyncContext *poll_acc;
static int poll_stopped;

static void loop_init(void) {
    poll_ac = NULL;
    poll_acc = NULL;
}
static void loop_free(void) {}
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUsePoll(o);
}
static int loop_attach(valkeyAsyncContext *ac) {
    poll_ac = ac;
    return valkeyPollAttach(ac);
}
static void loop_cluster(valkeyClusterAsyncContext *acc) { poll_acc = acc; }
static void loop_standalone(valkeyAsyncContext *ac) { poll_ac = ac; }
static void loop_stop(void) { poll_stopped = 1; }

static void loop_run(int max_ms) {
    double deadline = valkeyPollGetNow() + max_ms / 1000.0;
    loop_timed_out = 0;
    poll_stopped = 0;
    while (!poll_stopped && (poll_acc != NULL || poll_ac != NULL)) {
        if (valkeyPollGetNow() >= deadline) {
            loop_timed_out = 1;
            break;
        }
        int rc = poll_acc != NULL ? valkeyClusterPollTick(poll_acc, 0.01) :
                                    valkeyPollTick(poll_ac, 0.01);
        assert(rc >= 0);
    }
}

#endif /* CT_ADAPTERS_LOOP_POLL_H */
