#ifndef WARESYNC_APP_H
#define WARESYNC_APP_H

#include <gtk/gtk.h>

#include "ui/header.h"
#include "ui/sidebar.h"

typedef struct {
    GtkApplication *app;
    GtkWidget *window;
    GtkWidget *stack;
    WsHeader *header;
    WsSidebar *sidebar;
} WsApp;

WsApp *ws_app_new(void);
int ws_app_run(WsApp *app, int *argc, char ***argv);
void ws_app_free(WsApp *app);

#endif
