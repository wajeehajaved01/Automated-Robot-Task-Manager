#ifndef WARESYNC_WORKSPACE_H
#define WARESYNC_WORKSPACE_H

#include <gtk/gtk.h>

#include "waresync.h"

typedef struct WsWorkspace WsWorkspace;

typedef void (*WsWorkspaceActionCb)(gpointer user_data);

WsWorkspace *ws_workspace_new(void);
GtkWidget *ws_workspace_get_widget(WsWorkspace *workspace);
WsStatus ws_workspace_set_warehouse(WsWorkspace *workspace,
                                    WsWarehouse *warehouse);
void ws_workspace_set_parent(WsWorkspace *workspace, GtkWindow *parent);
void ws_workspace_set_callbacks(WsWorkspace *workspace,
                                WsWorkspaceActionCb on_switch_workspace,
                                WsWorkspaceActionCb on_quit,
                                gpointer user_data);
void ws_workspace_start_polling(WsWorkspace *workspace);
void ws_workspace_clear_warehouse(WsWorkspace *workspace);
void ws_workspace_open_config_dialog(WsWorkspace *workspace);
void ws_workspace_open_settings_dialog(WsWorkspace *workspace);
void ws_workspace_free(WsWorkspace *workspace);

#endif
