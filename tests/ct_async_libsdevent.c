/* The libsdevent adapter must fire a command timeout after its timer has
 * fired once on the same connection. */
#define _XOPEN_SOURCE 600 /* For CLOCK_MONOTONIC, used by adapters/libsdevent.h */
#include "adapters/libsdevent.h"
#include "test_utils.h"
#include "valkey.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define CLUSTER_PORT 7000
#define TIMEOUT_MS 200

static sd_event *event;
static int sleep_replies, sleep_got_reply, timed_out;

static void sleepCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(ac);
    UNUSED(privdata);
    sleep_replies++;
    sleep_got_reply = r != NULL;
    if (r != NULL)
        valkeyAsyncDisconnect(ac);
}

static void pingCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, ac->errstr);
}

static void disconnectCallback(const valkeyAsyncContext *ac, int status) {
    UNUSED(ac);
    UNUSED(status);
    sd_event_exit(event, 0);
}

/* Runs after the command timer from the PING has fired at least once. */
static int sendSleep(sd_event_source *s, uint64_t usec, void *userdata) {
    UNUSED(s);
    UNUSED(usec);
    valkeyAsyncContext *ac = userdata;
    ASSERT_MSG(ac->command_timer == NULL, "The first command timer has not fired");
    int status = valkeyAsyncCommand(ac, sleepCallback, NULL, "DEBUG SLEEP 1");
    ASSERT_MSG(status == VALKEY_OK, ac->errstr);
    return 0;
}

static int guard(sd_event_source *s, uint64_t usec, void *userdata) {
    UNUSED(s);
    UNUSED(usec);
    UNUSED(userdata);
    timed_out = 1;
    sd_event_exit(event, 0);
    return 0;
}

int main(void) {
    int rc = sd_event_new(&event);
    assert(rc >= 0);

    struct timeval tv = {0, TIMEOUT_MS * 1000};
    valkeyOptions options = {0};
    VALKEY_OPTIONS_SET_TCP(&options, "127.0.0.1", CLUSTER_PORT);
    options.command_timeout = &tv;
    options.attach_fn = valkeyLibsdeventAttachAdapter;
    options.attach_data = event;
    options.async_disconnect_callback = disconnectCallback;
    valkeyAsyncContext *ac = valkeyAsyncConnectWithOptions(&options);
    ASSERT_MSG(ac && ac->err == 0, ac ? ac->errstr : "OOM");
    assert(ac->ev.data != NULL);

    /* The PING starts the command timer, which fires while the connection is
     * idle. The DEBUG SLEEP then needs the same timer source to fire again. */
    rc = valkeyAsyncCommand(ac, pingCallback, NULL, "PING");
    assert(rc == VALKEY_OK);
    sd_event_source *send_source = NULL, *guard_source = NULL;
    rc = sd_event_add_time_relative(event, &send_source, CLOCK_MONOTONIC,
                                    3 * TIMEOUT_MS * 1000, 0, sendSleep, ac);
    assert(rc >= 0);
    rc = sd_event_add_time_relative(event, &guard_source, CLOCK_MONOTONIC,
                                    3000 * 1000, 0, guard, NULL);
    assert(rc >= 0);

    sd_event_loop(event);
    sd_event_source_unref(send_source);
    sd_event_source_unref(guard_source);
    sd_event_unref(event);

    /* Wait until the node is awake again before the next test uses it. */
    struct timeval wait = {3, 0};
    valkeyContext *c = valkeyConnectWithTimeout("127.0.0.1", CLUSTER_PORT, wait);
    assert(c && !c->err);
    valkeySetTimeout(c, wait);
    valkeyReply *reply = valkeyCommand(c, "PING");
    assert(reply);
    valkeyFreeReplyObject(reply);
    valkeyFree(c);

    ASSERT_MSG(!timed_out, "The test did not finish");
    assert(sleep_replies == 1);
    ASSERT_MSG(!sleep_got_reply, "The command timeout did not fire");
    printf("libsdevent command timeout after an earlier timer: PASSED\n");
    return 0;
}
