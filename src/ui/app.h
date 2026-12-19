#ifndef WARESYNC_APP_H
#define WARESYNC_APP_H

#include <gtk/gtk.h>

#include "ui/header.h"
#include "ui/sidebar.h"
#include "ui/welcome.h"
#include "ui/warehouse_selection.h"
#include "ui/workspace.h"

typedef struct {
    GtkApplication *app;
    GtkWidget *window;
    GtkWidget *stack;
    GtkWidget *stack_pages;
    WsHeader *header;
    WsSidebar *sidebar;
    WsWelcome *welcome;
    WsWarehouseSelection *selection;
    WsWorkspace *workspace;
    gboolean startup_advanced;
} WsApp;

WsApp *ws_app_new(void);
int ws_app_run(WsApp *app, int *argc, char ***argv);
void ws_app_free(WsApp *app);

#endif
