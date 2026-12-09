#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "core/util.h"
#include "mail/fetch.h"
#include "platform.h"
#include "raylib.h"
#include "ui/fx.h"
#include "ui/icons.h"

/* the phone may sleep, or freeze the app, past a scheduled draft's time */
static void arm_scheduled(jd_app *app)
{
    int n = 0;
    int64_t drafts = app->view ? jd_store_special(app->view, "Drafts", NULL) : 0;
    jd_scheduled *due = drafts ? jd_store_scheduled(app->view, drafts, &n) : NULL;
    plat_wake_at(n ? due[0].send_at : 0);
    free(due);
}

void app_connect(jd_app *app)
{
    free(app->dir);
    app->dir = jd_account_dir(&app->account);
    char *db = jd_printf("%s/mail.db", app->dir);
    char err[512];
    jd_store_close(app->view);
    /* opened (and the schema created) here first, so the worker and the UI agree on it */
    app->view = jd_store_open(db, err, sizeof err);
    if (!app->view) {
        free(app->error);
        app->error = jd_strdup(err);
    } else {
        app->sync = jd_sync_start(&app->account, app->password, app->dir, db);
        char *images = jd_printf("%s/images", app->dir);
        app->fetcher = jd_fetcher_start(images);
        free(images);
        mail_reload(app);
        arm_scheduled(app);
    }
    free(db);
}

/* open compose tabs leave drafts behind; the worker sends what is queued before it stops */
void app_disconnect(jd_app *app)
{
    while (app->ntabs > 1) tab_close(app, app->ntabs - 1);
    /* a message waiting for Undo goes now */
    compose_held_flush(app);
    jd_sync_stop(app->sync);
    app->sync = NULL;
    compose_held_free(app);
    jd_fetcher_stop(app->fetcher);
    app->fetcher = NULL;
    jd_store_close(app->view);
    app->view = NULL;
    mail_view_reset(app);
}

static void handle_events(jd_app *app)
{
    jd_event ev;
    int changed = 0, bodies = 0;
    while (app->sync && jd_sync_poll(app->sync, &ev)) {
        switch (ev.kind) {
        case JD_EV_STATUS:
            free(app->status);
            app->status = jd_strdup(ev.text);
            if (ev.text) {
                free(app->error);
                app->error = NULL;
            }
            break;
        case JD_EV_ERROR:
            free(app->error);
            app->error = jd_strdup(ev.text);
            break;
        case JD_EV_AUTH: {
            char *why = jd_strdup(ev.text);
            jd_event_free(&ev);
            app_disconnect(app);
            form_open(app, why);
            free(why);
            return;
        }
        case JD_EV_CHANGED:
            changed = 1;
            pending_settled(app);
            break;
        case JD_EV_BODY:
            bodies = 1;
            mail_body_ready(app, ev.id);
            break;
        case JD_EV_SEARCH:
            mail_server_results(app, ev.id, ev.ids, ev.nids);
            break;
        case JD_EV_SENT:
            if (!calendar_sent(app, ev.id, ev.text)) compose_sent(app, ev.id, ev.text);
            break;
        case JD_EV_SAVED:
            compose_saved(app, ev.id, ev.text);
            break;
        case JD_EV_SIEVE:
            filters_loaded(app, &ev);
            break;
        case JD_EV_SIEVE_SAVED:
            filters_saved(app, ev.text);
            break;
        case JD_EV_SCHEDULED:
            if (ev.text) notify_user(app, "Scheduled message not sent: %s; it is in Drafts.", ev.text);
            else notify_user(app, "Sent: %s", ev.text2 && ev.text2[0] ? ev.text2 : "(no subject)");
            break;
        case JD_EV_NEW_MAIL:
            changed = 1;
            if (app->prefs.notify && (app->prefs.notify_focused || !IsWindowFocused())) {
                if (ev.count == 1) {
                    plat_notify(ev.text, ev.text2, notify_tag(app->cur, ev.id));
                } else {
                    char *summary = jd_printf("%d new messages", ev.count);
                    char *body = jd_printf("%s: %s", ev.text, ev.text2);
                    plat_notify(summary, body, notify_tag(app->cur, ev.id));
                    free(summary), free(body);
                }
            }
            break;
        }
        jd_event_free(&ev);
    }
    /* Downloaded bodies change only previews in the list: its rebuild waits until the list is still and comes at
       most every 1.5 s, as one rebuild per downloaded batch made scrolling stutter and jump */
    static int bodies_waiting;
    static float seen_scroll;
    static double still_since, reloaded_at;
    double now = GetTime();
    bodies_waiting |= bodies;
    if (app->list_scroll != seen_scroll || plat_finger_scrolling()) seen_scroll = app->list_scroll, still_since = now;
    if (!changed && bodies_waiting && now - still_since > 0.4 && now - reloaded_at > 1.5) changed = 1;
    if (changed) {
        mail_reload(app);
        arm_scheduled(app);
        bodies_waiting = 0, reloaded_at = now;
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--version") == 0) {
        printf("%s %s\n", JD_APP_NAME, jd_version);
        return 0;
    }
    if (plat_hand_off(argc > 1 ? argv[1] : NULL)) return 0;
    plat_init();
    /* a phone's GPU (and the emulator's) may offer no multisampled surface: asking for one leaves no window */
    if (!plat_touch()) SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI | FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    SetTraceLogLevel(LOG_WARNING);
    /* a phone's window is its whole screen */
    if (plat_touch()) InitWindow(0, 0, JD_APP_NAME);
    else InitWindow(1100, 720, JD_APP_NAME);
    SetExitKey(KEY_NULL);
    plat_window_ready();
    jd_app app = {.grouped = 1, .home = 1, .pane = PANE_LIST};
    app.ui.touch = plat_touch();
    jd_set_touch(app.ui.touch);

    int first_run = access(jd_settings_path(), F_OK) != 0;
    jd_prefs_load(&app.prefs);
    /* a phone starts with the room a phone has: icons for the folders, messages opening on their own */
    if (plat_touch() && first_run) app.prefs.reader_pos = 2, app.prefs.sidebar_rail = 1;
    tab_add(&app, TAB_MAIL);
    apply_prefs(&app);
    accounts_start(&app);
    calendar_start(&app);
    char *held_link = NULL;

    while (!WindowShouldClose()) {
        plat_frame(current_mode(&app) == MODE_INSERT);
        handle_events(&app);
        accounts_tick(&app);
        calendar_tick(&app);
        if (!app.show_form) update_tick(&app);
        char *url;
        int ok;
        while (app.fetcher && jd_fetch_poll(app.fetcher, &url, &ok)) {
            images_arrived(&app, url, ok);
            free(url);
        }
        int64_t tapped = plat_notify_poll();
        if (tapped) {
            /* another account's mail opens that account */
            int account;
            int64_t id;
            notify_untag(tapped, &account, &id);
            if (account != app.cur) account_switch(&app, account);
            if (account == app.cur) mail_open_message(&app, id);
            SetWindowFocused();
        }
        /* a link that comes before there is an account waits for one */
        char *link;
        while ((link = plat_open_poll())) {
            free(held_link);
            held_link = link;
        }
        if (held_link && !app.show_form) {
            compose_mailto(&app, held_link);
            free(held_link);
            held_link = NULL;
        }
        if (!app.show_form && IsKeyPressed(KEY_COMMA) && (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL)))
            settings_open(&app);
        jd_magnifier_frame();
        BeginDrawing();
        ClearBackground(JD_NORD0);
        jd_scale_begin();
        if (app.show_form) form_frame(&app);
        else mail_frame(&app);
        jd_field_menu_draw(&app.ui);
        fx_frame();
        jd_scale_end();
        jd_magnifier_draw();
        EndDrawing();
        if (app.print_tab) {
            if (app.print_tab <= app.ntabs) print_conv(&app, &app.tabs[app.print_tab - 1].conv);
            app.print_tab = 0;
        }
        if (app.print_message) {
            jd_conv one = {0};
            conv_open(&app, &one, jd_message_thread(app.view, app.print_message), app.print_message);
            print_conv(&app, &one);
            conv_close(&one);
            app.print_message = 0;
        }
    }
    free(held_link);
    pending_tick(&app, 1);
    app_disconnect(&app);
    accounts_stop(&app);
    calendar_quit(&app);
    plat_notify_shutdown();
    jd_account_free(&app.account);
    jd_prefs_free(&app.prefs);
    if (app.password) memset(app.password, 0, strlen(app.password));
    free(app.password), free(app.dir);
    conv_close(&app.tabs[0].conv);
    free(app.tabs);
    jd_editor_free(&app.filters.script);
    jd_field_free(&app.filters.name);
    jd_field_free(&app.search);
    jd_field_free(&app.dialog.field);
    for (int i = 0; i < F_COUNT; i++) jd_field_free(&app.fields[i]);
    jd_icons_unload();
    fonts_release(&app);
    CloseWindow();
    return 0;
}
