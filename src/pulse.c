// vim:ts=4:sw=4:expandtab
#include <config.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <signal.h>
#include <stdatomic.h>
#include <pulse/pulseaudio.h>
#include "i3status.h"
#include "queue.h"

#define APP_NAME "i3status"
#define APP_ID "org.i3wm"

typedef struct index_info_s {
    char *name;
    uint32_t idx;
    int volume;
    char description[MAX_SINK_DESCRIPTION_LEN];
    TAILQ_ENTRY(index_info_s)
    entries;
} index_info_t;

static pa_threaded_mainloop *main_loop = NULL;
static pa_context *context = NULL;
static pa_mainloop_api *api = NULL;
/* Updated by the PulseAudio thread and read by the main thread. */
static _Atomic bool context_ready = false;
static bool mainloop_thread_running = false;
static _Atomic uint32_t default_sink_idx = DEFAULT_SINK_INDEX;
TAILQ_HEAD(tailhead, index_info_s)
cached_info =
    TAILQ_HEAD_INITIALIZER(cached_info);
static pthread_mutex_t pulse_mutex = PTHREAD_MUTEX_INITIALIZER;

static void pulseaudio_error_log(pa_context *c) {
    /* Not every failed call sets an error, "OK" would only fill the log. */
    if (pa_context_errno(c) == PA_OK)
        return;
    fprintf(stderr,
            "i3status: PulseAudio: %s\n",
            pa_strerror(pa_context_errno(c)));
}

static bool pulseaudio_free_operation(pa_context *c, pa_operation *o) {
    if (o)
        pa_operation_unref(o);
    else
        pulseaudio_error_log(c);
    /* return false if the operation failed */
    return o;
}

/*
 * save the info for the specified sink index
 * returning true if the value was changed
 */
static bool save_info(uint32_t sink_idx, int new_volume, const char *new_description, const char *name) {
    pthread_mutex_lock(&pulse_mutex);
    index_info_t *entry;

    /* if this is NULL, gracefully handle and replace with empty-string */
    if (!new_description) {
        new_description = "";
        fprintf(stderr, "i3status: PulseAudio: NULL new_description provided\n");
    }

    TAILQ_FOREACH(entry, &cached_info, entries) {
        if (name) {
            if (!entry->name || strcmp(entry->name, name)) {
                continue;
            }
        } else {
            if (entry->idx != sink_idx) {
                continue;
            }
        }

        bool changed = false;

        if (new_volume != entry->volume) {
            entry->volume = new_volume;
            changed = true;
        }

        if (strncmp(entry->description, new_description, sizeof(entry->description))) {
            strncpy(entry->description, new_description, sizeof(entry->description) - 1);
            entry->description[sizeof(entry->description) - 1] = '\0';
            changed = true;
        }

        pthread_mutex_unlock(&pulse_mutex);
        return changed;
    }
    /* index not found, store it */
    entry = scalloc(sizeof(*entry));
    TAILQ_INSERT_HEAD(&cached_info, entry, entries);
    entry->idx = sink_idx;
    entry->volume = new_volume;
    strncpy(entry->description, new_description, sizeof(entry->description) - 1);
    entry->description[sizeof(entry->description) - 1] = '\0';
    /* sstrdup() passes NULL through, so this covers "no name" as well. */
    entry->name = sstrdup(name);
    pthread_mutex_unlock(&pulse_mutex);
    return true;
}

static void store_info_from_sink_cb(pa_context *c,
                                    const pa_sink_info *info,
                                    int eol,
                                    void *userdata) {
    if (eol < 0) {
        if (pa_context_errno(c) == PA_ERR_NOENTITY)
            return;

        pulseaudio_error_log(c);
        return;
    }

    if (eol > 0)
        return;

    int avg_vol = pa_cvolume_avg(&info->volume);
    int vol_perc = roundf((float)avg_vol * 100 / PA_VOLUME_NORM);
    int composed_volume = COMPOSE_VOLUME_MUTE(vol_perc, info->mute);
    const char *desc = (info->active_port != NULL) ? info->active_port->description : info->description;

    /* if this is the default sink we must try to save it twice: once with
     * DEFAULT_SINK_INDEX as the index, and another with its proper value
     * (using bitwise OR to avoid early-out logic) */
    if ((info->index == default_sink_idx &&
         save_info(DEFAULT_SINK_INDEX, composed_volume, desc, NULL)) |
        save_info(info->index, composed_volume, desc, info->name)) {
        /* if the volume, mute flag or description changed, wake the main thread */
        pthread_kill(main_thread, SIGUSR1);
    }
}

static void get_sink_info(pa_context *c, uint32_t idx, const char *name) {
    pa_operation *o;

    if (name || idx == DEFAULT_SINK_INDEX) {
        o = pa_context_get_sink_info_by_name(
            c, name ? name : "@DEFAULT_SINK@", store_info_from_sink_cb, NULL);
    } else {
        o = pa_context_get_sink_info_by_index(
            c, idx, store_info_from_sink_cb, NULL);
    }
    if (o) {
        pulseaudio_free_operation(c, o);
    }
}

static void store_default_sink_cb(pa_context *c,
                                  const pa_sink_info *i,
                                  int eol,
                                  void *userdata) {
    if (i) {
        if (default_sink_idx != i->index) {
            /* default sink changed? */
            default_sink_idx = i->index;
            store_info_from_sink_cb(c, i, eol, userdata);
        }
    }
}

static void update_default_sink(pa_context *c) {
    pa_operation *o = pa_context_get_sink_info_by_name(
        c,
        "@DEFAULT_SINK@",
        store_default_sink_cb,
        NULL);
    pulseaudio_free_operation(c, o);
}

/* Drops what is cached for a sink which no longer exists, and redraws. */
static void forget_sink(uint32_t idx) {
    bool found = false;

    pthread_mutex_lock(&pulse_mutex);
    index_info_t *entry = TAILQ_FIRST(&cached_info);
    while (entry != NULL) {
        index_info_t *next = TAILQ_NEXT(entry, entries);
        if (entry->idx == idx) {
            TAILQ_REMOVE(&cached_info, entry, entries);
            free(entry->name);
            free(entry);
            found = true;
        }
        entry = next;
    }
    pthread_mutex_unlock(&pulse_mutex);

    if (found)
        pthread_kill(main_thread, SIGUSR1);
}

static void subscribe_cb(pa_context *c, pa_subscription_event_type_t t,
                         uint32_t idx, void *userdata) {
    const pa_subscription_event_type_t type = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    pa_subscription_event_type_t facility =
        t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    if (type == PA_SUBSCRIPTION_EVENT_REMOVE && facility == PA_SUBSCRIPTION_EVENT_SINK) {
        forget_sink(idx);
        return;
    }
    if (type != PA_SUBSCRIPTION_EVENT_CHANGE)
        return;
    switch (facility) {
        case PA_SUBSCRIPTION_EVENT_SERVER:
            /* server change event, see if the default sink changed */
            update_default_sink(c);
            break;
        case PA_SUBSCRIPTION_EVENT_SINK:
            get_sink_info(c, idx, NULL);
            break;
        default:
            break;
    }
}

/*
 * Drops everything learned through the current context, so that nothing from
 * an old server is reported once we are connected to a new one. Does not touch
 * the context itself: this is also called from the context's state callback,
 * where unreffing the context is not safe. The main thread unrefs the context
 * while holding the main loop lock.
 */
static void reset_pulse_state(void) {
    context_ready = false;
    default_sink_idx = DEFAULT_SINK_INDEX;

    pthread_mutex_lock(&pulse_mutex);
    index_info_t *entry;
    while ((entry = TAILQ_FIRST(&cached_info)) != NULL) {
        TAILQ_REMOVE(&cached_info, entry, entries);
        free(entry->name);
        free(entry);
    }
    pthread_mutex_unlock(&pulse_mutex);
}

static void context_state_callback(pa_context *c, void *userdata) {
    switch (pa_context_get_state(c)) {
        case PA_CONTEXT_UNCONNECTED:
        case PA_CONTEXT_CONNECTING:
        case PA_CONTEXT_AUTHORIZING:
        case PA_CONTEXT_SETTING_NAME:
        default:
            context_ready = false;
            break;

        case PA_CONTEXT_TERMINATED:
        case PA_CONTEXT_FAILED:
            /* The context is gone for good. The main thread drops and recreates
             * it on the next interval. */
            reset_pulse_state();
            break;

        case PA_CONTEXT_READY: {
            pa_context_set_subscribe_callback(c, subscribe_cb, NULL);
            update_default_sink(c);

            pa_operation *o = pa_context_subscribe(
                c,
                PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER,
                NULL,
                NULL);
            if (!pulseaudio_free_operation(c, o))
                break;
            context_ready = true;
        } break;
    }
}

/* Asks for a sink from the main thread. The context may only be looked at
 * while holding the lock, as the PulseAudio thread can drop it at any time. */
static void request_sink_info(uint32_t sink_idx, const char *sink_name) {
    if (main_loop == NULL)
        return;

    pa_threaded_mainloop_lock(main_loop);
    if (context != NULL && context_ready)
        get_sink_info(context, sink_idx, sink_name);
    pa_threaded_mainloop_unlock(main_loop);
}

/*
 * returns the current volume in percent, which, as per PulseAudio,
 * may be > 100%
 */
int volume_pulseaudio(uint32_t sink_idx, const char *sink_name) {
    if (!context_ready || default_sink_idx == DEFAULT_SINK_INDEX)
        return -1;

    pthread_mutex_lock(&pulse_mutex);
    const index_info_t *entry;
    TAILQ_FOREACH(entry, &cached_info, entries) {
        if (sink_name) {
            if (!entry->name || strcmp(entry->name, sink_name)) {
                continue;
            }
        } else {
            if (entry->idx != sink_idx) {
                continue;
            }
        }
        int vol = entry->volume;
        pthread_mutex_unlock(&pulse_mutex);
        return vol;
    }
    pthread_mutex_unlock(&pulse_mutex);
    /* first time requires a prime callback call because we only get updates
     * when the description or volume actually changes, but we need it to be
     * correct even if it never changes */
    request_sink_info(sink_idx, sink_name);
    /* show 0 while we don't have this information */
    return 0;
}

bool description_pulseaudio(uint32_t sink_idx, const char *sink_name, char buffer[MAX_SINK_DESCRIPTION_LEN]) {
    if (!context_ready || default_sink_idx == DEFAULT_SINK_INDEX) {
        return false;
    }

    pthread_mutex_lock(&pulse_mutex);
    const index_info_t *entry;
    TAILQ_FOREACH(entry, &cached_info, entries) {
        if (sink_name) {
            if (!entry->name || strcmp(entry->name, sink_name)) {
                continue;
            }
        } else {
            if (entry->idx != sink_idx) {
                continue;
            }
        }
        snprintf(buffer, MAX_SINK_DESCRIPTION_LEN, "%.*s",
                 (int)sizeof(entry->description) - 1, entry->description);
        pthread_mutex_unlock(&pulse_mutex);
        return true;
    }
    pthread_mutex_unlock(&pulse_mutex);
    /* first time requires a prime callback call because we only get updates
     * when the description or volume actually changes, but we need it to be
     * correct even if it never changes */
    request_sink_info(sink_idx, sink_name);
    /* show empty string while we don't have this information */
    buffer[0] = '\0';
    return true;
}

/*
 *  detect and, if necessary, initialize the PulseAudio API
 */
static bool connect_context(void);

bool pulse_initialize(void) {
    if (!main_loop) {
        main_loop = pa_threaded_mainloop_new();
        if (!main_loop)
            return false;
    }
    if (!api) {
        api = pa_threaded_mainloop_get_api(main_loop);
        if (!api) {
            pa_threaded_mainloop_free(main_loop);
            main_loop = NULL;
            return false;
        }
    }
    /* Once the thread runs, it shares the context with us. */
    const bool locked = mainloop_thread_running;
    if (locked)
        pa_threaded_mainloop_lock(main_loop);
    if (context != NULL) {
        const pa_context_state_t state = pa_context_get_state(context);
        if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED ||
            state == PA_CONTEXT_UNCONNECTED) {
            reset_pulse_state();
            pa_context_unref(context);
            context = NULL;
        }
    }
    const bool connected = (context != NULL) || connect_context();
    if (locked)
        pa_threaded_mainloop_unlock(main_loop);
    if (!connected)
        return false;

    if (!mainloop_thread_running) {
        if (pa_threaded_mainloop_start(main_loop) < 0) {
            pulseaudio_error_log(context);
            pa_context_unref(context);
            context = NULL;
            pa_threaded_mainloop_free(main_loop);
            main_loop = NULL;
            api = NULL;
            return false;
        }
        mainloop_thread_running = true;
    }
    return true;
}

/* Creates a context and starts connecting. The caller holds the lock if the
 * PulseAudio thread is running. */
static bool connect_context(void) {
    pa_proplist *proplist = pa_proplist_new();
    if (proplist == NULL)
        return false;
    pa_proplist_sets(proplist, PA_PROP_APPLICATION_NAME, APP_NAME);
    pa_proplist_sets(proplist, PA_PROP_APPLICATION_ID, APP_ID);
    pa_proplist_sets(proplist, PA_PROP_APPLICATION_VERSION, I3STATUS_VERSION);
    context = pa_context_new_with_proplist(api, APP_NAME, proplist);
    pa_proplist_free(proplist);
    if (!context)
        return false;
    pa_context_set_state_callback(context,
                                  context_state_callback,
                                  NULL);
    if (pa_context_connect(context,
                           NULL,
                           PA_CONTEXT_NOAUTOSPAWN,
                           NULL) < 0) {
        /* No server running is a normal state; retry silently next interval. */
        if (pa_context_errno(context) != PA_ERR_CONNECTIONREFUSED)
            pulseaudio_error_log(context);
        /* Do not keep a half-initialised context around: otherwise every
         * later call takes the `context != NULL` path and never retries. */
        pa_context_unref(context);
        context = NULL;
        return false;
    }
    return true;
}
