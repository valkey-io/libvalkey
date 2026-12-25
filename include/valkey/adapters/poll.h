
#ifndef VALKEY_ADAPTERS_POLL_H
#define VALKEY_ADAPTERS_POLL_H

#include "../async.h"
#include "../cluster.h"
#include "../sockcompat.h"

#include <errno.h>
#include <limits.h>
#include <string.h> // for memset

/* Values to return from valkeyPollTick */
#define VALKEY_POLL_HANDLED_READ 1
#define VALKEY_POLL_HANDLED_WRITE 2
#define VALKEY_POLL_HANDLED_TIMEOUT 4

/* An adapter to allow manual polling of the async context by checking the state
 * of the underlying file descriptor.  Useful in cases where there is no formal
 * IO event loop but regular ticking can be used, such as in game engines.
 * Tick an async context with valkeyPollTick(). For the cluster API, configure
 * the options with valkeyClusterOptionsUsePoll() and tick the cluster context
 * with valkeyClusterPollTick(). */

typedef struct valkeyPollEvents {
    valkeyAsyncContext *context;
    valkeyFD fd;
    char reading, writing;
    char in_tick;
    char deleted;
    double deadline;
    /* Result of the last valkeyClusterPollTick() poll, until dispatched. */
    char polled, poll_reading, poll_writing;
    short revents;
} valkeyPollEvents;

static double valkeyPollTimevalToDouble(struct timeval *tv) {
    if (tv == NULL)
        return 0.0;
    return tv->tv_sec + tv->tv_usec / 1000000.00;
}

static double valkeyPollGetNow(void) {
#ifndef _MSC_VER
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return valkeyPollTimevalToDouble(&tv);
#else
    FILETIME ft;
    ULARGE_INTEGER li;
    GetSystemTimeAsFileTime(&ft);
    li.HighPart = ft.dwHighDateTime;
    li.LowPart = ft.dwLowDateTime;
    return (double)li.QuadPart * 1e-7;
#endif
}

/* Handle the result of a poll for one context: reads, writes and an expired
 * timer. reading and writing are the interests the poll was made with. */
static int valkeyPollProcess(valkeyAsyncContext *ac, short revents, int reading,
                             int writing) {
    valkeyPollEvents *e = (valkeyPollEvents *)ac->ev.data;
    int handled = 0;

    e->in_tick = 1;
    if (reading && (revents & POLLIN)) {
        valkeyAsyncHandleRead(ac);
        handled |= VALKEY_POLL_HANDLED_READ;
    }
    /* on Windows, connection failure is indicated with the Exception fdset.
     * handle it the same as writable. */
    if (writing && (revents & (POLLOUT | POLLERR))) {
        /* context Read callback may have caused context to be deleted, e.g.
           by doing a valkeyAsyncDisconnect() */
        if (!e->deleted) {
            valkeyAsyncHandleWrite(ac);
            handled |= VALKEY_POLL_HANDLED_WRITE;
        }
    }

    /* perform timeouts */
    if (!e->deleted && e->deadline != 0.0) {
        double now = valkeyPollGetNow();
        if (now >= e->deadline) {
            /* deadline has passed.  disable timeout and perform callback */
            e->deadline = 0.0;
            valkeyAsyncHandleTimeout(ac);
            handled |= VALKEY_POLL_HANDLED_TIMEOUT;
        }
    }

    /* do a delayed cleanup if required */
    if (e->deleted)
        vk_free(e);
    else
        e->in_tick = 0;

    return handled;
}

/* Poll for io, handling any pending callbacks.  The timeout argument can be
 * positive to wait for a maximum given time for IO, zero to poll, or negative
 * to wait forever */
VALKEY_UNUSED
static int valkeyPollTick(valkeyAsyncContext *ac, double timeout) {
    int reading, writing;
    struct pollfd pfd;
    int ns;
    int itimeout;

    valkeyPollEvents *e = (valkeyPollEvents *)ac->ev.data;
    if (!e)
        return 0;

    /* local flags, won't get changed during callbacks */
    reading = e->reading;
    writing = e->writing;
    if (!reading && !writing)
        return 0;

    pfd.fd = e->fd;
    pfd.events = 0;
    if (reading)
        pfd.events = POLLIN;
    if (writing)
        pfd.events |= POLLOUT;

    if (timeout >= 0.0) {
        itimeout = (int)(timeout * 1000.0);
    } else {
        itimeout = -1;
    }

    ns = poll(&pfd, 1, itimeout);
    if (ns < 0) {
        /* ignore the EINTR error */
        if (errno != EINTR)
            return ns;
        ns = 0;
    }

    return valkeyPollProcess(ac, ns ? pfd.revents : 0, reading, writing);
}

static void valkeyPollAddRead(void *data) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;
    e->reading = 1;
}

static void valkeyPollDelRead(void *data) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;
    e->reading = 0;
}

static void valkeyPollAddWrite(void *data) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;
    e->writing = 1;
}

static void valkeyPollDelWrite(void *data) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;
    e->writing = 0;
}

static void valkeyPollCleanup(void *data) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;

    /* if we are currently processing a tick, postpone deletion */
    if (e->in_tick)
        e->deleted = 1;
    else
        vk_free(e);
}

static void valkeyPollScheduleTimer(void *data, struct timeval tv) {
    valkeyPollEvents *e = (valkeyPollEvents *)data;
    double now = valkeyPollGetNow();
    e->deadline = now + valkeyPollTimevalToDouble(&tv);
}

static int valkeyPollAttach(valkeyAsyncContext *ac) {
    valkeyContext *c = &(ac->c);
    valkeyPollEvents *e;

    /* Nothing should be attached when something is already attached */
    if (ac->ev.data != NULL)
        return VALKEY_ERR;

    /* Create container for context and r/w events */
    e = (valkeyPollEvents *)vk_malloc(sizeof(*e));
    if (e == NULL)
        return VALKEY_ERR;
    memset(e, 0, sizeof(*e));

    e->context = ac;
    e->fd = c->fd;
    e->reading = e->writing = 0;
    e->in_tick = e->deleted = 0;
    e->deadline = 0.0;

    /* Register functions to start/stop listening for events */
    ac->ev.addRead = valkeyPollAddRead;
    ac->ev.delRead = valkeyPollDelRead;
    ac->ev.addWrite = valkeyPollAddWrite;
    ac->ev.delWrite = valkeyPollDelWrite;
    ac->ev.scheduleTimer = valkeyPollScheduleTimer;
    ac->ev.cleanup = valkeyPollCleanup;
    ac->ev.data = e;

    return VALKEY_OK;
}

/* Internal adapter function with correct function signature. */
static int valkeyPollAttachAdapter(valkeyAsyncContext *ac, VALKEY_UNUSED void *unused) {
    return valkeyPollAttach(ac);
}

VALKEY_UNUSED
static int valkeyClusterOptionsUsePoll(valkeyClusterOptions *options) {
    if (options == NULL) {
        return VALKEY_ERR;
    }

    options->attach_fn = valkeyPollAttachAdapter;
    return VALKEY_OK;
}

/* Milliseconds for poll() from seconds, clamped to fit an int. */
static int valkeyPollMillis(double seconds) {
    double ms = seconds * 1000.0;
    return ms >= (double)INT_MAX ? INT_MAX : (int)ms;
}

/* Poll all primary node connections of an async cluster context at once, then
 * handle their events and expired timers. The timeout is as for
 * valkeyPollTick(), and a pending timer shortens it. When no connection waits
 * for IO the call sleeps for that time instead, but returns at once if the
 * timeout is negative. Returns the VALKEY_POLL_HANDLED_* flags of all
 * connections, or a negative value if poll() fails or memory runs out.
 * Connections to replicas are not polled. */
VALKEY_UNUSED
static int valkeyClusterPollTick(valkeyClusterAsyncContext *acc, double timeout) {
    valkeyClusterNodeIterator ni;
    valkeyClusterNode *node;
    size_t n = 0, npfds = 0, i;
    double deadline = 0.0;
    int handled = 0, ns = 0, itimeout, progress;

    valkeyClusterInitNodeIterator(&ni, &acc->cc);
    while ((node = valkeyClusterNodeNext(&ni)) != NULL) {
        if (node->acon != NULL && node->acon->ev.data != NULL)
            n++;
    }

    struct pollfd *pfds = NULL;
    valkeyPollEvents **polled = NULL;
    if (n > 0) {
        pfds = (struct pollfd *)vk_calloc(n, sizeof(*pfds));
        polled = (valkeyPollEvents **)vk_calloc(n, sizeof(*polled));
        if (pfds == NULL || polled == NULL) {
            vk_free(pfds);
            vk_free(polled);
            errno = ENOMEM;
            return -1;
        }
    }

    /* No callbacks run from here until the dispatch below, so every
     * valkeyPollEvents collected stays valid until its result is stored. */
    i = 0;
    valkeyClusterInitNodeIterator(&ni, &acc->cc);
    while (i < n && (node = valkeyClusterNodeNext(&ni)) != NULL) {
        if (node->acon == NULL || node->acon->ev.data == NULL)
            continue;
        valkeyPollEvents *e = (valkeyPollEvents *)node->acon->ev.data;
        polled[i++] = e;
        e->polled = 1;
        e->poll_reading = e->reading;
        e->poll_writing = e->writing;
        e->revents = 0;
        if (e->reading || e->writing) {
            pfds[npfds].fd = e->fd;
            pfds[npfds].events = (short)((e->reading ? POLLIN : 0) | (e->writing ? POLLOUT : 0));
            npfds++;
        }
        if (e->deadline != 0.0 && (deadline == 0.0 || e->deadline < deadline))
            deadline = e->deadline;
    }
    n = i;

    itimeout = timeout >= 0.0 ? valkeyPollMillis(timeout) : -1;
    if (deadline != 0.0) {
        double left = deadline - valkeyPollGetNow();
        int left_ms = left > 0.0 ? valkeyPollMillis(left) + (left < INT_MAX / 1000 ? 1 : 0) : 0;
        if (itimeout < 0 || left_ms < itimeout)
            itimeout = left_ms;
    }

    if (npfds > 0) {
        ns = poll(pfds, (nfds_t)npfds, itimeout);
        if (ns < 0) {
            if (errno != EINTR) {
                for (i = 0; i < n; i++)
                    polled[i]->polled = 0;
                vk_free(pfds);
                vk_free(polled);
                return ns;
            }
            ns = 0;
        }
        if (ns > 0) {
            size_t p = 0;
            for (i = 0; i < n; i++) {
                if (polled[i]->poll_reading || polled[i]->poll_writing)
                    polled[i]->revents = pfds[p++].revents;
            }
        }
    } else if (itimeout > 0) {
        /* WSAPoll() rejects an empty set, so sleep instead. */
#ifdef _WIN32
        Sleep((DWORD)itimeout);
#else
        poll(NULL, 0, itimeout);
#endif
    }
    vk_free(pfds);
    vk_free(polled);

    /* A callback can free or replace any connection or node, and a slot map
     * update restarts the iterator, so walk the nodes until a whole pass finds
     * nothing left to dispatch. A freed connection takes its result with it,
     * and a new one starts with polled unset. */
    do {
        progress = 0;
        valkeyClusterInitNodeIterator(&ni, &acc->cc);
        while ((node = valkeyClusterNodeNext(&ni)) != NULL) {
            valkeyAsyncContext *ac = node->acon;
            if (ac == NULL || ac->ev.data == NULL)
                continue;
            valkeyPollEvents *e = (valkeyPollEvents *)ac->ev.data;
            if (!e->polled)
                continue;
            e->polled = 0;
            handled |= valkeyPollProcess(ac, e->revents, e->poll_reading, e->poll_writing);
            progress = 1;
        }
    } while (progress);

    return handled;
}

#endif /* VALKEY_ADAPTERS_POLL_H */
