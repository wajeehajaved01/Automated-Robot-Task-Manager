#ifndef WARESYNC_WORKSPACE_H
#define WARESYNC_WORKSPACE_H

#include <gtk/gtk.h>

#include "waresync.h"
#include "ui/pages.h"

typedef struct WsWorkspace WsWorkspace;

WsWorkspace *ws_workspace_new(void);
GtkWidget *ws_workspace_get_stack(WsWorkspace *workspace);
GtkWidget *ws_workspace_create_page(WsWorkspace *workspace, WsPageId page);
WsStatus ws_workspace_set_warehouse(WsWorkspace *workspace,
                                    WsWarehouse *warehouse);
void ws_workspace_set_parent(WsWorkspace *workspace, GtkWindow *parent);
void ws_workspace_start_polling(WsWorkspace *workspace);
void ws_workspace_clear_warehouse(WsWorkspace *workspace);
void ws_workspace_free(WsWorkspace *workspace);

#endif
