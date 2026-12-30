/* Async tests that run once per event-loop adapter.
 *
 * The file is compiled once for each adapter with TEST_LOOP_HEADER set to
 * its loop wrapper, tests/adapters/loop_<name>.h, while the test cases below
 * are shared, so a change in the async core is checked on every adapter.
 *
 * Adapters that don't implement scheduleTimer can't fire connect or command
 * timeouts. For them the timeout cases check that the timeout does not fire.
 */
/* uv.h needs pthread types and adapters/libsdevent.h needs CLOCK_MONOTONIC,
 * which -std=c99 hides. */
#define _XOPEN_SOURCE 600
#include "cluster.h"
#include "test_utils.h"
#include "valkey.h"
#ifdef VALKEY_TEST_TLS
#include "tls.h"
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLUSTER_PORT 7000
#define STR_(x) #x
#define STR(x) STR_(x)
#define CLUSTER_NODE "127.0.0.1:" STR(CLUSTER_PORT)
#define CLUSTER_HOSTNAME_NODE "localhost:" STR(CLUSTER_PORT)
#define NON_ROUTABLE_NODE "192.168.0.0:" STR(CLUSTER_PORT)
#define UNKNOWN_HOST_NODE "nonexistent.invalid:" STR(CLUSTER_PORT)

#define KEY "ct-adapter-key"
#define GUARD_MS 3000     /* A case that runs this long has hung. */
#define NOT_FIRED_MS 1000 /* How long a timeout must stay silent. */
#define TIMEOUT_MS 200

/* Loop wrapper, implemented once per adapter:
 *   loop_init()            creates the event loop.
 *   loop_cluster_options() makes cluster options use the loop.
 *   loop_attach()          attaches an already connected context.
 *   loop_cluster()         tells the loop about a cluster context, and
 *   loop_standalone()      about a standalone one, or NULL once it is gone,
 *                          for adapters that tick contexts instead of
 *                          running their own loop.
 *   loop_run(ms)           runs until loop_stop() or ms, and sets
 *                          loop_timed_out when ms passed.
 *   loop_stop()            makes loop_run() return.
 *   loop_free()            frees the event loop.
 * It also defines loop_name, and loop_has_timers, which is set when the
 * adapter implements scheduleTimer. LOOP_TICKS_CONTEXTS says it defines
 * loop_cluster() and loop_standalone().
 */
static int loop_timed_out;
static void loop_stop(void);

/* The wrapper for one adapter, chosen by CMake. */
#include TEST_LOOP_HEADER

#ifndef LOOP_TICKS_CONTEXTS
static void loop_cluster(valkeyClusterAsyncContext *acc) { UNUSED(acc); }
static void loop_standalone(valkeyAsyncContext *ac) { UNUSED(ac); }
#endif

/* Connect a standalone context that uses the loop. The attach function and
 * data are taken from the adapter's cluster options helper. */
static valkeyAsyncContext *connectStandalone(int port, const struct timeval *command_timeout,
                                             valkeyDisconnectCallback *disconnect_cb) {
    valkeyClusterOptions cluster_options = {0};
    loop_cluster_options(&cluster_options);

    valkeyOptions options = {0};
    VALKEY_OPTIONS_SET_TCP(&options, "127.0.0.1", port);
    options.command_timeout = command_timeout;
    options.attach_fn = cluster_options.attach_fn;
    options.attach_data = cluster_options.attach_data;
    options.async_disconnect_callback = disconnect_cb;
    valkeyAsyncContext *ac = valkeyAsyncConnectWithOptions(&options);
    ASSERT_MSG(ac && ac->err == 0, ac ? ac->errstr : "OOM");
    assert(ac->ev.data != NULL);
    loop_standalone(ac);
    return ac;
}

/* Wait until the node on port answers again after a DEBUG SLEEP, so a
 * sleeping node can't affect a later case or test. */
static void wait_until_node_awake(int port) {
    struct timeval tv = {3, 0};
    valkeyContext *c = valkeyConnectWithTimeout("127.0.0.1", port, tv);
    ASSERT_MSG(c && !c->err, c ? c->errstr : "OOM");
    valkeySetTimeout(c, tv);
    valkeyReply *reply = valkeyCommand(c, "PING");
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, c->errstr);
    valkeyFreeReplyObject(reply);
    valkeyFree(c);
}

static void passed(const char *name) {
    printf("%s: %s: PASSED\n", loop_name, name);
}

/* --- Cluster: connect by hostname, SET and GET --- */

#define NUM_KEYS 32 /* Spread over all primaries, so every node is used. */

typedef struct {
    int set_replies;
    int get_replies;
    int pending_replies; /* Callbacks of the command sent before disconnecting. */
    char values[NUM_KEYS][32];
} setGetState;

static setGetState set_get_state;

static void setCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, acc->errstr);
    set_get_state.set_replies++;
}

/* Gets the reply, or NULL when the disconnect came first. */
static void pendingCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(acc);
    UNUSED(r);
    UNUSED(privdata);
    set_get_state.pending_replies++;
}

static void getCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    const char *expected = privdata;
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STRING, acc->errstr);
    assert(strcmp(reply->str, expected) == 0);
    if (++set_get_state.get_replies < NUM_KEYS)
        return;
    /* Disconnect from a reply callback while another command is pending. */
    int status = valkeyClusterAsyncCommand(acc, pendingCallback, NULL, "GET %s", KEY);
    ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    valkeyClusterAsyncDisconnect(acc);
    loop_stop();
}

static int connect_status, disconnect_status;
static void clusterConnectCallback(valkeyAsyncContext *ac, int status) {
    UNUSED(ac);
    if (status != VALKEY_OK)
        connect_status = status;
}
static void clusterDisconnectCallback(const valkeyAsyncContext *ac, int status) {
    UNUSED(ac);
    if (status != VALKEY_OK)
        disconnect_status = status;
}

static void sendSetGet(valkeyClusterAsyncContext *acc) {
    for (int i = 0; i < NUM_KEYS; i++) {
        char *value = set_get_state.values[i];
        snprintf(value, sizeof(set_get_state.values[i]), "%s-%d", loop_name, i);
        int status = valkeyClusterAsyncCommand(acc, setCallback, NULL,
                                               "SET %s-%d %s", KEY, i, value);
        ASSERT_MSG(status == VALKEY_OK, acc->errstr);
        status = valkeyClusterAsyncCommand(acc, getCallback, value, "GET %s-%d", KEY, i);
        ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    }
}

/* Commands can be sent once the slot map has been fetched. With the blocking
 * initial update this runs before the connect call returns. */
static void readyEventCallback(const valkeyClusterContext *cc, int event, void *privdata) {
    UNUSED(privdata);
    if (event == VALKEYCLUSTER_EVENT_READY)
        sendSetGet((valkeyClusterAsyncContext *)cc);
}

static void test_cluster_set_get(int blocking_initial_update) {
    memset(&set_get_state, 0, sizeof(set_get_state));
    connect_status = disconnect_status = VALKEY_OK;

    valkeyClusterOptions options = {0};
    options.initial_nodes = CLUSTER_HOSTNAME_NODE;
    if (blocking_initial_update)
        options.options = VALKEY_OPT_BLOCKING_INITIAL_UPDATE;
    options.event_callback = readyEventCallback;
    options.async_connect_callback = clusterConnectCallback;
    options.async_disconnect_callback = clusterDisconnectCallback;
    loop_cluster_options(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");
    loop_cluster(acc);
    loop_run(GUARD_MS);
    int timed_out = loop_timed_out;
    loop_run(200); /* Let the loop finish the disconnect. */
    valkeyClusterAsyncFree(acc);

    ASSERT_MSG(!timed_out, "Not all GET replies arrived");
    assert(set_get_state.set_replies == NUM_KEYS);
    assert(set_get_state.get_replies == NUM_KEYS);
    assert(set_get_state.pending_replies == 1);
    assert(connect_status == VALKEY_OK);
    assert(disconnect_status == VALKEY_OK);
    passed(blocking_initial_update ? "cluster SET/GET, blocking initial update" :
                                     "cluster SET/GET");
}

static int connect_errors, connect_timeouts;
static void connectCallback(valkeyAsyncContext *ac, int status) {
    if (status != VALKEY_OK) {
        connect_errors++;
        if (ac->err == VALKEY_ERR_TIMEOUT)
            connect_timeouts++;
        loop_stop();
    }
}

/* --- Cluster: unknown host --- */

static void test_cluster_unknown_host(void) {
    connect_errors = connect_timeouts = 0;

    valkeyClusterOptions options = {0};
    options.initial_nodes = UNKNOWN_HOST_NODE;
    options.async_connect_callback = connectCallback;
    loop_cluster_options(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    assert(acc);
    /* A blocking DNS lookup fails within the connect call; an async lookup
     * reports the error to the connect callback. */
    if (acc->err == 0) {
        loop_cluster(acc);
        loop_run(GUARD_MS);
        ASSERT_MSG(!loop_timed_out, "No error for an unknown host");
        assert(connect_errors == 1);
    }
    valkeyClusterAsyncFree(acc);
    passed("cluster unknown host");
}

/* --- Cluster: connect timeout --- */

static void test_cluster_connect_timeout(void) {
    struct timeval timeout = {0, TIMEOUT_MS * 1000};
    connect_errors = connect_timeouts = 0;

    valkeyClusterOptions options = {0};
    options.initial_nodes = NON_ROUTABLE_NODE;
    options.connect_timeout = &timeout;
    options.async_connect_callback = connectCallback;
    loop_cluster_options(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");
    loop_cluster(acc);

    if (loop_has_timers) {
        loop_run(GUARD_MS);
        ASSERT_MSG(!loop_timed_out, "Connect timeout did not fire");
        /* Other errors mean the connect failed without the timer. */
        assert(connect_errors >= 1 && connect_timeouts == connect_errors);
    } else {
        loop_run(NOT_FIRED_MS);
        assert(loop_timed_out);
        assert(connect_errors == 0);
    }
    valkeyClusterAsyncFree(acc);
    passed(loop_has_timers ? "cluster connect timeout" :
                             "cluster connect timeout does not fire");
}

/* --- Cluster: command timeout --- */

static int sleep_replies, sleep_got_reply;
static void sleepCallback(valkeyClusterAsyncContext *acc, void *r, void *privdata) {
    UNUSED(acc);
    UNUSED(privdata);
    sleep_replies++;
    sleep_got_reply = r != NULL;
    loop_stop();
}

static void test_cluster_command_timeout(void) {
    struct timeval timeout = {0, TIMEOUT_MS * 1000};
    sleep_replies = sleep_got_reply = 0;

    valkeyClusterOptions options = {0};
    options.initial_nodes = CLUSTER_NODE;
    options.options = VALKEY_OPT_BLOCKING_INITIAL_UPDATE;
    options.command_timeout = &timeout;
    loop_cluster_options(&options);

    valkeyClusterAsyncContext *acc = valkeyClusterAsyncConnectWithOptions(&options);
    ASSERT_MSG(acc && acc->err == 0, acc ? acc->errstr : "OOM");
    loop_cluster(acc);
    valkeyClusterNode *node = valkeyClusterGetNodeByKey(&acc->cc, (char *)KEY, strlen(KEY));
    assert(node);
    int port = node->port;

    int status = valkeyClusterAsyncCommandToNode(acc, node, sleepCallback, NULL,
                                                 "DEBUG SLEEP 1");
    ASSERT_MSG(status == VALKEY_OK, acc->errstr);
    loop_run(GUARD_MS);
    int timed_out = loop_timed_out, replies = sleep_replies;
    int got_reply = sleep_got_reply;
    valkeyClusterAsyncFree(acc);
    wait_until_node_awake(port);

    ASSERT_MSG(!timed_out, "No reply to DEBUG SLEEP");
    assert(replies == 1);
    if (loop_has_timers)
        assert(!got_reply); /* The command timeout fired. */
    else
        assert(got_reply);
    passed(loop_has_timers ? "cluster command timeout" :
                             "cluster command timeout does not fire");
}

/* --- Standalone: attach after connect --- */

typedef struct {
    int pong;
    int sleep_replies;
    int sleep_got_reply;
    int disconnected;
} attachState;

static attachState attach_state;

static void standaloneSleepCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    attach_state.sleep_replies++;
    attach_state.sleep_got_reply = r != NULL;
    if (r != NULL)
        valkeyAsyncDisconnect(ac);
}

static void pingCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, ac->errstr);
    attach_state.pong = strcmp(reply->str, "PONG") == 0;

    struct timeval timeout = {0, TIMEOUT_MS * 1000};
    valkeyAsyncSetTimeout(ac, timeout);
    valkeyAsyncCommand(ac, standaloneSleepCallback, NULL, "DEBUG SLEEP 1");
}

static void standaloneDisconnectCallback(const valkeyAsyncContext *ac, int status) {
    UNUSED(ac);
    UNUSED(status);
    attach_state.disconnected = 1;
    loop_standalone(NULL); /* The context is freed after this callback. */
    loop_stop();
}

static void test_standalone_attach(void) {
    memset(&attach_state, 0, sizeof(attach_state));

    valkeyAsyncContext *ac = valkeyAsyncConnect("127.0.0.1", CLUSTER_PORT);
    ASSERT_MSG(ac && ac->err == 0, ac ? ac->errstr : "OOM");
    int status = loop_attach(ac);
    assert(status == VALKEY_OK);
    valkeyAsyncSetDisconnectCallback(ac, standaloneDisconnectCallback);
    valkeyAsyncCommand(ac, pingCallback, NULL, "PING");

    loop_run(GUARD_MS);
    int timed_out = loop_timed_out;
    if (!attach_state.disconnected)
        valkeyAsyncFree(ac);
    wait_until_node_awake(CLUSTER_PORT);

    ASSERT_MSG(!timed_out, "Standalone case did not finish");
    assert(attach_state.pong);
    assert(attach_state.sleep_replies == 1);
    if (loop_has_timers)
        assert(!attach_state.sleep_got_reply); /* The command timeout fired. */
    else
        assert(attach_state.sleep_got_reply);
    passed(loop_has_timers ? "standalone attach, command timeout" :
                             "standalone attach, command timeout does not fire");
}

/* --- Standalone: command timeout after an idle timeout --- */

static void idlePingCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, ac->errstr);
    attach_state.pong = strcmp(reply->str, "PONG") == 0;
}

/* The adapter timer must work again after it has fired, e.g. a one-shot
 * timer that the event library disables or frees once it fires. */
static void test_standalone_timeout_after_idle_timeout(void) {
    memset(&attach_state, 0, sizeof(attach_state));
    struct timeval timeout = {0, TIMEOUT_MS * 1000};
    valkeyAsyncContext *ac = connectStandalone(CLUSTER_PORT, &timeout, standaloneDisconnectCallback);

    /* The PING starts the command timer, which fires while the connection
     * is idle. Nothing stops the loop, so it runs until max_ms. */
    int status = valkeyAsyncCommand(ac, idlePingCallback, NULL, "PING");
    assert(status == VALKEY_OK);
    loop_run(3 * TIMEOUT_MS);
    assert(loop_timed_out && attach_state.pong);
    if (loop_has_timers)
        ASSERT_MSG(ac->command_timer == NULL, "The idle command timer did not fire");

    status = valkeyAsyncCommand(ac, standaloneSleepCallback, NULL, "DEBUG SLEEP 1");
    assert(status == VALKEY_OK);
    loop_run(GUARD_MS);
    int timed_out = loop_timed_out;
    if (!attach_state.disconnected)
        valkeyAsyncFree(ac);
    wait_until_node_awake(CLUSTER_PORT);

    ASSERT_MSG(!timed_out, "No reply to DEBUG SLEEP");
    assert(attach_state.sleep_replies == 1);
    if (loop_has_timers)
        assert(!attach_state.sleep_got_reply); /* The command timeout fired. */
    else
        assert(attach_state.sleep_got_reply);
    passed(loop_has_timers ? "standalone command timeout after an idle timeout" :
                             "standalone command timeout after an idle timeout does not fire");
}

/* --- Standalone: command timeout with a sub-millisecond part --- */

/* An adapter timer may fire less than 1 ms before the deadline, e.g. one
 * with millisecond resolution. The remaining time must still fire. */
static void test_standalone_timeout_sub_ms(void) {
    memset(&attach_state, 0, sizeof(attach_state));
    struct timeval timeout = {0, TIMEOUT_MS * 1000 + 500};
    valkeyAsyncContext *ac = connectStandalone(CLUSTER_PORT, &timeout, standaloneDisconnectCallback);

    int status = valkeyAsyncCommand(ac, standaloneSleepCallback, NULL, "DEBUG SLEEP 1");
    assert(status == VALKEY_OK);
    loop_run(GUARD_MS);
    int timed_out = loop_timed_out;
    if (!attach_state.disconnected)
        valkeyAsyncFree(ac);
    wait_until_node_awake(CLUSTER_PORT);

    ASSERT_MSG(!timed_out, "No reply to DEBUG SLEEP");
    assert(attach_state.sleep_replies == 1);
    if (loop_has_timers)
        assert(!attach_state.sleep_got_reply); /* The command timeout fired. */
    else
        assert(attach_state.sleep_got_reply);
    passed(loop_has_timers ? "standalone command timeout with a sub-millisecond part" :
                             "standalone command timeout with a sub-millisecond part does not fire");
}

#ifdef VALKEY_TEST_TLS
/* --- Standalone: TLS --- */

#define TLS_PORT 7300
/* Large enough for many TLS records, so reads and writes are partial. */
#define TLS_VALUE_SIZE (256 * 1024)

static char *tls_value;
static int tls_got_value;

static void tlsSetCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STATUS, ac->errstr);
}

static void tlsGetCallback(valkeyAsyncContext *ac, void *r, void *privdata) {
    UNUSED(privdata);
    valkeyReply *reply = r;
    ASSERT_MSG(reply && reply->type == VALKEY_REPLY_STRING, ac->errstr);
    tls_got_value = reply->len == TLS_VALUE_SIZE &&
                    memcmp(reply->str, tls_value, TLS_VALUE_SIZE) == 0;
    valkeyAsyncDisconnect(ac);
}

/* The TLS handshake and TLS reads and writes change the read and write
 * interest independently of the commands, e.g. a read that needs a write. */
static void test_standalone_tls(void) {
    memset(&attach_state, 0, sizeof(attach_state));
    tls_got_value = 0;

    /* The certificates and the server on TLS_PORT come from `make start`. */
    FILE *ca = fopen(TLS_CA_CERT, "r");
    if (ca == NULL) {
        printf("%s: standalone TLS: SKIPPED, no %s\n", loop_name, TLS_CA_CERT);
        return;
    }
    fclose(ca);

    valkeyInitOpenSSL();
    valkeyTLSContextError tls_error = VALKEY_TLS_CTX_NONE;
    valkeyTLSContext *tls = valkeyCreateTLSContext(TLS_CA_CERT, NULL, NULL, NULL,
                                                   NULL, &tls_error);
    ASSERT_MSG(tls, valkeyTLSContextGetError(tls_error));
    tls_value = malloc(TLS_VALUE_SIZE);
    assert(tls_value);
    for (int i = 0; i < TLS_VALUE_SIZE; i++)
        tls_value[i] = 'a' + i % 26;

    valkeyAsyncContext *ac = connectStandalone(TLS_PORT, NULL, standaloneDisconnectCallback);
    int status = valkeyInitiateTLSWithContext(&ac->c, tls);
    ASSERT_MSG(status == VALKEY_OK, ac->c.errstr);
    status = valkeyAsyncCommand(ac, tlsSetCallback, NULL, "SET %s %b", KEY,
                                tls_value, (size_t)TLS_VALUE_SIZE);
    assert(status == VALKEY_OK);
    status = valkeyAsyncCommand(ac, tlsGetCallback, NULL, "GET %s", KEY);
    assert(status == VALKEY_OK);

    loop_run(GUARD_MS);
    int timed_out = loop_timed_out;
    if (!attach_state.disconnected)
        valkeyAsyncFree(ac);
    valkeyFreeTLSContext(tls);
    free(tls_value);

    ASSERT_MSG(!timed_out, "The TLS case did not finish");
    assert(tls_got_value);
    passed("standalone TLS");
}
#endif /* VALKEY_TEST_TLS */

static void run(void (*test)(void)) {
    loop_init();
    test();
    loop_free();
}

static void test_cluster_set_get_nonblocking(void) { test_cluster_set_get(0); }
static void test_cluster_set_get_blocking(void) { test_cluster_set_get(1); }

int main(void) {
    run(test_cluster_set_get_nonblocking);
    run(test_cluster_set_get_blocking);
    run(test_cluster_unknown_host);
    run(test_cluster_connect_timeout);
    run(test_cluster_command_timeout);
    run(test_standalone_attach);
    run(test_standalone_timeout_after_idle_timeout);
    run(test_standalone_timeout_sub_ms);
#ifdef VALKEY_TEST_TLS
    run(test_standalone_tls);
#endif
    return 0;
}
