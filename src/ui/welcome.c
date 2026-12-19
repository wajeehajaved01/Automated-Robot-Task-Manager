#include "ui/welcome.h"
#include "ui/header.h"

#include <math.h>

typedef struct {
    gdouble x;
    gdouble y;
} WsPoint;

static void draw_text(cairo_t *cr, const gchar *text, gdouble x, gdouble y,
                      gdouble size, gdouble red, gdouble green, gdouble blue)
{
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_set_source_rgb(cr, red, green, blue);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, text);
}

static void draw_trace(cairo_t *cr, const WsPoint *points, gsize count,
                       gdouble red, gdouble green, gdouble blue,
                       gdouble elapsed, gdouble phase)
{
    gdouble total_length = 0.0;
    gdouble position;
    gsize i;

    cairo_new_path(cr);
    cairo_move_to(cr, points[0].x, points[0].y);
    for (i = 1; i < count; ++i) {
        gdouble dx = points[i].x - points[i - 1].x;
        gdouble dy = points[i].y - points[i - 1].y;

        cairo_line_to(cr, points[i].x, points[i].y);
        total_length += sqrt(dx * dx + dy * dy);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, red, green, blue, 0.16);
    cairo_stroke(cr);

    position = fmod(elapsed * 24.0 + phase, total_length);
    for (i = 1; i < count; ++i) {
        gdouble dx = points[i].x - points[i - 1].x;
        gdouble dy = points[i].y - points[i - 1].y;
        gdouble segment_length = sqrt(dx * dx + dy * dy);

        if (position <= segment_length || i == count - 1) {
            gdouble fraction = segment_length > 0.0
                ? position / segment_length : 0.0;
            gdouble x = points[i - 1].x + dx * fraction;
            gdouble y = points[i - 1].y + dy * fraction;

            cairo_new_path(cr);
            cairo_arc(cr, x, y, 5.0, 0.0, 6.28318530718);
            cairo_set_source_rgba(cr, red, green, blue, 0.10);
            cairo_fill(cr);
            cairo_new_path(cr);
            cairo_arc(cr, x, y, 2.0, 0.0, 6.28318530718);
            cairo_set_source_rgba(cr, red, green, blue, 0.68);
            cairo_fill(cr);
            break;
        }
        position -= segment_length;
    }
}

static void add_chip(GtkWidget *container, const gchar *text)
{
    GtkWidget *chip = gtk_label_new(text);

    gtk_widget_add_css_class(chip, "ws-welcome-chip");
    gtk_widget_set_focusable(chip, TRUE);
    gtk_label_set_xalign(GTK_LABEL(chip), 0.0);
    gtk_box_append(GTK_BOX(container), chip);
}

static WsPoint cubic_point(gdouble t, WsPoint p0, WsPoint p1,
                           WsPoint p2, WsPoint p3)
{
    gdouble u = 1.0 - t;
    gdouble a = u * u * u;
    gdouble b = 3.0 * u * u * t;
    gdouble c = 3.0 * u * t * t;
    gdouble d = t * t * t;

    return (WsPoint) {
        a * p0.x + b * p1.x + c * p2.x + d * p3.x,
        a * p0.y + b * p1.y + c * p2.y + d * p3.y
    };
}

static WsPoint route_point(gdouble progress, gdouble *angle)
{
    const WsPoint start = { 52.0, 296.0 };
    const WsPoint middle = { 250.0, 296.0 };
    const WsPoint finish = { 452.0, 296.0 };
    const WsPoint first_control_1 = { 112.0, 264.0 };
    const WsPoint first_control_2 = { 190.0, 264.0 };
    const WsPoint second_control_1 = { 312.0, 328.0 };
    const WsPoint second_control_2 = { 390.0, 328.0 };
    WsPoint p0;
    WsPoint p1;
    WsPoint p2;
    WsPoint p3;
    WsPoint point;
    gdouble t;
    gdouble u;
    gdouble dx;
    gdouble dy;

    if (progress < 0.5) {
        p0 = start;
        p1 = first_control_1;
        p2 = first_control_2;
        p3 = middle;
        t = progress * 2.0;
    } else {
        p0 = middle;
        p1 = second_control_1;
        p2 = second_control_2;
        p3 = finish;
        t = (progress - 0.5) * 2.0;
    }

    point = cubic_point(t, p0, p1, p2, p3);
    u = 1.0 - t;
    dx = 3.0 * u * u * (p1.x - p0.x) +
         6.0 * u * t * (p2.x - p1.x) +
         3.0 * t * t * (p3.x - p2.x);
    dy = 3.0 * u * u * (p1.y - p0.y) +
         6.0 * u * t * (p2.y - p1.y) +
         3.0 * t * t * (p3.y - p2.y);
    *angle = atan2(dy, dx);
    return point;
}

static void draw_rack(cairo_t *cr, gdouble x, gdouble y, gdouble height,
                      gint variant)
{
    const gdouble width = 105.0;
    gint row;
    gint column;

    cairo_set_source_rgb(cr, 0.09, 0.14, 0.16);
    cairo_rectangle(cr, x, y, width, height);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.2);
    cairo_set_source_rgba(cr, 0.35, 0.50, 0.53, 0.48);
    cairo_stroke(cr);

    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, 0.42, 0.56, 0.58, 0.42);
    for (row = 1; row <= 3; ++row) {
        gdouble shelf_y = y + height * row / 4.0;

        cairo_move_to(cr, x, shelf_y);
        cairo_line_to(cr, x + width, shelf_y);
    }
    cairo_move_to(cr, x + 12.0, y);
    cairo_line_to(cr, x + 12.0, y + height);
    cairo_move_to(cr, x + width - 12.0, y);
    cairo_line_to(cr, x + width - 12.0, y + height);
    cairo_stroke(cr);

    for (row = 0; row < 3; ++row) {
        for (column = 0; column < 2; ++column) {
            gdouble crate_x = x + 20.0 + column * 36.0;
            gdouble crate_y = y + 9.0 + row * (height / 4.0);

            if ((row + column + variant) % 3 == 0) {
                cairo_set_source_rgba(cr, 0.20, 0.49, 0.89, 0.78);
            } else if ((row + column + variant) % 3 == 1) {
                cairo_set_source_rgba(cr, 0.08, 0.61, 0.43, 0.86);
            } else {
                cairo_set_source_rgba(cr, 0.20, 0.30, 0.33, 0.95);
            }
            cairo_rectangle(cr, crate_x, crate_y, 28.0, height / 5.2);
            cairo_fill(cr);
        }
    }
}

static void draw_robot(cairo_t *cr, WsPoint point, gdouble angle,
                      gdouble red, gdouble green, gdouble blue)
{
    cairo_save(cr);
    cairo_translate(cr, point.x, point.y);
    cairo_rotate(cr, angle);

    cairo_set_source_rgba(cr, red, green, blue, 0.16);
    cairo_arc(cr, 0.0, 0.0, 17.0, 0.0, 6.28318530718);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0.08, 0.15, 0.17);
    cairo_rectangle(cr, -12.0, -8.0, 24.0, 16.0);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.5);
    cairo_set_source_rgb(cr, red, green, blue);
    cairo_stroke(cr);

    cairo_set_source_rgba(cr, red, green, blue, 0.88);
    cairo_rectangle(cr, -5.0, -5.0, 10.0, 6.0);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0.03, 0.07, 0.08);
    cairo_arc(cr, -7.0, 8.0, 2.6, 0.0, 6.28318530718);
    cairo_arc(cr, 7.0, 8.0, 2.6, 0.0, 6.28318530718);
    cairo_fill(cr);
    cairo_restore(cr);
}

static void rounded_rectangle(cairo_t *cr, gdouble x, gdouble y,
                              gdouble width, gdouble height, gdouble radius)
{
    cairo_new_path(cr);
    cairo_move_to(cr, x + radius, y);
    cairo_line_to(cr, x + width - radius, y);
    cairo_arc(cr, x + width - radius, y + radius, radius,
              -1.57079632679, 0.0);
    cairo_line_to(cr, x + width, y + height - radius);
    cairo_arc(cr, x + width - radius, y + height - radius, radius,
              0.0, 1.57079632679);
    cairo_line_to(cr, x + radius, y + height);
    cairo_arc(cr, x + radius, y + height - radius, radius,
              1.57079632679, 3.14159265359);
    cairo_line_to(cr, x, y + radius);
    cairo_arc(cr, x + radius, y + radius, radius,
              3.14159265359, 4.71238898038);
    cairo_close_path(cr);
}

static void draw_status_pill(cairo_t *cr, gdouble elapsed)
{
    const gdouble x = 546.0;
    const gdouble y = 13.0;
    const gdouble width = 150.0;
    const gdouble height = 28.0;
    const gdouble center_x = x + width / 2.0;
    const gdouble center_y = y + height / 2.0;
    gdouble pulse = fmod(elapsed, 1.9) / 1.9;

    cairo_new_path(cr);
    cairo_arc(cr, center_x, center_y, 19.0 + pulse * 12.0,
              0.0, 6.28318530718);
    cairo_set_line_width(cr, 1.4);
    cairo_set_source_rgba(cr, 0.06, 0.73, 0.51, 0.24 * (1.0 - pulse));
    cairo_stroke(cr);

    cairo_set_source_rgba(cr, 0.05, 0.19, 0.15, 0.96);
    rounded_rectangle(cr, x, y, width, height, height / 2.0);
    cairo_fill_preserve(cr);
    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, 0.20, 0.76, 0.54, 0.45);
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 0.25, 0.92, 0.64);
    cairo_arc(cr, x + 14.0, center_y, 3.0, 0.0, 6.28318530718);
    cairo_fill(cr);
    draw_text(cr, "SYSTEM ONLINE", x + 25.0, y + 18.0, 9.0,
              0.72, 0.94, 0.84);
}

static void draw_metrics(cairo_t *cr)
{
    const gdouble x = 480.0;
    const gdouble width = 216.0;
    gint card;

    for (card = 0; card < 3; ++card) {
        const gdouble y = 74.0 + card * 94.0;
        const gdouble height = card == 2 ? 92.0 : 80.0;

        cairo_set_source_rgba(cr, 0.055, 0.095, 0.105, 0.96);
        cairo_rectangle(cr, x, y, width, height);
        cairo_fill_preserve(cr);
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 0.25, 0.36, 0.39, 0.62);
        cairo_stroke(cr);
    }

    draw_text(cr, "FLEET STATUS", x + 14.0, 94.0, 9.0,
              0.51, 0.62, 0.65);
    draw_text(cr, "08", x + 14.0, 128.0, 28.0, 0.94, 0.97, 0.97);
    draw_text(cr, "ACTIVE", x + 78.0, 126.0, 10.0, 0.20, 0.82, 0.56);
    cairo_set_source_rgba(cr, 0.14, 0.22, 0.24, 1.0);
    cairo_rectangle(cr, x + 14.0, 140.0, 184.0, 4.0);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.06, 0.68, 0.46, 0.94);
    cairo_rectangle(cr, x + 14.0, 140.0, 130.0, 4.0);
    cairo_fill(cr);

    draw_text(cr, "TASKS QUEUED", x + 14.0, 188.0, 9.0,
              0.51, 0.62, 0.65);
    draw_text(cr, "24", x + 14.0, 222.0, 28.0, 0.94, 0.97, 0.97);
    draw_text(cr, "OPTIMIZED", x + 78.0, 220.0, 10.0,
              0.39, 0.65, 0.99);
    cairo_set_source_rgba(cr, 0.14, 0.22, 0.24, 1.0);
    cairo_rectangle(cr, x + 14.0, 234.0, 184.0, 4.0);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.22, 0.49, 0.92, 0.94);
    cairo_rectangle(cr, x + 14.0, 234.0, 154.0, 4.0);
    cairo_fill(cr);

    draw_text(cr, "SYSTEM HEALTH", x + 14.0, 282.0, 9.0,
              0.51, 0.62, 0.65);
    cairo_set_line_width(cr, 1.8);
    cairo_set_source_rgba(cr, 0.13, 0.76, 0.54, 0.88);
    cairo_move_to(cr, x + 14.0, 326.0);
    cairo_line_to(cr, x + 42.0, 318.0);
    cairo_line_to(cr, x + 68.0, 323.0);
    cairo_line_to(cr, x + 96.0, 305.0);
    cairo_line_to(cr, x + 122.0, 313.0);
    cairo_line_to(cr, x + 150.0, 298.0);
    cairo_line_to(cr, x + 184.0, 302.0);
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 0.28, 0.90, 0.66);
    cairo_arc(cr, x + 184.0, 302.0, 3.0, 0.0, 6.28318530718);
    cairo_fill(cr);
    draw_text(cr, "NOMINAL  /  99.8%", x + 14.0, 346.0, 8.0,
              0.55, 0.69, 0.70);
}

static void draw_warehouse(GtkDrawingArea *area, cairo_t *cr, gint width,
                           gint height, gpointer user_data)
{
    static const WsPoint trace_a[] = {
        { 20.0, 70.0 }, { 34.0, 70.0 }, { 34.0, 90.0 }, { 52.0, 90.0 }
    };
    static const WsPoint trace_b[] = {
        { 462.0, 56.0 }, { 446.0, 56.0 }, { 446.0, 66.0 }, { 430.0, 66.0 }
    };
    static const WsPoint trace_c[] = {
        { 24.0, 352.0 }, { 40.0, 352.0 }, { 40.0, 370.0 }, { 58.0, 370.0 }
    };
    static const WsPoint trace_d[] = {
        { 456.0, 354.0 }, { 438.0, 354.0 }, { 438.0, 368.0 }, { 420.0, 368.0 }
    };
    WsWelcome *welcome = user_data;
    gdouble elapsed = welcome->animations_enabled
        ? welcome->elapsed_seconds : 0.0;
    gdouble scale = MIN((gdouble)width / 720.0, (gdouble)height / 420.0);
    gdouble offset_x = (width - 720.0 * scale) / 2.0;
    gdouble offset_y = (height - 420.0 * scale) / 2.0;
    const gdouble dashes[] = { 7.0, 9.0 };
    gint row;
    gint column;
    gdouble phase;
    gdouble progress;
    gdouble angle;
    WsPoint robot;

    (void)area;
    cairo_set_source_rgb(cr, 0.035, 0.060, 0.068);
    cairo_paint(cr);
    cairo_save(cr);
    cairo_translate(cr, offset_x, offset_y);
    cairo_scale(cr, scale, scale);

    cairo_set_source_rgb(cr, 0.045, 0.075, 0.083);
    cairo_rectangle(cr, 0.0, 0.0, 720.0, 420.0);
    cairo_fill(cr);
    cairo_set_line_width(cr, 0.6);
    cairo_set_source_rgba(cr, 0.30, 0.45, 0.47, 0.08);
    for (row = 0; row < 9; ++row) {
        cairo_move_to(cr, 0.0, 58.0 + row * 42.0);
        cairo_line_to(cr, 720.0, 58.0 + row * 42.0);
    }
    for (column = 0; column < 15; ++column) {
        cairo_move_to(cr, 24.0 + column * 48.0, 0.0);
        cairo_line_to(cr, 24.0 + column * 48.0, 420.0);
    }
    cairo_stroke(cr);

    draw_trace(cr, trace_a, G_N_ELEMENTS(trace_a), 0.18, 0.78, 0.75,
               elapsed, 0.0);
    draw_trace(cr, trace_b, G_N_ELEMENTS(trace_b), 0.12, 0.72, 0.52,
               elapsed, 0.7);
    draw_trace(cr, trace_c, G_N_ELEMENTS(trace_c), 0.12, 0.72, 0.52,
               elapsed, 1.4);
    draw_trace(cr, trace_d, G_N_ELEMENTS(trace_d), 0.18, 0.78, 0.75,
               elapsed, 2.1);

    draw_text(cr, "WAREHOUSE / AISLE 04", 24.0, 32.0, 10.0,
              0.50, 0.64, 0.67);
    draw_text(cr, "LIVE TELEMETRY", 24.0, 51.0, 8.0,
              0.36, 0.50, 0.53);
    draw_status_pill(cr, elapsed);

    draw_rack(cr, 28.0, 88.0, 166.0, 0);
    draw_rack(cr, 156.0, 78.0, 176.0, 1);
    draw_rack(cr, 284.0, 88.0, 166.0, 2);

    cairo_set_source_rgba(cr, 0.025, 0.045, 0.050, 0.94);
    cairo_rectangle(cr, 24.0, 267.0, 438.0, 91.0);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, 0.29, 0.42, 0.45, 0.25);
    cairo_move_to(cr, 24.0, 267.0);
    cairo_line_to(cr, 462.0, 267.0);
    cairo_move_to(cr, 24.0, 358.0);
    cairo_line_to(cr, 462.0, 358.0);
    cairo_stroke(cr);

    cairo_new_path(cr);
    cairo_move_to(cr, 52.0, 296.0);
    cairo_curve_to(cr, 112.0, 264.0, 190.0, 264.0, 250.0, 296.0);
    cairo_curve_to(cr, 312.0, 328.0, 390.0, 328.0, 452.0, 296.0);
    cairo_set_line_width(cr, 2.0);
    cairo_set_source_rgba(cr, 0.08, 0.72, 0.50, 0.18);
    cairo_stroke_preserve(cr);
    cairo_set_dash(cr, dashes, G_N_ELEMENTS(dashes),
                   -fmod(elapsed * 22.0, 16.0));
    cairo_set_line_width(cr, 1.5);
    cairo_set_source_rgba(cr, 0.17, 0.84, 0.59, 0.78);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0.0);

    phase = fmod(elapsed * 0.075 + 0.08, 2.0);
    progress = phase <= 1.0 ? phase : 2.0 - phase;
    robot = route_point(progress, &angle);
    draw_robot(cr, robot, phase <= 1.0 ? angle : angle + 3.14159265359,
               0.20, 0.86, 0.60);

    phase = fmod(elapsed * 0.058 + 1.12, 2.0);
    progress = phase <= 1.0 ? phase : 2.0 - phase;
    robot = route_point(progress, &angle);
    draw_robot(cr, robot, phase <= 1.0 ? angle : angle + 3.14159265359,
               0.30, 0.62, 0.98);

    draw_text(cr, "AUTONOMOUS FLEET  /  ROUTE ACTIVE", 34.0, 389.0, 8.0,
              0.40, 0.56, 0.59);
    draw_metrics(cr);
    cairo_restore(cr);
}

static void update_animation(WsWelcome *welcome);

static void on_animation_setting_changed(GObject *settings,
                                         GParamSpec *property,
                                         gpointer user_data)
{
    WsWelcome *welcome = user_data;

    (void)property;
    g_object_get(settings, "gtk-enable-animations",
                 &welcome->animations_enabled, NULL);
    update_animation(welcome);
    gtk_widget_queue_draw(welcome->drawing_area);
}

static gboolean on_animation_tick(GtkWidget *widget, GdkFrameClock *clock,
                                  gpointer user_data)
{
    WsWelcome *welcome = user_data;
    gint64 frame_time = gdk_frame_clock_get_frame_time(clock);

    if (!welcome->active || !welcome->animations_enabled) {
        welcome->tick_callback_id = 0;
        welcome->last_frame_time = 0;
        return G_SOURCE_REMOVE;
    }

    if (welcome->last_frame_time != 0 && frame_time > welcome->last_frame_time) {
        welcome->elapsed_seconds +=
            (frame_time - welcome->last_frame_time) / 1000000.0;
    }
    welcome->last_frame_time = frame_time;
    gtk_widget_queue_draw(widget);
    return G_SOURCE_CONTINUE;
}

static void update_animation(WsWelcome *welcome)
{
    if (welcome->active && welcome->animations_enabled &&
        welcome->tick_callback_id == 0) {
        welcome->last_frame_time = 0;
        welcome->tick_callback_id = gtk_widget_add_tick_callback(
            welcome->drawing_area, on_animation_tick, welcome, NULL);
    } else if ((!welcome->active || !welcome->animations_enabled) &&
               welcome->tick_callback_id != 0) {
        gtk_widget_remove_tick_callback(welcome->drawing_area,
                                        welcome->tick_callback_id);
        welcome->tick_callback_id = 0;
        welcome->last_frame_time = 0;
    }
}

static GtkWidget *create_illustration(WsWelcome *welcome)
{
    GtkWidget *frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *overlay = gtk_overlay_new();

    welcome->drawing_area = gtk_drawing_area_new();
    gtk_widget_add_css_class(welcome->drawing_area,
                             "ws-welcome-illustration");
    gtk_widget_set_hexpand(welcome->drawing_area, TRUE);
    gtk_widget_set_vexpand(welcome->drawing_area, TRUE);
    gtk_drawing_area_set_content_width(
        GTK_DRAWING_AREA(welcome->drawing_area), 720);
    gtk_drawing_area_set_content_height(
        GTK_DRAWING_AREA(welcome->drawing_area), 420);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(welcome->drawing_area),
                                   draw_warehouse, welcome, NULL);

    gtk_widget_add_css_class(frame, "ws-illustration-frame");
    gtk_widget_set_hexpand(frame, TRUE);
    gtk_widget_set_vexpand(frame, TRUE);
    gtk_widget_set_size_request(overlay, -1, 350);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), welcome->drawing_area);
    gtk_widget_set_hexpand(overlay, TRUE);
    gtk_widget_set_vexpand(overlay, TRUE);
    gtk_box_append(GTK_BOX(frame), overlay);
    return frame;
}

static void trigger_continue(WsWelcome *welcome)
{
    if (welcome == NULL || welcome->navigation_triggered) {
        return;
    }

    welcome->navigation_triggered = TRUE;
    if (welcome->callback != NULL) {
        welcome->callback(welcome->user_data);
    }
}

static void on_continue_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    trigger_continue(user_data);
}

static gboolean on_key_pressed(GtkEventControllerKey *controller,
                               guint keyval, guint keycode,
                               GdkModifierType state, gpointer user_data)
{
    (void)controller;
    (void)keycode;
    (void)state;

    if (keyval == GDK_KEY_space || keyval == GDK_KEY_Return ||
        keyval == GDK_KEY_KP_Enter) {
        trigger_continue(user_data);
        return TRUE;
    }

    return FALSE;
}

WsWelcome *ws_welcome_new(WsWelcomeContinueCallback callback,
                          gpointer user_data)
{
    WsWelcome *welcome = g_new0(WsWelcome, 1);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *brand_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *brand_mark = ws_header_create_brand_mark();
    GtkWidget *brand = gtk_label_new("WARESYNC");
    GtkWidget *version = gtk_label_new("STARTUP  /  V1.0");
    GtkWidget *top_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 48);
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *eyebrow = gtk_label_new("INTELLIGENT AUTOMATION PLATFORM");
    GtkWidget *title = gtk_label_new("WARESYNC");
    GtkWidget *tagline = gtk_label_new(
        "Intelligent Warehouse. Autonomous Operations.");
    GtkWidget *description = gtk_label_new(
        "Manage warehouse operations, coordinate autonomous robots, and "
        "optimize task execution through intelligent automation.");
    GtkWidget *chips = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *hint_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *hint_dot = gtk_label_new("\xE2\x97\x8F");
    GtkWidget *hint = gtk_label_new("PRESS SPACE TO CONTINUE");
    GtkWidget *footer_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *button_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *button_label = gtk_label_new("Continue");
    GtkWidget *button_arrow = gtk_image_new_from_icon_name("go-next-symbolic");
    GtkEventController *key_controller = gtk_event_controller_key_new();

    welcome->callback = callback;
    welcome->user_data = user_data;
    welcome->settings = gtk_settings_get_default();
    welcome->animations_enabled = TRUE;
    if (welcome->settings != NULL) {
        g_object_get(welcome->settings, "gtk-enable-animations",
                     &welcome->animations_enabled, NULL);
        welcome->animation_setting_handler = g_signal_connect(
            welcome->settings, "notify::gtk-enable-animations",
            G_CALLBACK(on_animation_setting_changed), welcome);
    }

    gtk_widget_add_css_class(top, "ws-welcome-top");
    gtk_widget_add_css_class(brand_box, "ws-brand-lockup");
    gtk_widget_add_css_class(brand, "ws-welcome-top-brand");
    gtk_widget_add_css_class(version, "ws-welcome-top-meta");
    gtk_label_set_xalign(GTK_LABEL(brand), 0.0);
    gtk_label_set_xalign(GTK_LABEL(version), 1.0);
    gtk_widget_set_hexpand(top_spacer, TRUE);

    gtk_box_append(GTK_BOX(brand_box), brand_mark);
    gtk_box_append(GTK_BOX(brand_box), brand);
    gtk_box_append(GTK_BOX(top), brand_box);
    gtk_box_append(GTK_BOX(top), top_spacer);
    gtk_box_append(GTK_BOX(top), version);

    gtk_widget_add_css_class(eyebrow, "ws-welcome-eyebrow");
    gtk_widget_add_css_class(title, "ws-welcome-title");
    gtk_widget_add_css_class(tagline, "ws-welcome-tagline");
    gtk_widget_add_css_class(description, "ws-welcome-description");
    gtk_label_set_xalign(GTK_LABEL(eyebrow), 0.0);
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_label_set_xalign(GTK_LABEL(tagline), 0.0);
    gtk_label_set_xalign(GTK_LABEL(description), 0.0);
    gtk_label_set_wrap(GTK_LABEL(description), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(description), 62);
    gtk_label_set_lines(GTK_LABEL(description), 3);

    gtk_widget_add_css_class(left, "ws-welcome-copy");
    gtk_widget_set_hexpand(left, TRUE);
    gtk_widget_set_valign(left, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(left), eyebrow);
    gtk_box_append(GTK_BOX(left), title);
    gtk_box_append(GTK_BOX(left), tagline);
    gtk_box_append(GTK_BOX(left), description);
    gtk_widget_set_margin_top(chips, 28);
    gtk_box_append(GTK_BOX(left), chips);
    add_chip(chips, "AUTONOMOUS ROBOTS");
    add_chip(chips, "TASK ORCHESTRATION");
    add_chip(chips, "LIVE OPERATIONS");

    gtk_widget_add_css_class(body, "ws-welcome-body");
    gtk_widget_set_hexpand(body, TRUE);
    gtk_widget_set_vexpand(body, TRUE);
    gtk_widget_set_valign(body, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(body), left);
    gtk_box_append(GTK_BOX(body), create_illustration(welcome));

    gtk_widget_add_css_class(hint_dot, "ws-hint-dot");
    gtk_widget_add_css_class(hint, "ws-key-hint");
    gtk_box_append(GTK_BOX(hint_box), hint_dot);
    gtk_box_append(GTK_BOX(hint_box), hint);
    gtk_widget_set_hexpand(footer_spacer, TRUE);

    welcome->continue_button = gtk_button_new();
    gtk_widget_add_css_class(welcome->continue_button, "ws-continue-button");
    gtk_widget_add_css_class(button_label, "ws-continue-label");
    gtk_image_set_icon_size(GTK_IMAGE(button_arrow), GTK_ICON_SIZE_NORMAL);
    gtk_box_append(GTK_BOX(button_content), button_label);
    gtk_box_append(GTK_BOX(button_content), button_arrow);
    gtk_button_set_child(GTK_BUTTON(welcome->continue_button), button_content);
    g_signal_connect(welcome->continue_button, "clicked",
                     G_CALLBACK(on_continue_clicked), welcome);

    gtk_widget_add_css_class(footer, "ws-welcome-footer");
    gtk_box_append(GTK_BOX(footer), hint_box);
    gtk_box_append(GTK_BOX(footer), footer_spacer);
    gtk_box_append(GTK_BOX(footer), welcome->continue_button);

    gtk_event_controller_set_propagation_phase(key_controller,
                                               GTK_PHASE_CAPTURE);
    g_signal_connect(key_controller, "key-pressed",
                     G_CALLBACK(on_key_pressed), welcome);

    welcome->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(welcome->root, "ws-welcome");
    gtk_widget_add_controller(welcome->root, key_controller);
    gtk_box_append(GTK_BOX(welcome->root), top);
    gtk_box_append(GTK_BOX(welcome->root), body);
    gtk_widget_set_vexpand(body, TRUE);
    gtk_box_append(GTK_BOX(welcome->root), footer);

    return welcome;
}

GtkWidget *ws_welcome_get_widget(WsWelcome *welcome)
{
    return welcome->root;
}

void ws_welcome_set_active(WsWelcome *welcome, gboolean active)
{
    if (welcome == NULL || welcome->active == active) {
        return;
    }

    welcome->active = active;
    update_animation(welcome);
    if (welcome->drawing_area != NULL) {
        gtk_widget_queue_draw(welcome->drawing_area);
    }
}

void ws_welcome_focus_default(WsWelcome *welcome)
{
    if (welcome != NULL && welcome->root != NULL) {
        gtk_widget_grab_focus(welcome->continue_button);
    }
}

void ws_welcome_free(WsWelcome *welcome)
{
    if (welcome == NULL) {
        return;
    }

    ws_welcome_set_active(welcome, FALSE);
    if (welcome->settings != NULL &&
        welcome->animation_setting_handler != 0) {
        g_signal_handler_disconnect(welcome->settings,
                                    welcome->animation_setting_handler);
    }
    g_free(welcome);
}
