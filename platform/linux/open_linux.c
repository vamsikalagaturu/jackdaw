/* One jackdaw per session: the first owns the bus name JD_APP_ID and serves org.freedesktop.Application, as the
   Desktop Entry Specification's D-Bus activation has it; a later launch hands its link there and exits.
   https://specifications.freedesktop.org/desktop-entry-spec/latest/dbus.html */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <systemd/sd-bus.h>

#include "core/util.h"
#include "platform.h"
#include "raylib.h"

#define IFACE "org.freedesktop.Application"

static sd_bus *bus;
static char *path;
static char **queued;
static int nqueued, raise_asked;

static void queue(const char *uri)
{
    if (!uri || strncasecmp(uri, "mailto:", 7) != 0) return;
    queued = jd_realloc(queued, sizeof *queued * (size_t)(nqueued + 1));
    queued[nqueued++] = jd_strdup(uri);
}

static int on_activate(sd_bus_message *m, void *data, sd_bus_error *err)
{
    raise_asked = 1;
    return sd_bus_reply_method_return(m, NULL);
}

static int on_open(sd_bus_message *m, void *data, sd_bus_error *err)
{
    int r = sd_bus_message_enter_container(m, 'a', "s");
    if (r < 0) return r;
    const char *uri;
    while (sd_bus_message_read(m, "s", &uri) > 0) queue(uri);
    sd_bus_message_exit_container(m);
    raise_asked = 1;
    return sd_bus_reply_method_return(m, NULL);
}

static const sd_bus_vtable vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Activate", "a{sv}", "", on_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Open", "asa{sv}", "", on_open, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ActivateAction", "sava{sv}", "", on_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

/* the object path is the name with dots as slashes */
static char *object_path(void)
{
    char *p = jd_printf("/%s", JD_APP_ID);
    for (char *c = p; *c; c++)
        if (*c == '.') *c = '/';
    return p;
}

int plat_hand_off(const char *uri)
{
    if (sd_bus_open_user(&bus) < 0) {
        bus = NULL;
        queue(uri);
        return 0;
    }
    path = object_path();
    /* served before the name is taken, so a launch that finds the name finds the object too */
    int r = sd_bus_add_object_vtable(bus, NULL, path, IFACE, vtable, NULL);
    if (r >= 0) r = sd_bus_request_name(bus, JD_APP_ID, 0);
    if (r == -EEXIST) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        if (uri) r = sd_bus_call_method(bus, JD_APP_ID, path, IFACE, "Open", &err, NULL, "asa{sv}", 1, uri, 0);
        else r = sd_bus_call_method(bus, JD_APP_ID, path, IFACE, "Activate", &err, NULL, "a{sv}", 0);
        sd_bus_error_free(&err);
        sd_bus_flush_close_unref(bus);
        bus = NULL;
        /* a jackdaw holding the name but not answering: this one runs after all */
        if (r >= 0) return 1;
    } else if (r < 0) {
        sd_bus_flush_close_unref(bus);
        bus = NULL;
    }
    queue(uri);
    return 0;
}

char *plat_open_poll(void)
{
    if (bus)
        while (sd_bus_process(bus, NULL) > 0) {}
    if (raise_asked && IsWindowReady()) {
        raise_asked = 0;
        SetWindowFocused();
    }
    if (!nqueued) return NULL;
    char *uri = queued[0];
    memmove(queued, queued + 1, sizeof *queued * (size_t)--nqueued);
    return uri;
}
