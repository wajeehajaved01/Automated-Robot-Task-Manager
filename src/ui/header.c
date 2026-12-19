#include <stdlib.h>

#include "ui/header.h"
#include "ui/icons.h"

static void draw_brand_mark(GtkDrawingArea *area, cairo_t *cr, int width,
                            int height, gpointer user_data)
{
    double scale = MIN(width, height) / 32.0;

    (void)area;
    (void)user_data;
    cairo_save(cr);
    cairo_translate(cr, (width - 32.0 * scale) / 2.0,
                    (height - 32.0 * scale) / 2.0);
    cairo_scale(cr, scale, scale);

    cairo_set_source_rgba(cr, 0.06, 0.72, 0.51, 0.12);
    cairo_rectangle(cr, 1, 1, 30, 30);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.20, 0.76, 0.62, 0.48);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    cairo_set_source_rgb(cr, 0.18, 0.86, 0.63);
    cairo_set_line_width(cr, 1.8);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, 9, 10);
    cairo_line_to(cr, 9, 22);
    cairo_move_to(cr, 23, 10);
    cairo_line_to(cr, 23, 22);
    cairo_move_to(cr, 9, 11);
    cairo_line_to(cr, 23, 11);
    cairo_move_to(cr, 9, 16);
    cairo_line_to(cr, 23, 16);
    cairo_move_to(cr, 9, 21);
    cairo_line_to(cr, 23, 21);
    cairo_stroke(cr);

    cairo_set_source_rgb(cr, 0.38, 0.66, 1.0);
    cairo_set_line_width(cr, 1.8);
    cairo_move_to(cr, 8, 7);
    cairo_curve_to(cr, 13, 3, 21, 4, 25, 8);
    cairo_line_to(cr, 27, 8);
    cairo_move_to(cr, 25, 8);
    cairo_line_to(cr, 25, 5);
    cairo_stroke(cr);

    cairo_set_source_rgb(cr, 0.18, 0.86, 0.63);
    cairo_move_to(cr, 24, 25);
    cairo_curve_to(cr, 19, 29, 11, 28, 7, 24);
    cairo_line_to(cr, 5, 24);
    cairo_move_to(cr, 7, 24);
    cairo_line_to(cr, 7, 27);
    cairo_stroke(cr);
    cairo_restore(cr);
}

GtkWidget *ws_header_create_brand_mark(void)
{
    GtkWidget *mark = gtk_drawing_area_new();

    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(mark), 32);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(mark), 32);
    gtk_widget_set_size_request(mark, 32, 32);
    gtk_widget_add_css_class(mark, "ws-brand-mark");
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(mark), draw_brand_mark,
                                   NULL, NULL);
    return mark;
}

WsHeader *ws_header_new(void)
{
    WsHeader *header = g_new0(WsHeader, 1);
    GtkWidget *brand_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *logo = ws_header_create_brand_mark();
    GtkWidget *app_name = gtk_label_new("WareSync");
    GtkWidget *page_title = gtk_label_new("Overview");
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *live_status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    GtkWidget *live_dot = gtk_label_new("\xE2\x97\x8F");
    GtkWidget *live_label = gtk_label_new("LIVE");
    GtkWidget *notification = gtk_button_new();
    GtkWidget *profile = gtk_button_new();
    GtkWidget *avatar = gtk_label_new("WS");
    GtkWidget *profile_name = gtk_label_new("Operator");
    GtkWidget *profile_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *notification_image = ws_icon_new("bell", FALSE, 18);

    gtk_widget_set_size_request(notification_image, 18, 18);
    gtk_button_set_child(GTK_BUTTON(notification), notification_image);

    gtk_widget_add_css_class(app_name, "ws-header-title");
    gtk_widget_add_css_class(page_title, "ws-header-page");
    gtk_widget_add_css_class(live_status, "ws-header-live");
    gtk_widget_add_css_class(live_dot, "ws-status-dot");
    gtk_widget_add_css_class(live_dot, "ws-live-dot");
    gtk_widget_add_css_class(live_label, "ws-live-label");
    gtk_widget_set_valign(live_status, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(live_status), live_dot);
    gtk_box_append(GTK_BOX(live_status), live_label);
    gtk_widget_set_size_request(notification, 40, 40);
    gtk_widget_set_valign(notification, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(notification, "Notifications");
    gtk_accessible_update_property(GTK_ACCESSIBLE(notification),
                                   GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Notifications", -1);
    gtk_widget_add_css_class(notification, "ws-header-icon");

    gtk_label_set_xalign(GTK_LABEL(avatar), 0.5);
    gtk_widget_add_css_class(avatar, "ws-profile-avatar");
    gtk_widget_add_css_class(profile_name, "ws-header-title");
    gtk_widget_add_css_class(profile, "ws-profile");
    gtk_widget_set_tooltip_text(profile, "User profile (placeholder)");
    gtk_widget_set_size_request(profile, -1, 40);
    gtk_widget_set_valign(profile, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(profile_box), avatar);
    gtk_box_append(GTK_BOX(profile_box), profile_name);
    gtk_button_set_child(GTK_BUTTON(profile), profile_box);

    gtk_box_append(GTK_BOX(brand_box), logo);
    gtk_box_append(GTK_BOX(brand_box), app_name);
    gtk_box_append(GTK_BOX(brand_box), page_title);

    gtk_widget_set_hexpand(spacer, TRUE);

    header->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(header->root, "ws-header");
    gtk_box_append(GTK_BOX(header->root), brand_box);
    gtk_box_append(GTK_BOX(header->root), spacer);
    gtk_box_append(GTK_BOX(header->root), live_status);
    gtk_box_append(GTK_BOX(header->root), notification);
    gtk_box_append(GTK_BOX(header->root), profile);

    header->page_title = page_title;
    header->live_dot = live_dot;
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
