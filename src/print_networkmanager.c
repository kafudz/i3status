// vim:ts=4:sw=4:expandtab
/*
 * i3status — NetworkManager status module
 *
 * Reports the global state of NetworkManager by querying its D-Bus API on the
 * system bus. No subprocesses are spawned and no files are polled: the data
 * comes directly from org.freedesktop.NetworkManager.
 *
 * Design constraints (status-bar class software):
 *   - never block indefinitely: every D-Bus call has a bounded timeout;
 *   - never terminate the status bar when the bus goes away: the shared
 *     connection is explicitly marked non-fatal on disconnect;
 *   - never trust D-Bus values: types are checked before they are read and
 *     unknown enum values are rendered as "unknown" instead of being used as
 *     array indices;
 *   - never leak: every message, variant copy and allocated string is freed
 *     on all paths.
 *
 * When libdbus-1 is not available at build time, a stub implementation keeps
 * the configuration section valid and reports the connection as unavailable.
 */
#include <config.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_NETWORKMANAGER
#include <dbus/dbus.h>
#endif

#include "i3status.h"

#define NM_SERVICE "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_IFACE "org.freedesktop.NetworkManager"
#define NM_ACTIVE_IFACE "org.freedesktop.NetworkManager.Connection.Active"
#define NM_DEVICE_IFACE "org.freedesktop.NetworkManager.Device"
#define DBUS_PROPERTIES_IFACE "org.freedesktop.DBus.Properties"

/* NM_STATE (values are 0/10/20/.../70, not 0..7). */
#define NM_STATE_UNKNOWN 0
#define NM_STATE_ASLEEP 10
#define NM_STATE_DISCONNECTED 20
#define NM_STATE_DISCONNECTING 30
#define NM_STATE_CONNECTING 40
#define NM_STATE_CONNECTED_LOCAL 50
#define NM_STATE_CONNECTED_SITE 60
#define NM_STATE_CONNECTED_GLOBAL 70

/* NMConnectivityState. */
#define NM_CONNECTIVITY_UNKNOWN 0
#define NM_CONNECTIVITY_NONE 1
#define NM_CONNECTIVITY_PORTAL 2
#define NM_CONNECTIVITY_LIMITED 3
#define NM_CONNECTIVITY_FULL 4

/* NM_DEVICE_STATE / NM_ACTIVE_CONNECTION_STATE are not used for formatting,
 * the active connection state is only exposed as a placeholder. Both the
 * standard values (100/200/...) and the compact 1/2/... values seen on some
 * NetworkManager builds are accepted. */
#define NM_ACTIVE_UNKNOWN 0
#define NM_ACTIVE_ACTIVATING 100
#define NM_ACTIVE_ACTIVATED 200
#define NM_ACTIVE_DEACTIVATING 300
#define NM_ACTIVE_DEACTIVATED 400

typedef struct {
    bool available; /* NetworkManager answered at least the manager query */
    uint32_t state;
    uint32_t connectivity;
    uint32_t metered;
    uint32_t active_state;
    bool has_state;
    bool has_connectivity;
    bool has_metered;
    bool has_active_state;
    char *primary_connection; /* object path, "/" when there is none */
    char *id;                 /* active connection name (e.g. the SSID) */
    char *type;               /* e.g. 802-11-wireless */
    char *device;             /* interface name of the first active device */
    char *device_path;        /* scratch: object path of that device */
} nm_status_t;

static const char *state_string(uint32_t state) {
    switch (state) {
        case NM_STATE_ASLEEP:
            return "asleep";
        case NM_STATE_DISCONNECTED:
            return "disconnected";
        case NM_STATE_DISCONNECTING:
            return "disconnecting";
        case NM_STATE_CONNECTING:
            return "connecting";
        case NM_STATE_CONNECTED_LOCAL:
            return "connected (local)";
        case NM_STATE_CONNECTED_SITE:
            return "connected (site)";
        case NM_STATE_CONNECTED_GLOBAL:
            return "connected (global)";
        case NM_STATE_UNKNOWN:
        default:
            return "unknown";
    }
}

static const char *connectivity_string(uint32_t connectivity) {
    switch (connectivity) {
        case NM_CONNECTIVITY_NONE:
            return "none";
        case NM_CONNECTIVITY_PORTAL:
            return "portal";
        case NM_CONNECTIVITY_LIMITED:
            return "limited";
        case NM_CONNECTIVITY_FULL:
            return "full";
        case NM_CONNECTIVITY_UNKNOWN:
        default:
            return "unknown";
    }
}

static const char *metered_string(uint32_t metered) {
    switch (metered) {
        case 1:
            return "no";
        case 2:
            return "yes";
        case 3:
            return "guess_yes";
        case 4:
            return "guess_no";
        case 0:
        default:
            return "unknown";
    }
}

static const char *active_state_string(uint32_t state) {
    switch (state) {
        case NM_ACTIVE_ACTIVATING:
        case 1:
            return "activating";
        case NM_ACTIVE_ACTIVATED:
        case 2:
            return "activated";
        case NM_ACTIVE_DEACTIVATING:
        case 3:
            return "deactivating";
        case NM_ACTIVE_DEACTIVATED:
        case 4:
            return "deactivated";
        case NM_ACTIVE_UNKNOWN:
        default:
            return "unknown";
    }
}

static void nm_status_free(nm_status_t *status) {
    free(status->primary_connection);
    free(status->id);
    free(status->type);
    free(status->device);
    free(status->device_path);
    memset(status, 0, sizeof(*status));
}

#ifdef HAVE_NETWORKMANAGER

/*
 * dbus_bus_get() returns a shared connection which must not be unref'd by us.
 * Crucially, its default policy is to call exit(1) if the bus disappears;
 * that is unacceptable for a long-running status bar, so opt out.
 */
static DBusConnection *nm_connection(void) {
    static DBusConnection *connection = NULL;

    if (connection == NULL) {
        DBusError error;
        dbus_error_init(&error);
        connection = dbus_bus_get(DBUS_BUS_SYSTEM, &error);
        if (dbus_error_is_set(&error))
            dbus_error_free(&error);
        if (connection != NULL)
            dbus_connection_set_exit_on_disconnect(connection, FALSE);
    }

    return connection;
}

/* Issue Properties.GetAll and return the reply (or NULL on any failure). */
static DBusMessage *nm_get_all(DBusConnection *connection, const char *path, const char *iface, int timeout_ms) {
    DBusMessage *message = dbus_message_new_method_call(NM_SERVICE, path, DBUS_PROPERTIES_IFACE, "GetAll");
    if (message == NULL)
        return NULL;

    if (!dbus_message_append_args(message, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID)) {
        dbus_message_unref(message);
        return NULL;
    }

    DBusError error;
    dbus_error_init(&error);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(connection, message, timeout_ms, &error);
    dbus_message_unref(message);
    if (dbus_error_is_set(&error)) {
        dbus_error_free(&error);
        return NULL;
    }

    return reply;
}

/* Issue Properties.Get for a single string property. */
static char *nm_get_string(DBusConnection *connection, const char *path, const char *iface, const char *property, int timeout_ms) {
    DBusMessage *message = dbus_message_new_method_call(NM_SERVICE, path, DBUS_PROPERTIES_IFACE, "Get");
    if (message == NULL)
        return NULL;

    if (!dbus_message_append_args(message, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID)) {
        dbus_message_unref(message);
        return NULL;
    }

    DBusError error;
    dbus_error_init(&error);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(connection, message, timeout_ms, &error);
    dbus_message_unref(message);
    if (reply == NULL) {
        if (dbus_error_is_set(&error))
            dbus_error_free(&error);
        return NULL;
    }
    dbus_error_free(&error);

    DBusMessageIter variant;
    char *result = NULL;
    if (dbus_message_iter_init(reply, &variant) && dbus_message_iter_get_arg_type(&variant) == DBUS_TYPE_VARIANT) {
        DBusMessageIter value;
        dbus_message_iter_recurse(&variant, &value);
        if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
            const char *text = NULL;
            dbus_message_iter_get_basic(&value, &text);
            if (text != NULL)
                result = sstrdup(text);
        }
    }

    dbus_message_unref(reply);
    return result;
}

/* Variant readers. The variant iterator is already positioned at its value. */
static bool variant_uint32(DBusMessageIter *variant, uint32_t *out) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_UINT32)
        return false;
    dbus_uint32_t value = 0;
    dbus_message_iter_get_basic(variant, &value);
    *out = (uint32_t)value;
    return true;
}

static bool variant_string(DBusMessageIter *variant, char **out) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_STRING)
        return false;
    const char *text = NULL;
    dbus_message_iter_get_basic(variant, &text);
    if (text == NULL)
        return false;
    free(*out);
    *out = sstrdup(text);
    return true;
}

static bool variant_path(DBusMessageIter *variant, char **out) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_OBJECT_PATH)
        return false;
    const char *text = NULL;
    dbus_message_iter_get_basic(variant, &text);
    if (text == NULL)
        return false;
    free(*out);
    *out = sstrdup(text);
    return true;
}

static bool variant_first_path(DBusMessageIter *variant, char **out) {
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_ARRAY)
        return false;

    DBusMessageIter array;
    dbus_message_iter_recurse(variant, &array);
    if (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_OBJECT_PATH)
        return false;

    return variant_path(&array, out);
}

/* Walk the a{sv} returned by GetAll, dispatching each key by name. */
static void parse_properties(DBusMessage *reply, nm_status_t *status, bool manager) {
    DBusMessageIter root, dict;
    if (!dbus_message_iter_init(reply, &root))
        return;
    if (dbus_message_iter_get_arg_type(&root) != DBUS_TYPE_ARRAY)
        return;
    dbus_message_iter_recurse(&root, &dict);

    while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, value;
        const char *key = NULL;

        dbus_message_iter_recurse(&dict, &entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
            dbus_message_iter_next(&dict);
            continue;
        }
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);

        if (key == NULL || dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
            dbus_message_iter_next(&dict);
            continue;
        }
        dbus_message_iter_recurse(&entry, &value);

        if (manager) {
            if (strcmp(key, "State") == 0)
                status->has_state = variant_uint32(&value, &status->state);
            else if (strcmp(key, "Connectivity") == 0)
                status->has_connectivity = variant_uint32(&value, &status->connectivity);
            else if (strcmp(key, "Metered") == 0)
                status->has_metered = variant_uint32(&value, &status->metered);
            else if (strcmp(key, "PrimaryConnection") == 0)
                variant_path(&value, &status->primary_connection);
        } else {
            if (strcmp(key, "State") == 0)
                status->has_active_state = variant_uint32(&value, &status->active_state);
            else if (strcmp(key, "Id") == 0)
                variant_string(&value, &status->id);
            else if (strcmp(key, "Type") == 0)
                variant_string(&value, &status->type);
            else if (strcmp(key, "Devices") == 0)
                variant_first_path(&value, &status->device_path);
        }

        dbus_message_iter_next(&dict);
    }
}

static bool nm_query(nm_status_t *status, int timeout_ms) {
    DBusConnection *connection = nm_connection();
    if (connection == NULL)
        return false;

    DBusMessage *reply = nm_get_all(connection, NM_PATH, NM_IFACE, timeout_ms);
    if (reply == NULL)
        return false;

    status->available = true;
    parse_properties(reply, status, true);
    dbus_message_unref(reply);

    if (status->primary_connection != NULL && strcmp(status->primary_connection, "/") != 0) {
        reply = nm_get_all(connection, status->primary_connection, NM_ACTIVE_IFACE, timeout_ms);
        if (reply != NULL) {
            parse_properties(reply, status, false);
            dbus_message_unref(reply);
        }

        if (status->device_path != NULL && strcmp(status->device_path, "/") != 0) {
            char *interface = nm_get_string(connection, status->device_path, NM_DEVICE_IFACE, "Interface", timeout_ms);
            if (interface != NULL) {
                free(status->device);
                status->device = interface;
            }
        }
    }

    return true;
}

#else /* !HAVE_NETWORKMANAGER */

static bool nm_query(nm_status_t *status, int timeout_ms) {
    (void)status;
    (void)timeout_ms;
    return false;
}

#endif

void print_networkmanager(networkmanager_ctx_t *ctx) {
    nm_status_t status;
    memset(&status, 0, sizeof(status));

    /* A misconfigured timeout must not turn the status bar into a hang. */
    int timeout_ms = ctx->timeout_ms;
    if (timeout_ms < 50)
        timeout_ms = 50;
    if (timeout_ms > 5000)
        timeout_ms = 5000;

    const bool available = nm_query(&status, timeout_ms);

    /* Connected means a globally routed connection. Local/site connections and
     * captive portals are reported as degraded, everything else as down. */
    const bool connected = available && status.has_state && status.state == NM_STATE_CONNECTED_GLOBAL;
    const bool degraded = available &&
                          (status.state == NM_STATE_CONNECTING ||
                           status.state == NM_STATE_CONNECTED_LOCAL ||
                           status.state == NM_STATE_CONNECTED_SITE ||
                           (status.has_connectivity &&
                            (status.connectivity == NM_CONNECTIVITY_PORTAL || status.connectivity == NM_CONNECTIVITY_LIMITED)));
    const bool up = connected || degraded;

    const char *format = up ? ctx->format_up : ctx->format_down;
    const char *color_key = connected ? "color_good" : (degraded ? "color_degraded" : "color_bad");

    char state[32];
    char connectivity[32];
    char metered[32];
    char active_state[32];
    snprintf(state, sizeof(state), "%s", available && status.has_state ? state_string(status.state) : "unavailable");
    snprintf(connectivity, sizeof(connectivity), "%s",
             available && status.has_connectivity ? connectivity_string(status.connectivity) : "unknown");
    snprintf(metered, sizeof(metered), "%s", available && status.has_metered ? metered_string(status.metered) : "unknown");
    snprintf(active_state, sizeof(active_state), "%s",
             available && status.has_active_state ? active_state_string(status.active_state) : "unknown");

    char *outwalk = ctx->buf;
    INSTANCE(ctx->title);
    START_COLOR(color_key);

    placeholder_t placeholders[] = {
        {.name = "%title", .value = ctx->title},
        /* Longer names must come first: "%connection_state" shares a prefix
         * with "%connection" and would otherwise be matched only partially. */
        {.name = "%connection_state", .value = active_state},
        {.name = "%state", .value = state},
        {.name = "%connectivity", .value = connectivity},
        {.name = "%metered", .value = metered},
        {.name = "%connection", .value = status.id},
        {.name = "%type", .value = status.type},
        {.name = "%device", .value = status.device},
    };

    char *formatted = format_placeholders(format, placeholders, (int)(sizeof(placeholders) / sizeof(placeholder_t)));
    OUTPUT_FORMATTED;
    free(formatted);

    END_COLOR;
    OUTPUT_FULL_TEXT(ctx->buf);
    nm_status_free(&status);
}
