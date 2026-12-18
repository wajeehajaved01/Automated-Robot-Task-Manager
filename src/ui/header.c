#include <stdlib.h>

#include "ui/header.h"

WsHeader *ws_header_new(void)
{
    WsHeader *header = g_new0(WsHeader, 1);
    GtkWidget *brand_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *logo = gtk_image_new_from_icon_name("system-run-symbolic");
    GtkWidget *app_name = gtk_label_new("WareSync");
    GtkWidget *page_title = gtk_label_new("Overview");
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *notification = gtk_button_new_from_icon_name(
        "notifications-symbolic");
    GtkWidget *profile = gtk_button_new();
    GtkWidget *avatar = gtk_label_new("WS");
    GtkWidget *profile_name = gtk_label_new("Operator");
    GtkWidget *profile_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    gtk_image_set_icon_size(GTK_IMAGE(logo), GTK_ICON_SIZE_LARGE);
    gtk_widget_add_css_class(logo, "ws-logo");
    gtk_widget_add_css_class(app_name, "ws-header-title");
    gtk_widget_add_css_class(page_title, "ws-header-page");
    gtk_widget_set_tooltip_text(notification, "Notifications (placeholder)");
    gtk_widget_add_css_class(notification, "ws-header-icon");

    gtk_label_set_xalign(GTK_LABEL(avatar), 0.5);
    gtk_widget_add_css_class(avatar, "ws-profile-avatar");
    gtk_widget_add_css_class(profile_name, "ws-header-title");
    gtk_widget_add_css_class(profile, "ws-profile");
    gtk_widget_set_tooltip_text(profile, "User profile (placeholder)");

    gtk_box_append(GTK_BOX(profile_box), avatar);
    gtk_box_append(GTK_BOX(profile_box), profile_name);
    gtk_button_set_child(GTK_BUTTON(profile), profile_box);

    gtk_box_append(GTK_BOX(brand_box), logo);
    gtk_box_append(GTK_BOX(brand_box), app_name);
    gtk_box_append(GTK_BOX(brand_box), page_title);

    gtk_widget_set_hexpand(spacer, TRUE);

    header->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(header->root, "ws-header");
    gtk_widget_add_css_class(header->root, "headerbar");
    gtk_box_append(GTK_BOX(header->root), brand_box);
    gtk_box_append(GTK_BOX(header->root), spacer);
    gtk_box_append(GTK_BOX(header->root), notification);
    gtk_box_append(GTK_BOX(header->root), profile);

    header->page_title = page_title;
    return header;
}

GtkWidget *ws_header_get_widget(WsHeader *header)
{
    return header->root;
}

void ws_header_set_page_title(WsHeader *header, const gchar *title)
{
    gtk_label_set_text(GTK_LABEL(header->page_title), title);
}

void ws_header_free(WsHeader *header)
{
    g_free(header);
}
