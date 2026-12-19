#ifndef WARESYNC_WELCOME_H
#define WARESYNC_WELCOME_H

#include <gtk/gtk.h>

typedef void (*WsWelcomeContinueCallback)(gpointer user_data);

typedef struct {
    GtkWidget *root;
    GtkWidget *continue_button;
    GtkWidget *drawing_area;
    GtkSettings *settings;
    WsWelcomeContinueCallback callback;
    gpointer user_data;
    gboolean navigation_triggered;
    gboolean active;
    gboolean animations_enabled;
    guint tick_callback_id;
    gulong animation_setting_handler;
    gint64 last_frame_time;
    gdouble elapsed_seconds;
} WsWelcome;

WsWelcome *ws_welcome_new(WsWelcomeContinueCallback callback,
                          gpointer user_data);
GtkWidget *ws_welcome_get_widget(WsWelcome *welcome);
void ws_welcome_set_active(WsWelcome *welcome, gboolean active);
void ws_welcome_focus_default(WsWelcome *welcome);
void ws_welcome_free(WsWelcome *welcome);

#endif
