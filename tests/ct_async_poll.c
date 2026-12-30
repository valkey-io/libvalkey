/* Async cluster API driven by the poll adapter with valkeyClusterPollTick(). */
#include "adapters/poll.h"
#include "cluster.h"
#include "test_utils.h"
#include "valkey.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define CLUSTER_PORT 7000
#define STR_(x) #x
#define STR(x) STR_(x)
#define CLUSTER_NODE "127.0.0.1:" STR(CLUSTER_PORT)

#define NUM_KEYS 32 /* Spread over all primaries. */
#define GUARD_S 3.0

static int replies;
static int stop;

/* Tick until stop is set or the guard expires. Returns 1 if it expired. */
static int run(valkeyClusterAsyncContext *acc) {
    double deadline = valkeyPollGetNow() + GUARD_S;
    stop = 0;
    while (!stop) {
        if (valkeyPollGetNow() >= deadline)
            return 1;
        int rc = valkeyClusterPollTick(acc, 0.05);
        assert(rc >= 0);
    }
    return 0;
}

static void setCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    valkeyReply *reply = r;
    UNUSED(privdata);
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, acc->errstr);
}

static void getCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STRING, acc->errstr);
    assert(strcmp(reply->str, privdata) == 0);
    if (++replies == NUM_KEYS)
        stop = 1;
}

static char values[NUM_KEYS][16];

static void sendCommands(valkeyClusterAsyncContext *acc) {
    for (int i = 0; i < NUM_KEYS; i++) {
        snprintf(values[i], sizeof(values[i]), "value-%d", i);
        int status = valkeyClusterAsyncCommand(acc, setCallback, NULL,
                                               "SET ct-poll-%d %s", i, values[i]);
        ASSERT_MSG(status == VALKEY_OK, acc->errstr);
        status = valkeyClusterAsyncCommand(acc, getCallback, values[i],
                                           "GET ct-poll-%d", i);
        ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    }
}

static void readyCallback(const valkeyClusterContext *cc, int event, void *privdata) {
    UNUSED(privdata);
    if (event == VALKEYCLUSTER_EVENT_READY)
        sendCommands((valkeyClusterAsyncContext *)cc);
}

/* Commands to keys on every primary complete when only the cluster context
 * is ticked. */
static void test_set_get(int blocking_initial_update) {
    replies = 0;
    valkeyClusterOptions options = {0};
    options.initial_nodes = CLUSTER_NODE;
    if (blocking_initial_update)
        options.options = VALKEY_OPT_BLOCKING_INITIAL_UPDATE;
    options.event_callback = readyCallback;
    valkeyClusterOptionsUsePoll(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");

    int expired = run(acc);
    valkeyClusterAsyncFree(acc);
    ASSERT_MSG(!expired, "Not all replies arrived");
    assert(replies == NUM_KEYS);
    printf("cluster SET/GET%s: PASSED\n",
           blocking_initial_update ? ", blocking initial update" : "");
}

static int sleep_replies, sleep_got_reply;
static void sleepCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(acc);
    UNUSED(privdata);
    sleep_replies++;
    sleep_got_reply = r != NULL;
    stop = 1;
}

/* The command timeout fires through the tick. */
static void test_command_timeout(void) {
    struct timeval timeout = {0, 200000};
    sleep_replies = sleep_got_reply = 0;

    valkeyClusterOptions options = {0};
    options.initial_nodes = CLUSTER_NODE;
    options.options = VALKEY_OPT_BLOCKING_INITIAL_UPDATE;
    options.command_timeout = &timeout;
    valkeyClusterOptionsUsePoll(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");
    valkeyClusterNode *node = valkeyClusterGetNodeByKey(&acc->cc, (char *)"ct-poll", 7);
    assert(node);
    int port = node->port;
    int status = valkeyClusterAsyncCommandToNode(acc, node, sleepCallback, NULL,
                                                 "DEBUG SLEEP 1");
    ASSERT_MSG(status == VALKEY_OK, acc->errstr);

    double start = valkeyPollGetNow();
    int expired = run(acc);
    double elapsed = valkeyPollGetNow() - start;
    valkeyClusterAsyncFree(acc);

    /* Wait until the node is awake before asserting. */
    struct timeval tv = {3, 0};
    valkeyContext *c = valkeyConnectWithTimeout("127.0.0.1", port, tv);
    assert(c && !c->err);
    valkeySetTimeout(c, tv);
    valkeyReply *reply = valkeyCommand(c, "PING");
    assert(reply);
    valkeyFreeReplyObject(reply);
    valkeyFree(c);

    ASSERT_MSG(!expired, "DEBUG SLEEP got no callback");
    assert(sleep_replies == 1);
    assert(!sleep_got_reply);
    assert(elapsed < 0.9); /* Before the sleep ended. */
    printf("cluster command timeout: PASSED\n");
}

/* Run a command on every primary with blocking connections. */
static void forEachPrimary(valkeyClusterAsyncContext *acc, const char *fmt, int slot, const char *id) {
    valkeyClusterNodeIterator ni;
    valkeyClusterNode *node;
    valkeyClusterInitNodeIterator(&ni, &acc->cc);
    while ((node = valkeyClusterNodeNext(&ni)) != NULL) {
        valkeyContext *c = valkeyConnect("127.0.0.1", node->port);
        assert(c && !c->err);
        valkeyReply *reply = valkeyCommand(c, fmt, slot, id);
        ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, c->errstr);
        valkeyFreeReplyObject(reply);
        valkeyFree(c);
    }
}

static char *nodeId(int port) {
    valkeyContext *c = valkeyConnect("127.0.0.1", port);
    assert(c && !c->err);
    valkeyReply *reply = valkeyCommand(c, "CLUSTER MYID");
    assert(reply && reply->type == VALKEY_REPLY_STRING);
    char *id = vk_strdup(reply->str);
    assert(id);
    valkeyFreeReplyObject(reply);
    valkeyFree(c);
    return id;
}

static int moved_replies;
static void movedCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_NIL, acc->errstr);
    moved_replies++;
}

static void countCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(privdata);
    ASSERT_MSG(r != NULL, acc->errstr);
    replies++;
}

/* Wait without ticking, so replies queue up on the sockets. */
static void waitMs(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    poll(NULL, 0, ms);
#endif
}

static void tick(valkeyClusterAsyncContext *acc) {
    int rc = valkeyClusterPollTick(acc, 0);
    assert(rc >= 0);
}

/* Returns 1 if the slot map was updated by one of the two ticks after the
 * GETs were sent, and then checks that those ticks dispatched every GET reply
 * too. */
static int slotmapUpdateRound(valkeyClusterAsyncContext *acc, int round) {
    char key[32];
    snprintf(key, sizeof(key), "ct-poll-moved-%d", round);
    int slot = (int)valkeyClusterGetSlotByKey(key, strlen(key));
    int owner_port = valkeyClusterGetNodeByKey(&acc->cc, key, strlen(key))->port;
    int other_port = 0;
    valkeyClusterNodeIterator ni;
    valkeyClusterNode *node;
    valkeyClusterInitNodeIterator(&ni, &acc->cc);
    while ((node = valkeyClusterNodeNext(&ni)) != NULL) {
        if (node->port != owner_port)
            other_port = node->port;
    }
    assert(other_port);
    char *owner_id = nodeId(owner_port), *other_id = nodeId(other_port);

    /* Move the slot behind the client's back and wait out the throttle
     * between slot map updates. */
    forEachPrimary(acc, "CLUSTER SETSLOT %d NODE %s", slot, other_id);
    waitMs(1100);

    /* The MOVED reply makes the client send CLUSTER SLOTS. */
    uint64_t route_version = acc->cc.route_version;
    moved_replies = 0;
    int status = valkeyClusterAsyncCommand(acc, movedCallback, NULL, "GET %s", key);
    ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    tick(acc); /* Writes the GET. */
    waitMs(50);
    tick(acc); /* Reads MOVED, queues CLUSTER SLOTS and the retry. */
    tick(acc); /* Writes them. */
    int updated_early = acc->cc.route_version != route_version;

    /* With the CLUSTER SLOTS reply and the GETs on every primary pending, the
     * update replaces the node objects while other connections are still to
     * be dispatched in the same tick. */
    replies = 0;
    for (int i = 0; i < NUM_KEYS; i++) {
        status = valkeyClusterAsyncCommand(acc, countCallback, NULL, "GET ct-poll-%d", i);
        ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    }
    tick(acc); /* Writes the GETs. */
    waitMs(50);
    tick(acc);
    int updated = !updated_early && acc->cc.route_version != route_version;
    int replies_in_tick = replies;

    double deadline = valkeyPollGetNow() + GUARD_S;
    while ((replies < NUM_KEYS || moved_replies == 0) && valkeyPollGetNow() < deadline) {
        int rc = valkeyClusterPollTick(acc, 0.05);
        assert(rc >= 0);
    }
    forEachPrimary(acc, "CLUSTER SETSLOT %d NODE %s", slot, owner_id);
    vk_free(owner_id);
    vk_free(other_id);

    ASSERT_MSG(replies == NUM_KEYS && moved_replies == 1, "Replies missing after MOVED");
    if (updated)
        assert(replies_in_tick == NUM_KEYS);
    return updated;
}

/* A slot map update replaces all node objects while a tick is dispatching
 * replies from other nodes; every callback must still run in that tick. */
static void test_slotmap_update(void) {
    valkeyClusterOptions options = {0};
    options.initial_nodes = CLUSTER_NODE;
    options.options = VALKEY_OPT_BLOCKING_INITIAL_UPDATE;
    options.event_callback = readyCallback;
    valkeyClusterOptionsUsePoll(&options);

    replies = 0;
    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");
    int expired = run(acc); /* Connects to every primary. */
    assert(!expired);

    /* Timing decides in which tick the update lands, so try a few rounds. */
    int updates = 0;
    for (int round = 0; round < 5 && updates == 0; round++)
        updates += slotmapUpdateRound(acc, round);
    valkeyClusterAsyncFree(acc);

    ASSERT_MSG(updates > 0, "No slot map update during a tick with other replies");
    printf("cluster slot map update: PASSED\n");
}

int main(void) {
    test_set_get(0 /* non-blocking initial update */);
    test_set_get(1 /* blocking initial update */);
    test_command_timeout();
    test_slotmap_update();
    return 0;
}
