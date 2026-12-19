#include "ui/pages.h"
#include "ui/workspace.h"

static const WsPageInfo pages[WS_PAGE_COUNT] = {
    { WS_PAGE_OVERVIEW, "Overview", "Live warehouse and robot activity.",
      "overview" },
    { WS_PAGE_INVENTORY, "Warehouse & Inventory",
      "Manage warehouse stock and save its configuration.",
      "inventory" },
    { WS_PAGE_ORDERS, "Orders & Scheduling",
      "Submit orders, generate batches, and configure scheduling.",
      "orders" },
    { WS_PAGE_METRICS, "Deadlocks & Metrics",
      "Inspect resource handling, scheduling metrics, and order history.",
      "metrics" }
};

static const gchar *page_names[WS_PAGE_COUNT] = {
    "overview",
    "inventory",
    "orders",
    "metrics"
};

const WsPageInfo *ws_get_page_info(WsPageId id)
{
    if (id < 0 || id >= WS_PAGE_COUNT) {
        return NULL;
    }
    return &pages[id];
}

const gchar *ws_pages_stack_page_name(WsPageId id)
{
    if (id < 0 || id >= WS_PAGE_COUNT) {
        return NULL;
    }
    return page_names[id];
}

GtkWidget *ws_pages_create_stack(WsWorkspace *workspace)
{
    GtkWidget *stack = gtk_stack_new();
    gint i;

    gtk_stack_set_vhomogeneous(GTK_STACK(stack), TRUE);

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        GtkWidget *page = ws_workspace_create_page(workspace, (WsPageId)i);
        gtk_stack_add_named(GTK_STACK(stack), page, page_names[i]);
    }

    return stack;
}
