#include "ui/pages.h"

static const WsPageInfo pages[WS_PAGE_COUNT] = {
    { WS_PAGE_OVERVIEW, "Overview",
      "High-level warehouse status and daily activity will appear here.",
      "view-dashboard-symbolic" },
    { WS_PAGE_WAREHOUSE_SETUP, "Warehouse Setup",
      "Define warehouse zones, aisles and storage layout in a future phase.",
      "view-grid-symbolic" },
    { WS_PAGE_ROBOT_FLEET, "Robot Fleet",
      "Manage and inspect the robot fleet once simulation is integrated.",
      "robots-symbolic" },
    { WS_PAGE_ORDERS_MANAGEMENT, "Orders Management",
      "Review and organize warehouse orders in an upcoming phase.",
      "document-list-symbolic" },
    { WS_PAGE_TASK_SCHEDULER, "Task Scheduler",
      "Configure task scheduling and priority rules in a future phase.",
      "appointment-symbolic" },
    { WS_PAGE_INVENTORY, "Inventory",
      "Browse stock levels, locations and product records later on.",
      "package-symbolic" },
    { WS_PAGE_RESOURCES_DEADLOCKS, "Resources & Deadlocks",
      "Track shared resources and deadlock handling after backend integration.",
      "dialog-warning-symbolic" },
    { WS_PAGE_MONITORING_ANALYTICS, "Monitoring & Analytics",
      "View operational metrics and activity history in a later phase.",
      "graph-symbolic" },
    { WS_PAGE_SETTINGS, "Settings",
      "Application preferences and theme options will be added here.",
      "preferences-system-symbolic" }
};

static const gchar *page_names[WS_PAGE_COUNT] = {
    "overview",
    "warehouse-setup",
    "robot-fleet",
    "orders-management",
    "task-scheduler",
    "inventory",
    "resources-deadlocks",
    "monitoring-analytics",
    "settings"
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

static GtkWidget *create_empty_state(const WsPageInfo *info)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *card = gtk_frame_new(NULL);
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *icon = gtk_image_new_from_icon_name(info->icon_name);
    GtkWidget *title = gtk_label_new("Workspace ready");
    GtkWidget *desc = gtk_label_new(info->description);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_image_set_icon_size(GTK_IMAGE(icon), GTK_ICON_SIZE_LARGE);
    gtk_widget_add_css_class(icon, "ws-empty-icon");

    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_label_set_xalign(GTK_LABEL(desc), 0.0);
    gtk_label_set_wrap(GTK_LABEL(desc), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(desc), 72);
    gtk_widget_add_css_class(title, "ws-empty-title");
    gtk_widget_add_css_class(desc, "ws-empty-desc");

    gtk_widget_set_halign(bar, GTK_ALIGN_START);
    gtk_widget_set_size_request(bar, 180, -1);
    gtk_widget_add_css_class(bar, "ws-accent-bar");

    gtk_box_append(GTK_BOX(inner), icon);
    gtk_box_append(GTK_BOX(inner), title);
    gtk_box_append(GTK_BOX(inner), desc);
    gtk_box_append(GTK_BOX(inner), bar);

    gtk_widget_add_css_class(inner, "ws-card");
    gtk_widget_add_css_class(card, "ws-page-card");
    gtk_frame_set_child(GTK_FRAME(card), inner);

    gtk_box_append(GTK_BOX(box), card);
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, TRUE);
    gtk_widget_add_css_class(box, "ws-content");

    return box;
}

GtkWidget *ws_pages_create_stack(void)
{
    GtkWidget *stack = gtk_stack_new();
    gint i;

    gtk_stack_set_vhomogeneous(GTK_STACK(stack), TRUE);

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        GtkWidget *page_title = gtk_label_new(pages[i].title);
        GtkWidget *page_subtitle = gtk_label_new(
            "Phase 1 — GUI foundation");
        GtkWidget *empty = create_empty_state(&pages[i]);

        gtk_widget_add_css_class(page_title, "ws-page-title");
        gtk_widget_add_css_class(page_subtitle, "ws-page-subtitle");
        gtk_label_set_xalign(GTK_LABEL(page_title), 0.0);
        gtk_label_set_xalign(GTK_LABEL(page_subtitle), 0.0);

        gtk_box_append(GTK_BOX(page), page_title);
        gtk_box_append(GTK_BOX(page), page_subtitle);
        gtk_box_append(GTK_BOX(page), empty);
        gtk_widget_set_hexpand(empty, TRUE);
        gtk_widget_set_vexpand(empty, TRUE);

        gtk_widget_add_css_class(page, "ws-content");
        gtk_stack_add_named(GTK_STACK(stack), page, page_names[i]);
    }

    return stack;
}
