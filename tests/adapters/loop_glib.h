/* Event loop wrapper for tests/ct_adapters.c, see the loop_* description there. */
#ifndef CT_ADAPTERS_LOOP_GLIB_H
#define CT_ADAPTERS_LOOP_GLIB_H

#include "adapters/glib.h"

static const char *loop_name = "glib";
static const int loop_has_timers = 0;
static GMainContext *gcontext;
static GMainLoop *gloop;

static void loop_init(void) {
    gcontext = g_main_context_new();
    gloop = g_main_loop_new(gcontext, FALSE);
}
static void loop_free(void) {
    g_main_loop_unref(gloop);
    g_main_context_unref(gcontext);
}
static void loop_cluster_options(valkeyClusterOptions *o) {
    valkeyClusterOptionsUseGlib(o, gcontext);
}
static int loop_attach(valkeyAsyncContext *ac) {
    return valkeyGlibAttachAdapter(ac, gcontext);
}
static void loop_stop(void) { g_main_loop_quit(gloop); }

static gboolean guard_cb(gpointer data) {
    UNUSED(data);
    loop_timed_out = 1;
    loop_stop();
    return G_SOURCE_REMOVE;
}

static void loop_run(int max_ms) {
    GSource *guard = g_timeout_source_new((guint)max_ms);
    loop_timed_out = 0;
    g_source_set_callback(guard, guard_cb, NULL, NULL);
    g_source_attach(guard, gcontext);
    g_main_loop_run(gloop);
    g_source_destroy(guard);
    g_source_unref(guard);
}

#endif /* CT_ADAPTERS_LOOP_GLIB_H */
