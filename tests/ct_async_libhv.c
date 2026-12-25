/* The libhv adapter must keep working after its one-shot timer has fired, as
 * libhv frees such a timer once its callback returns. */
#include "adapters/libhv.h"
#include "test_utils.h"
#include "valkey.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define CLUSTER_PORT 7000
#define TIMEOUT_MS 200

static hloop_t *loop;
static int sleep_replies, sleep_got_reply, timed_out;

static void sleepCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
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
    hloop_stop(loop);
}

/* Runs after the command timer from the PING has fired at least once. */
static void sendSleep(htimer_t *timer) {
    valkeyAsyncContext *ac = hevent_userdata(timer);
    ASSERT_MSG(ac->command_timer == NULL, "The first command timer has not fired");
    int status = valkeyAsyncCommand(ac, sleepCallback, NULL, "DEBUG SLEEP 1");
    ASSERT_MSG(status == VALKEY_OK, ac->errstr);
}

static void guard(htimer_t *timer) {
    UNUSED(timer);
    timed_out = 1;
    hloop_stop(loop);
}

int main(void) {
    loop = hloop_new(HLOOP_FLAG_QUIT_WHEN_NO_ACTIVE_EVENTS);
    assert(loop);

    struct timeval tv = {0, TIMEOUT_MS * 1000};
    valkeyOptions options = {0};
    VALKEY_OPTIONS_SET_TCP(&options, "127.0.0.1", CLUSTER_PORT);
    options.command_timeout = &tv;
    options.attach_fn = valkeyLibhvAttachAdapter;
    options.attach_data = loop;
    options.async_disconnect_callback = disconnectCallback;
    valkeyAsyncContext *ac = valkeyAsyncConnectWithOptions(&options);
    ASSERT_MSG(ac && ac->err == 0, ac ? ac->errstr : "OOM");
    assert(ac->ev.data != NULL);

    /* The PING starts the command timer, which fires while the connection is
     * idle. The DEBUG SLEEP then needs a timer again. */
    int rc = valkeyAsyncCommand(ac, pingCallback, NULL, "PING");
    assert(rc == VALKEY_OK);
    htimer_t *send_timer = htimer_add(loop, sendSleep, 3 * TIMEOUT_MS, 1);
    assert(send_timer);
    hevent_set_userdata(send_timer, ac);
    htimer_t *guard_timer = htimer_add(loop, guard, 3000, 1);
    assert(guard_timer);

    hloop_run(loop);
    hloop_free(&loop);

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
    printf("libhv command timeout after an earlier timer: PASSED\n");
    return 0;
}
