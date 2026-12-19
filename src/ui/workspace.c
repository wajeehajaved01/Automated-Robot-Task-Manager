#include "ui/workspace.h"
#include "ui/icons.h"

typedef struct {
    int id;
    WsRobotState state;
    char item[WS_MAX_NAME_LEN];
    int progress;
} WsRobotViz;

typedef enum {
    WS_ORDER_FILTER_ALL = 0,
    WS_ORDER_FILTER_PENDING,
    WS_ORDER_FILTER_ACTIVE,
    WS_ORDER_FILTER_COMPLETED,
    WS_ORDER_FILTER_FAILED,
    WS_ORDER_FILTER_COUNT
} WsOrderFilter;

struct WsWorkspace {
    GtkWidget *stack;
    GtkWindow *parent;
    WsWarehouse *warehouse;
    guint poll_source;
    GtkWidget *status[WS_PAGE_COUNT];
    GtkWidget *warehouse_name;
    GtkWidget *robot_count;
    GtkWidget *pending_count;
    GtkWidget *robot_rows;
    GtkWidget *floor_view;
    GtkWidget *inventory_rows;
    GtkWidget *order_rows;
    GtkWidget *orders_empty;
    GtkWidget *metrics_order_rows;
    GtkWidget *orders_completed;
    GtkWidget *orders_submitted;
    GtkWidget *orders_failed;
    GtkWidget *orders_deadlocked;
    GtkWidget *context_switches;
    GtkWidget *avg_wait;
    GtkWidget *avg_turnaround;
    GtkWidget *deadlock_state;
    GtkWidget *order_empty;
    GtkWidget *filter_buttons[WS_ORDER_FILTER_COUNT];
    GtkSwitch *prevent_deadlock_switch;
    GtkWidget *inventory_name_entry;
    GtkWidget *inventory_qty_spin;
    GtkWidget *order_name_entry;
    GtkWidget *order_qty_spin;
    GtkWidget *order_qty_error;
    GtkWidget *priority_spin;
    GtkWidget *submit_order_button;
    GtkWidget *batch_count_spin;
    GtkWidget *algo_dropdown;
    GtkWidget *global_algo_check;
    GtkWidget *ipc_button;
    GtkWidget *ipc_spinner;
    GtkWidget *ipc_label;
    GArray *robot_views;
    WsOrderFilter order_filter;
    int last_submitted_count;
    guint toast_source;
    guint ipc_timeout;
};

static GtkWidget *make_label(const gchar *text, const gchar *css_class)
{
    GtkWidget *label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    if (css_class != NULL) {
        gtk_widget_add_css_class(label, css_class);
    }
    return label;
}

static GtkWidget *make_page(WsPageId page, GtkWidget **content_out)
{
    const WsPageInfo *info = ws_get_page_info(page);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *title = make_label(info->title, "ws-page-title");
    GtkWidget *subtitle = make_label(info->description, "ws-page-subtitle");
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);

    gtk_widget_add_css_class(root, "ws-content");
    gtk_widget_set_vexpand(content, TRUE);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_box_append(GTK_BOX(root), title);
    gtk_box_append(GTK_BOX(root), subtitle);
    gtk_box_append(GTK_BOX(root), content);
    *content_out = content;
    return root;
}

static GtkWidget *make_card(const gchar *title, GtkWidget **body_out)
{
    GtkWidget *frame = gtk_frame_new(NULL);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    GtkWidget *heading = make_label(title, "ws-card-heading");

    gtk_widget_add_css_class(box, "ws-card");
    gtk_widget_add_css_class(frame, "ws-page-card");
    gtk_box_append(GTK_BOX(box), heading);
    gtk_frame_set_child(GTK_FRAME(frame), box);
    *body_out = box;
    return frame;
}

static GtkWidget *make_scroll_list(GtkWidget **list_out)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    GtkWidget *list = gtk_list_box_new();

    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_widget_add_css_class(list, "ws-data-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    *list_out = list;
    return scroll;
}

static GtkWidget *make_entry(const gchar *placeholder)
{
    GtkWidget *entry = gtk_entry_new();

    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_widget_set_hexpand(entry, TRUE);
    return entry;
}

static GtkWidget *make_order_field(const gchar *label_text, GtkWidget *input)
{
    GtkWidget *field = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *label = make_label(label_text, "ws-order-field-label");

    gtk_box_append(GTK_BOX(field), label);
    gtk_box_append(GTK_BOX(field), input);
    gtk_widget_set_hexpand(field, TRUE);
    return field;
}

static GtkWidget *make_quantity_spin(void)
{
    GtkWidget *spin = gtk_spin_button_new_with_range(0.01, 1000000.0, 0.5);

    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), 2);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), 1.0);
    gtk_widget_set_size_request(spin, 120, -1);
    return spin;
}

static void set_status(WsWorkspace *workspace, const gchar *message,
                       gboolean is_error)
{
    guint i;

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        if (workspace->status[i] == NULL) {
            continue;
        }
        gtk_label_set_text(GTK_LABEL(workspace->status[i]), message);
        if (is_error) {
            gtk_widget_add_css_class(workspace->status[i], "ws-status-error");
        } else {
            gtk_widget_remove_css_class(workspace->status[i], "ws-status-error");
        }
    }
}

static void clear_list(GtkWidget *list)
{
    GtkWidget *child;

    while ((child = gtk_widget_get_first_child(list)) != NULL) {
        gtk_list_box_remove(GTK_LIST_BOX(list), child);
    }
}

static void append_list_row(GtkWidget *list, const gchar *text)
{
    GtkWidget *row = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(row), 0.0);
    gtk_label_set_wrap(GTK_LABEL(row), TRUE);
    gtk_widget_add_css_class(row, "ws-list-row");
    gtk_list_box_append(GTK_LIST_BOX(list), row);
}

static gboolean clear_snapshot_toast(gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    guint i;

    workspace->toast_source = 0;
    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        if (workspace->status[i] != NULL) {
            gtk_widget_remove_css_class(workspace->status[i],
                                        "ws-snapshot-toast");
        }
    }
    return G_SOURCE_REMOVE;
}

static void show_snapshot_toast(WsWorkspace *workspace)
{
    guint i;

    set_status(workspace, "New order activity · live snapshot updated", FALSE);
    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        if (workspace->status[i] != NULL) {
            gtk_widget_add_css_class(workspace->status[i],
                                     "ws-snapshot-toast");
        }
    }
    if (workspace->toast_source != 0) {
        g_source_remove(workspace->toast_source);
    }
    workspace->toast_source = g_timeout_add(1100, clear_snapshot_toast,
                                            workspace);
}

static gboolean order_matches_filter(const WsOrder *order,
                                     WsOrderFilter filter)
{
    switch (filter) {
        case WS_ORDER_FILTER_PENDING:
            return order->state == WS_ORDER_PENDING;
        case WS_ORDER_FILTER_ACTIVE:
            return order->state == WS_ORDER_IN_PROGRESS;
        case WS_ORDER_FILTER_COMPLETED:
            return order->state == WS_ORDER_COMPLETED;
        case WS_ORDER_FILTER_FAILED:
            return order->state == WS_ORDER_FAILED_STOCK ||
                   order->state == WS_ORDER_FAILED_DEADLOCK;
        case WS_ORDER_FILTER_ALL:
        default:
            return TRUE;
    }
}

static void append_order_row(GtkWidget *list, const WsOrder *order)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *id = gtk_label_new(NULL);
    GtkWidget *item = gtk_label_new(order->item_name);
    GtkWidget *quantity = gtk_label_new(NULL);
    GtkWidget *priority = gtk_label_new(NULL);
    GtkWidget *state = gtk_label_new(
        waresync_order_state_to_str(order->state));
    gchar *text = g_strdup_printf("#%d", order->id);

    gtk_label_set_text(GTK_LABEL(id), text);
    g_free(text);
    text = g_strdup_printf("%.2f kg", order->quantity_kg);
    gtk_label_set_text(GTK_LABEL(quantity), text);
    g_free(text);
    text = g_strdup_printf("P%d", order->priority);
    gtk_label_set_text(GTK_LABEL(priority), text);
    g_free(text);

    gtk_widget_set_size_request(id, 58, -1);
    gtk_widget_set_size_request(quantity, 82, -1);
    gtk_widget_set_size_request(priority, 40, -1);
    gtk_widget_set_size_request(state, 142, -1);
    gtk_widget_set_hexpand(item, TRUE);
    gtk_label_set_xalign(GTK_LABEL(id), 0.0);
    gtk_label_set_xalign(GTK_LABEL(item), 0.0);
    gtk_label_set_xalign(GTK_LABEL(quantity), 1.0);
    gtk_label_set_xalign(GTK_LABEL(priority), 0.5);
    gtk_label_set_xalign(GTK_LABEL(state), 0.0);
    gtk_widget_add_css_class(row, "ws-order-row");
    gtk_widget_add_css_class(state, "ws-order-state");
    gtk_box_append(GTK_BOX(row), id);
    gtk_box_append(GTK_BOX(row), item);
    gtk_box_append(GTK_BOX(row), quantity);
    gtk_box_append(GTK_BOX(row), priority);
    gtk_box_append(GTK_BOX(row), state);
    gtk_list_box_append(GTK_LIST_BOX(list), row);
}

static void append_recent_order_row(GtkWidget *list, const WsOrder *order,
                                    WsSchedAlgo configured_algo)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *id = gtk_label_new(NULL);
    GtkWidget *item = gtk_label_new(order->item_name);
    GtkWidget *quantity = gtk_label_new(NULL);
    GtkWidget *priority = gtk_label_new(NULL);
    GtkWidget *algorithm = gtk_label_new(waresync_algo_to_str(
        configured_algo));
    GtkWidget *state = gtk_label_new(NULL);
    GtkWidget *time = gtk_label_new(NULL);
    gchar *text = g_strdup_printf("#%d", order->id);

    gtk_label_set_text(GTK_LABEL(id), text);
    g_free(text);
    text = g_strdup_printf("%.2f kg", order->quantity_kg);
    gtk_label_set_text(GTK_LABEL(quantity), text);
    g_free(text);
    text = g_strdup_printf("P%d", order->priority);
    gtk_label_set_text(GTK_LABEL(priority), text);
    g_free(text);
    text = g_strdup_printf("T+%.1fs", order->arrival_ms / 1000.0);
    gtk_label_set_text(GTK_LABEL(time), text);
    g_free(text);

    switch (order->state) {
        case WS_ORDER_PENDING:
            gtk_label_set_text(GTK_LABEL(state), "Pending");
            gtk_widget_add_css_class(state, "ws-order-status-pending");
            break;
        case WS_ORDER_IN_PROGRESS:
            gtk_label_set_text(GTK_LABEL(state), "In progress");
            gtk_widget_add_css_class(state, "ws-order-status-active");
            break;
        case WS_ORDER_COMPLETED:
            gtk_label_set_text(GTK_LABEL(state), "Completed");
            gtk_widget_add_css_class(state, "ws-order-status-completed");
            break;
        case WS_ORDER_FAILED_STOCK:
            gtk_label_set_text(GTK_LABEL(state), "Stock failed");
            gtk_widget_add_css_class(state, "ws-order-status-failed");
            break;
        case WS_ORDER_FAILED_DEADLOCK:
            gtk_label_set_text(GTK_LABEL(state), "Deadlock");
            gtk_widget_add_css_class(state, "ws-order-status-failed");
            break;
    }

    gtk_widget_set_size_request(id, 48, -1);
    gtk_widget_set_size_request(quantity, 70, -1);
    gtk_widget_set_size_request(priority, 40, -1);
    gtk_widget_set_size_request(algorithm, 112, -1);
    gtk_widget_set_size_request(state, 94, -1);
    gtk_widget_set_size_request(time, 68, -1);
    gtk_widget_set_hexpand(item, TRUE);
    gtk_label_set_xalign(GTK_LABEL(id), 0.0);
    gtk_label_set_xalign(GTK_LABEL(item), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(quantity), 1.0);
    gtk_label_set_xalign(GTK_LABEL(priority), 0.5);
    gtk_label_set_xalign(GTK_LABEL(algorithm), 0.0);
    gtk_label_set_xalign(GTK_LABEL(state), 0.5);
    gtk_label_set_xalign(GTK_LABEL(time), 1.0);
    gtk_widget_add_css_class(row, "ws-order-row");
    gtk_widget_add_css_class(id, "ws-order-cell");
    gtk_widget_add_css_class(item, "ws-order-cell");
    gtk_widget_add_css_class(quantity, "ws-order-cell");
    gtk_widget_add_css_class(priority, "ws-order-cell");
    gtk_widget_add_css_class(algorithm, "ws-order-live-config");
    gtk_widget_add_css_class(state, "ws-order-status");
    gtk_widget_add_css_class(time, "ws-order-cell");
    gtk_widget_set_tooltip_text(
        GTK_WIDGET(algorithm),
        "Live configuration: current scheduler setting, not per-order history.");
    gtk_widget_set_tooltip_text(GTK_WIDGET(time),
                                "Relative to the simulation start.");
    gtk_box_append(GTK_BOX(row), id);
    gtk_box_append(GTK_BOX(row), item);
    gtk_box_append(GTK_BOX(row), quantity);
    gtk_box_append(GTK_BOX(row), priority);
    gtk_box_append(GTK_BOX(row), algorithm);
    gtk_box_append(GTK_BOX(row), state);
    gtk_box_append(GTK_BOX(row), time);
    gtk_list_box_append(GTK_LIST_BOX(list), row);
}

static void set_deadlock_badge(WsWorkspace *workspace,
                               const WsSnapshot *snapshot)
{
    const gchar *label;
    const gchar *mode_class;

    if (snapshot->deadlock_detected) {
        label = "DEADLOCK DETECTED";
        mode_class = "ws-mode-alert";
    } else if (snapshot->prevent_deadlock) {
        label = "PREVENTION ON";
        mode_class = "ws-mode-safe";
    } else {
        label = "DEMO MODE";
        mode_class = "ws-mode-demo";
    }
    gtk_label_set_text(GTK_LABEL(workspace->deadlock_state), label);
    gtk_widget_remove_css_class(workspace->deadlock_state, "ws-mode-safe");
    gtk_widget_remove_css_class(workspace->deadlock_state, "ws-mode-demo");
    gtk_widget_remove_css_class(workspace->deadlock_state, "ws-mode-alert");
    gtk_widget_add_css_class(workspace->deadlock_state, mode_class);
}

static void draw_floor(GtkDrawingArea *area, cairo_t *cr, int width, int height,
                       gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    const double tile_w = 76.0;
    const double tile_h = 36.0;
    int columns = MAX(1, (int)(width / tile_w));
    int rows = MAX(1, (int)(height / tile_h));
    int i;
    int row;

    (void)area;
    cairo_set_source_rgb(cr, 0.055, 0.085, 0.09);
    cairo_paint(cr);
    cairo_set_line_width(cr, 1.0);
    for (row = 0; row <= rows; ++row) {
        for (i = 0; i <= columns; ++i) {
            double x = i * tile_w;
            double y = row * tile_h;

            cairo_move_to(cr, x, y + tile_h / 2.0);
            cairo_line_to(cr, x + tile_w / 2.0, y);
            cairo_line_to(cr, x + tile_w, y + tile_h / 2.0);
            cairo_line_to(cr, x + tile_w / 2.0, y + tile_h);
            cairo_close_path(cr);
        }
    }
    cairo_set_source_rgba(cr, 0.20, 0.42, 0.39, 0.34);
    cairo_stroke(cr);

    for (i = 0; i < (int)workspace->robot_views->len; ++i) {
        const WsRobotViz *robot = &g_array_index(workspace->robot_views,
                                                 WsRobotViz, i);
        double x = 26.0 + (i % MAX(columns / 2, 1)) * 150.0;
        double y = 30.0 + (i / MAX(columns / 2, 1)) * 92.0;
        double progress = CLAMP(robot->progress, 0, 100) / 100.0;
        const char *state = waresync_robot_state_to_str(robot->state);
        char robot_name[16];

        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.35);
        cairo_rectangle(cr, x + 7, y + 22, 62, 16);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.04, 0.55, 0.39);
        cairo_move_to(cr, x, y + 14);
        cairo_line_to(cr, x + 23, y + 2);
        cairo_line_to(cr, x + 46, y + 14);
        cairo_line_to(cr, x + 23, y + 26);
        cairo_close_path(cr);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.08, 0.72, 0.51);
        cairo_rectangle(cr, x + 8, y + 14, 30, 20);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 0.75, 0.98, 0.89);
        cairo_arc(cr, x + 16, y + 35, 3.2, 0, 2 * G_PI);
        cairo_arc(cr, x + 33, y + 35, 3.2, 0, 2 * G_PI);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.88, 0.95, 0.92);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 11);
        cairo_move_to(cr, x + 51, y + 9);
        g_snprintf(robot_name, sizeof(robot_name), "R%d", robot->id);
        cairo_show_text(cr, robot_name);
        cairo_set_font_size(cr, 9);
        cairo_move_to(cr, x + 52, y + 22);
        cairo_show_text(cr, state);

        cairo_set_source_rgba(cr, 0.15, 0.24, 0.25, 0.9);
        cairo_rectangle(cr, x, y + 47, 110, 5);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 0.06, 0.78, 0.54);
        cairo_rectangle(cr, x, y + 47, 110 * progress, 5);
        cairo_fill(cr);
        if (robot->item[0] != '\0') {
            cairo_set_source_rgb(cr, 0.62, 0.73, 0.72);
            cairo_set_font_size(cr, 9);
            cairo_move_to(cr, x, y + 66);
            cairo_show_text(cr, robot->item);
        }
    }
}

static WsSchedAlgo selected_algo(WsWorkspace *workspace)
{
    switch (gtk_drop_down_get_selected(
                GTK_DROP_DOWN(workspace->algo_dropdown))) {
        case 1: return WS_ALGO_SJF;
        case 2: return WS_ALGO_PRIORITY;
        case 3: return WS_ALGO_RR;
        case 0:
        default: return WS_ALGO_FCFS;
    }
}

static WsStatus apply_scheduling(WsWorkspace *workspace)
{
    WsSchedAlgo algo;
    gboolean use_global;

    if (workspace->warehouse == NULL) {
        return WS_ERR_NOT_RUNNING;
    }

    algo = selected_algo(workspace);
    use_global = gtk_check_button_get_active(
        GTK_CHECK_BUTTON(workspace->global_algo_check));
    if (use_global) {
        return waresync_set_global_algo(workspace->warehouse, true, algo);
    }
    return WS_OK;
}

static WsStatus apply_per_robot_algo(WsWorkspace *workspace)
{
    WsSchedAlgo algo = selected_algo(workspace);
    int i;

    if (workspace->warehouse == NULL) {
        return WS_ERR_NOT_RUNNING;
    }
    for (i = 1; i <= workspace->warehouse->robot_count; ++i) {
        WsStatus status = waresync_set_robot_algo(workspace->warehouse, i,
                                                  algo);
        if (status != WS_OK) {
            return status;
        }
    }
    return WS_OK;
}

static void on_algorithm_changed(GObject *object, GParamSpec *pspec,
                                 gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    WsStatus status;

    (void)object;
    (void)pspec;
    status = gtk_check_button_get_active(
                 GTK_CHECK_BUTTON(workspace->global_algo_check))
        ? apply_scheduling(workspace)
        : apply_per_robot_algo(workspace);
    if (status != WS_OK && status != WS_ERR_NOT_RUNNING) {
        set_status(workspace, waresync_status_to_str(status), TRUE);
    }
}

static void on_global_algo_toggled(GtkCheckButton *button, gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    WsStatus status;

    if (workspace->warehouse == NULL) {
        return;
    }
    status = waresync_set_global_algo(
        workspace->warehouse, gtk_check_button_get_active(button),
        selected_algo(workspace));
    if (status != WS_OK && status != WS_ERR_NOT_RUNNING) {
        set_status(workspace, waresync_status_to_str(status), TRUE);
    }
}

static gboolean on_deadlock_state_set(GtkSwitch *toggle, gboolean state,
                                      gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    WsStatus status;

    (void)toggle;
    if (workspace->warehouse == NULL) {
        return FALSE;
    }
    status = waresync_set_deadlock_prevention(workspace->warehouse, state);
    if (status != WS_OK) {
        set_status(workspace, waresync_status_to_str(status), TRUE);
        return TRUE;
    }
    return FALSE;
}

static void on_order_filter_toggled(GtkToggleButton *button,
                                    gpointer user_data)
{
    WsWorkspace *workspace = user_data;

    if (!gtk_toggle_button_get_active(button)) {
        return;
    }
    workspace->order_filter = (WsOrderFilter)GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(button), "ws-order-filter"));
}

static gboolean refresh_snapshot(gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    WsSnapshot snapshot;
    WsStatus status;
    gchar *text;
    int i;

    if (workspace->warehouse == NULL) {
        return G_SOURCE_CONTINUE;
    }

    status = waresync_get_snapshot(workspace->warehouse, &snapshot);
    if (status != WS_OK) {
        set_status(workspace, waresync_status_to_str(status), TRUE);
        return G_SOURCE_CONTINUE;
    }

    if (workspace->last_submitted_count >= 0 &&
        snapshot.metrics.total_orders_submitted >
            workspace->last_submitted_count) {
        show_snapshot_toast(workspace);
    }
    workspace->last_submitted_count =
        snapshot.metrics.total_orders_submitted;

    text = g_strdup_printf("%s  ·  %s", snapshot.warehouse_name,
                           snapshot.running ? "Simulation running"
                                            : "Simulation stopped");
    gtk_label_set_text(GTK_LABEL(workspace->warehouse_name), text);
    g_free(text);
    text = g_strdup_printf("%d robots", snapshot.robot_count);
    gtk_label_set_text(GTK_LABEL(workspace->robot_count), text);
    g_free(text);
    text = g_strdup_printf("%d pending", snapshot.pending_queue_count);
    gtk_label_set_text(GTK_LABEL(workspace->pending_count), text);
    g_free(text);

    text = g_strdup_printf("%d", snapshot.metrics.orders_completed);
    gtk_label_set_text(GTK_LABEL(workspace->orders_completed), text);
    g_free(text);
    text = g_strdup_printf("%d",
                           snapshot.metrics.orders_failed_stock +
                           snapshot.metrics.orders_failed_deadlock);
    gtk_label_set_text(GTK_LABEL(workspace->orders_failed), text);
    g_free(text);
    text = g_strdup_printf("%d", snapshot.metrics.total_context_switches);
    gtk_label_set_text(GTK_LABEL(workspace->context_switches), text);
    g_free(text);
    text = g_strdup_printf("%.1f ms", snapshot.metrics.avg_waiting_ms);
    gtk_label_set_text(GTK_LABEL(workspace->avg_wait), text);
    g_free(text);
    text = g_strdup_printf("%.1f ms", snapshot.metrics.avg_turnaround_ms);
    gtk_label_set_text(GTK_LABEL(workspace->avg_turnaround), text);
    g_free(text);
    text = g_strdup_printf("%d", snapshot.metrics.total_orders_submitted);
    gtk_label_set_text(GTK_LABEL(workspace->orders_submitted), text);
    g_free(text);
    text = g_strdup_printf("%d", snapshot.metrics.orders_failed_deadlock);
    gtk_label_set_text(GTK_LABEL(workspace->orders_deadlocked), text);
    g_free(text);
    set_deadlock_badge(workspace, &snapshot);

    if (gtk_switch_get_active(workspace->prevent_deadlock_switch) !=
        snapshot.prevent_deadlock) {
        gtk_switch_set_active(workspace->prevent_deadlock_switch,
                              snapshot.prevent_deadlock);
    }

    clear_list(workspace->robot_rows);
    g_array_set_size(workspace->robot_views, 0);
    for (i = 0; snapshot.robots != NULL && i < snapshot.robot_count; ++i) {
        const WsRobot *robot = &snapshot.robots[i];
        WsRobotViz robot_viz = { .id = robot->id, .state = robot->state,
                                 .progress = robot->progress_pct };
        g_strlcpy(robot_viz.item, robot->current_item,
                  sizeof(robot_viz.item));
        g_array_append_val(workspace->robot_views, robot_viz);
        text = g_strdup_printf("Robot %d  ·  %s  ·  %s  ·  %d%%",
                               robot->id,
                               waresync_robot_state_to_str(robot->state),
                               robot->current_item[0] != '\0'
                                   ? robot->current_item : "Available",
                               robot->progress_pct);
        append_list_row(workspace->robot_rows, text);
        g_free(text);
    }
    gtk_widget_queue_draw(workspace->floor_view);

    clear_list(workspace->inventory_rows);
    for (i = 0; snapshot.items != NULL && i < snapshot.item_count; ++i) {
        text = g_strdup_printf("%s  ·  %.2f kg",
                               snapshot.items[i].name,
                               snapshot.items[i].quantity_kg);
        append_list_row(workspace->inventory_rows, text);
        g_free(text);
    }

    clear_list(workspace->order_rows);
    clear_list(workspace->metrics_order_rows);
    {
        int visible_count = 0;

        for (i = snapshot.orders != NULL ? snapshot.order_count - 1 : -1;
             i >= 0; --i) {
            const WsOrder *order = &snapshot.orders[i];

            append_recent_order_row(workspace->order_rows, order,
                                    selected_algo(workspace));
            if (order_matches_filter(order, workspace->order_filter)) {
                append_order_row(workspace->metrics_order_rows, order);
                ++visible_count;
            }
        }
        gtk_widget_set_visible(workspace->orders_empty,
                               snapshot.order_count == 0);
        gtk_widget_set_visible(workspace->order_empty, visible_count == 0);
        if (snapshot.order_count == 0) {
            gtk_label_set_text(GTK_LABEL(workspace->order_empty),
                               "No orders yet. Submit or generate an order to start the history.");
        } else {
            gtk_label_set_text(GTK_LABEL(workspace->order_empty),
                               "No orders match this filter. Choose another status to see history.");
        }
    }

    waresync_free_snapshot(&snapshot);
    return G_SOURCE_CONTINUE;
}

static const gchar *inventory_item_name(WsWorkspace *workspace)
{
    return gtk_editable_get_text(
        GTK_EDITABLE(workspace->inventory_name_entry));
}

static void on_inventory_action(GtkButton *button, gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    const gchar *name = inventory_item_name(workspace);
    const gchar *action = g_object_get_data(G_OBJECT(button), "ws-inventory-action");
    WsStatus status;

    if (workspace->warehouse == NULL || name[0] == '\0') {
        set_status(workspace, "Select a warehouse and enter an item name.",
                   TRUE);
        return;
    }

    if (g_strcmp0(action, "add") == 0) {
        status = waresync_add_item(
            workspace->warehouse, name,
            gtk_spin_button_get_value(
                GTK_SPIN_BUTTON(workspace->inventory_qty_spin)));
    } else if (g_strcmp0(action, "update") == 0) {
        status = waresync_update_item(
            workspace->warehouse, name,
            gtk_spin_button_get_value(
                GTK_SPIN_BUTTON(workspace->inventory_qty_spin)));
    } else {
        status = waresync_remove_item(workspace->warehouse, name);
    }

    set_status(workspace, waresync_status_to_str(status), status != WS_OK);
}

static GtkWidget *inventory_button(WsWorkspace *workspace, const gchar *label,
                                   const gchar *action)
{
    GtkWidget *button = gtk_button_new_with_label(label);

    g_object_set_data(G_OBJECT(button), "ws-inventory-action", (gpointer)action);
    gtk_widget_add_css_class(button, "ws-action-button");
    g_signal_connect(button, "clicked", G_CALLBACK(on_inventory_action),
                     workspace);
    return button;
}

static void on_save_file_done(GObject *source, GAsyncResult *result,
                              gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result,
                                              &error);
    gchar *path;
    WsStatus status;

    if (file == NULL) {
        if (error != NULL && !g_error_matches(error, GTK_DIALOG_ERROR,
                                              GTK_DIALOG_ERROR_DISMISSED)) {
            set_status(workspace, error->message, TRUE);
        }
        g_clear_error(&error);
        return;
    }

    path = g_file_get_path(file);
    if (path == NULL || workspace->warehouse == NULL) {
        set_status(workspace, "Unable to resolve the selected save path.",
                   TRUE);
    } else {
        status = waresync_save_file(workspace->warehouse, path);
        set_status(workspace, waresync_status_to_str(status),
                   status != WS_OK);
    }
    g_free(path);
    g_object_unref(file);
}

static void on_save_clicked(GtkButton *button, gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    GtkFileDialog *dialog;
    GListStore *filters;
    GtkFileFilter *filter;

    (void)button;
    if (workspace->warehouse == NULL) {
        set_status(workspace, "Create or load a warehouse before saving.",
                   TRUE);
        return;
    }

    dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Save warehouse configuration");
    gtk_file_dialog_set_initial_name(dialog, "warehouse.txt");
    filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Warehouse text files");
    gtk_file_filter_add_pattern(filter, "*.txt");
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    gtk_file_dialog_save(dialog, workspace->parent, NULL,
                         on_save_file_done, workspace);
    g_object_unref(filter);
    g_object_unref(filters);
    g_object_unref(dialog);
}

static void on_submit_order(GtkButton *button, gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    const gchar *name = gtk_editable_get_text(
        GTK_EDITABLE(workspace->order_name_entry));
    double quantity = gtk_spin_button_get_value(
        GTK_SPIN_BUTTON(workspace->order_qty_spin));
    int priority = gtk_spin_button_get_value_as_int(
        GTK_SPIN_BUTTON(workspace->priority_spin));
    int order_id = -1;
    WsStatus status;

    (void)button;
    if (workspace->warehouse == NULL || name[0] == '\0') {
        set_status(workspace, "Select a warehouse and enter an item name.",
                   TRUE);
        return;
    }
    if (quantity <= 0.0) {
        gtk_widget_add_css_class(workspace->order_qty_spin,
                                 "ws-input-invalid");
        gtk_widget_set_visible(workspace->order_qty_error, TRUE);
        set_status(workspace, "Quantity must be greater than zero.", TRUE);
        return;
    }
    status = waresync_submit_order(workspace->warehouse, name, quantity,
                                   priority, &order_id);
    if (status == WS_OK) {
        gchar *message = g_strdup_printf("Order #%d submitted.", order_id);
        set_status(workspace, message, FALSE);
        g_free(message);
    } else {
        set_status(workspace, waresync_status_to_str(status), TRUE);
    }
}

static void on_order_name_changed(GtkEditable *editable, gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    gboolean has_name = gtk_editable_get_text(editable)[0] != '\0';

    gtk_widget_set_sensitive(workspace->submit_order_button, has_name);
    gtk_widget_set_tooltip_text(
        workspace->submit_order_button,
        has_name ? "Submit this order."
                 : "Enter an item name to enable order submission.");
    gtk_widget_set_cursor_from_name(
        workspace->submit_order_button, has_name ? NULL : "not-allowed");
}

static void on_order_quantity_changed(GtkSpinButton *spin,
                                      gpointer user_data)
{
    WsWorkspace *workspace = user_data;
    gboolean invalid = gtk_spin_button_get_value(spin) <= 0.0;

    if (invalid) {
        gtk_widget_add_css_class(GTK_WIDGET(spin), "ws-input-invalid");
    } else {
        gtk_widget_remove_css_class(GTK_WIDGET(spin), "ws-input-invalid");
    }
    gtk_widget_set_visible(workspace->order_qty_error, invalid);
}

static void submit_order_group(WsWorkspace *workspace, gboolean use_ipc)
{
    const gchar *name = gtk_editable_get_text(
        GTK_EDITABLE(workspace->order_name_entry));
    int count = gtk_spin_button_get_value_as_int(
        GTK_SPIN_BUTTON(workspace->batch_count_spin));
    double quantity = gtk_spin_button_get_value(
        GTK_SPIN_BUTTON(workspace->order_qty_spin));
    int priority = gtk_spin_button_get_value_as_int(
        GTK_SPIN_BUTTON(workspace->priority_spin));
    WsBatchOrderSpec *specs;
    WsStatus status;
    int i;

    if (workspace->warehouse == NULL || name[0] == '\0') {
        set_status(workspace, "Select a warehouse and enter an item name.",
                   TRUE);
        return;
    }
    if (quantity <= 0.0) {
        gtk_widget_add_css_class(workspace->order_qty_spin,
                                 "ws-input-invalid");
        gtk_widget_set_visible(workspace->order_qty_error, TRUE);
        set_status(workspace, "Quantity must be greater than zero.", TRUE);
        return;
    }

    specs = g_new0(WsBatchOrderSpec, (gsize)count);
    for (i = 0; i < count; ++i) {
        g_strlcpy(specs[i].item_name, name, sizeof(specs[i].item_name));
        specs[i].quantity_kg = quantity;
        specs[i].priority = priority;
        specs[i].delay_ms = 0;
    }
    status = use_ipc
        ? waresync_run_ipc_order_generator(workspace->warehouse, specs, count)
        : waresync_submit_batch_orders(workspace->warehouse, specs, count);
    g_free(specs);

    if (status == WS_OK) {
        set_status(workspace,
                   use_ipc ? "IPC order generation completed."
                           : "Batch orders submitted.",
                   FALSE);
    } else {
        set_status(workspace, waresync_status_to_str(status), TRUE);
    }
}

static void on_batch_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    submit_order_group(user_data, FALSE);
}

static gboolean run_ipc_generator(gpointer user_data)
{
    WsWorkspace *workspace = user_data;

    workspace->ipc_timeout = 0;
    submit_order_group(workspace, TRUE);
    gtk_spinner_stop(GTK_SPINNER(workspace->ipc_spinner));
    gtk_widget_set_visible(workspace->ipc_spinner, FALSE);
    gtk_label_set_text(GTK_LABEL(workspace->ipc_label), "Generate via IPC");
    gtk_widget_set_sensitive(workspace->ipc_button, TRUE);
    return G_SOURCE_REMOVE;
}

static void on_ipc_clicked(GtkButton *button, gpointer user_data)
{
    WsWorkspace *workspace = user_data;

    (void)button;
    if (workspace->ipc_timeout != 0) {
        return;
    }
    gtk_widget_set_sensitive(workspace->ipc_button, FALSE);
    gtk_widget_set_visible(workspace->ipc_spinner, TRUE);
    gtk_spinner_start(GTK_SPINNER(workspace->ipc_spinner));
    gtk_label_set_text(GTK_LABEL(workspace->ipc_label), "Generating...");
    workspace->ipc_timeout = g_timeout_add(60, run_ipc_generator, workspace);
}

static GtkWidget *status_label(WsWorkspace *workspace, WsPageId page)
{
    GtkWidget *label = make_label("", "ws-status");

    workspace->status[page] = label;
    return label;
}

static GtkWidget *make_stat_tile(const gchar *caption, GtkWidget **value_out)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *caption_label = make_label(caption, "ws-stat-caption");
    GtkWidget *value = make_label("—", "ws-stat-value");

    gtk_widget_add_css_class(box, "ws-stat-tile");
    gtk_box_append(GTK_BOX(box), caption_label);
    gtk_box_append(GTK_BOX(box), value);
    *value_out = value;
    return box;
}

static GtkWidget *make_order_table_header(void)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *id = make_label("ORDER", "ws-table-heading");
    GtkWidget *item = make_label("ITEM", "ws-table-heading");
    GtkWidget *quantity = gtk_label_new("QUANTITY");
    GtkWidget *priority = gtk_label_new("PRIO");
    GtkWidget *state = gtk_label_new("STATUS");

    gtk_widget_set_size_request(id, 58, -1);
    gtk_widget_set_size_request(quantity, 82, -1);
    gtk_widget_set_size_request(priority, 40, -1);
    gtk_widget_set_size_request(state, 142, -1);
    gtk_widget_set_hexpand(item, TRUE);
    gtk_label_set_xalign(GTK_LABEL(quantity), 1.0);
    gtk_label_set_xalign(GTK_LABEL(priority), 0.5);
    gtk_label_set_xalign(GTK_LABEL(state), 0.0);
    gtk_widget_add_css_class(quantity, "ws-table-heading");
    gtk_widget_add_css_class(priority, "ws-table-heading");
    gtk_widget_add_css_class(state, "ws-table-heading");
    gtk_box_append(GTK_BOX(row), id);
    gtk_box_append(GTK_BOX(row), item);
    gtk_box_append(GTK_BOX(row), quantity);
    gtk_box_append(GTK_BOX(row), priority);
    gtk_box_append(GTK_BOX(row), state);
    gtk_widget_add_css_class(row, "ws-order-table-header");
    return row;
}

static GtkWidget *make_recent_order_table_header(void)
{
    static const gchar *headings[] = {
        "ID", "ITEM", "QTY", "PRIO", "ALGORITHM (LIVE CONFIG)", "STATUS",
        "TIME"
    };
    static const gint widths[] = { 48, -1, 70, 40, 160, 94, 68 };
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    guint i;

    for (i = 0; i < G_N_ELEMENTS(headings); ++i) {
        GtkWidget *heading = make_label(headings[i], "ws-table-heading");

        if (widths[i] > 0) {
            gtk_widget_set_size_request(heading, widths[i], -1);
        } else {
            gtk_widget_set_hexpand(heading, TRUE);
        }
        if (i == 4) {
            gtk_widget_set_tooltip_text(
                heading,
                "Live configuration: current configured algorithm, not "
                "historical per-order data.");
        }
        gtk_box_append(GTK_BOX(row), heading);
    }
    gtk_widget_add_css_class(row, "ws-order-table-header");
    return row;
}

static GtkWidget *create_order_filter_row(WsWorkspace *workspace)
{
    static const gchar *labels[WS_ORDER_FILTER_COUNT] = {
        "All", "Pending", "Active", "Completed", "Failed"
    };
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *group = NULL;
    int i;

    gtk_widget_add_css_class(row, "ws-filter-row");
    for (i = 0; i < WS_ORDER_FILTER_COUNT; ++i) {
        GtkWidget *button = gtk_toggle_button_new_with_label(labels[i]);

        if (group != NULL) {
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(button),
                                        GTK_TOGGLE_BUTTON(group));
        } else {
            group = button;
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), TRUE);
        }
        gtk_widget_add_css_class(button, "ws-filter-pill");
        g_object_set_data(G_OBJECT(button), "ws-order-filter",
                          GINT_TO_POINTER(i));
        g_signal_connect(button, "toggled",
                         G_CALLBACK(on_order_filter_toggled), workspace);
        workspace->filter_buttons[i] = button;
        gtk_box_append(GTK_BOX(row), button);
    }
    return row;
}

static GtkWidget *create_overview(WsWorkspace *workspace)
{
    GtkWidget *page_content;
    GtkWidget *root = make_page(WS_PAGE_OVERVIEW, &page_content);
    GtkWidget *stats = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *robot_card_body;
    GtkWidget *robot_card;
    GtkWidget *scroll;
    GtkWidget *robot_floor;

    workspace->warehouse_name = make_label("No warehouse selected",
                                           "ws-overview-warehouse");
    gtk_box_append(GTK_BOX(page_content), workspace->warehouse_name);
    gtk_box_append(GTK_BOX(page_content), stats);
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("ROBOT FLEET", &workspace->robot_count));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("PENDING ORDERS", &workspace->pending_count));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("COMPLETED", &workspace->orders_completed));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("FAILED", &workspace->orders_failed));

    robot_card = make_card("Live robot floor", &robot_card_body);
    robot_floor = gtk_drawing_area_new();
    workspace->floor_view = robot_floor;
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(robot_floor), 240);
    gtk_widget_set_hexpand(robot_floor, TRUE);
    gtk_widget_add_css_class(robot_floor, "ws-floor-view");
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(robot_floor), draw_floor,
                                   workspace, NULL);
    gtk_box_append(GTK_BOX(robot_card_body), robot_floor);
    scroll = make_scroll_list(&workspace->robot_rows);
    gtk_widget_set_size_request(scroll, -1, 120);
    gtk_box_append(GTK_BOX(robot_card_body), scroll);
    gtk_box_append(GTK_BOX(page_content), robot_card);
    gtk_widget_set_vexpand(robot_card, TRUE);
    gtk_box_append(GTK_BOX(page_content), status_label(workspace,
                                                       WS_PAGE_OVERVIEW));
    return root;
}

static GtkWidget *create_inventory(WsWorkspace *workspace)
{
    GtkWidget *page_content;
    GtkWidget *root = make_page(WS_PAGE_INVENTORY, &page_content);
    GtkWidget *form_body;
    GtkWidget *form_card = make_card("Inventory controls", &form_body);
    GtkWidget *form = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *list_body;
    GtkWidget *list_card = make_card("Current stock (kg)", &list_body);
    GtkWidget *scroll;

    workspace->inventory_name_entry = make_entry("Item name");
    workspace->inventory_qty_spin = make_quantity_spin();
    gtk_box_append(GTK_BOX(form), workspace->inventory_name_entry);
    gtk_box_append(GTK_BOX(form), workspace->inventory_qty_spin);
    gtk_box_append(GTK_BOX(form), inventory_button(workspace, "Add", "add"));
    gtk_box_append(GTK_BOX(form), inventory_button(workspace, "Update", "update"));
    gtk_box_append(GTK_BOX(form), inventory_button(workspace, "Remove", "remove"));
    gtk_box_append(GTK_BOX(form_body), form);
    gtk_box_append(GTK_BOX(form_body), gtk_button_new_with_label("Save .txt"));
    g_signal_connect(gtk_widget_get_last_child(form_body), "clicked",
                     G_CALLBACK(on_save_clicked), workspace);
    gtk_box_append(GTK_BOX(page_content), form_card);

    scroll = make_scroll_list(&workspace->inventory_rows);
    gtk_box_append(GTK_BOX(list_body), scroll);
    gtk_box_append(GTK_BOX(page_content), list_card);
    gtk_widget_set_vexpand(list_card, TRUE);
    gtk_box_append(GTK_BOX(page_content), status_label(workspace,
                                                       WS_PAGE_INVENTORY));
    return root;
}

static GtkWidget *create_orders(WsWorkspace *workspace)
{
    GtkWidget *page_content;
    GtkWidget *root = make_page(WS_PAGE_ORDERS, &page_content);
    GtkWidget *page_title = gtk_widget_get_first_child(root);
    GtkWidget *page_subtitle = gtk_widget_get_next_sibling(page_title);
    GtkWidget *order_body;
    GtkWidget *order_card = make_card("New order", &order_body);
    GtkWidget *order_form = gtk_grid_new();
    GtkWidget *item_field;
    GtkWidget *quantity_field = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *priority_field;
    GtkWidget *quantity_label = make_label("Quantity", "ws-order-field-label");
    GtkWidget *batch_body;
    GtkWidget *batch_card = make_card("Batch & scheduling", &batch_body);
    GtkWidget *batch_form = gtk_grid_new();
    GtkWidget *batch_field;
    GtkWidget *algorithm_field;
    GtkWidget *global_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    GtkWidget *global_hint = make_label(
        "Apply the selected algorithm to every robot.", "ws-order-field-hint");
    GtkWidget *batch_actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *batch_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *submit_batch;
    GtkWidget *ipc_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *ipc_label = gtk_label_new("Generate via IPC");
    GtkWidget *orders_body;
    GtkWidget *orders = make_card("Recent orders", &orders_body);
    GtkWidget *orders_history = gtk_overlay_new();
    GtkWidget *orders_empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll;
    GtkWidget *empty_icon = ws_icon_new("package-open", FALSE, 44);
    GtkWidget *empty_title = make_label("No orders yet", "ws-empty-title");
    GtkWidget *empty_hint = make_label(
        "Submit an order or generate a batch to populate this table.",
        "ws-empty-desc");
    static const gchar *algorithms[] = {
        "FCFS", "SJF", "Priority", "Round Robin", NULL
    };

    gtk_box_set_spacing(GTK_BOX(page_content), 16);
    gtk_widget_add_css_class(page_title, "ws-orders-page-title");
    gtk_widget_add_css_class(page_subtitle, "ws-orders-page-subtitle");
    gtk_widget_add_css_class(order_card, "ws-orders-card-frame");
    gtk_widget_add_css_class(batch_card, "ws-orders-card-frame");
    gtk_widget_add_css_class(orders, "ws-orders-card-frame");

    workspace->order_name_entry = make_entry("e.g. Pallet jack");
    workspace->order_qty_spin = make_quantity_spin();
    gtk_spin_button_set_range(GTK_SPIN_BUTTON(workspace->order_qty_spin),
                              0.0, 1000000.0);
    workspace->priority_spin = gtk_spin_button_new_with_range(1, 10, 1);
    gtk_widget_set_size_request(workspace->priority_spin, 100, -1);
    workspace->batch_count_spin = gtk_spin_button_new_with_range(1, 30, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(workspace->batch_count_spin), 5);
    gtk_widget_set_size_request(workspace->order_qty_spin, 120, -1);

    item_field = make_order_field("Item name", workspace->order_name_entry);
    gtk_box_append(GTK_BOX(quantity_field), quantity_label);
    gtk_box_append(GTK_BOX(quantity_field), workspace->order_qty_spin);
    workspace->order_qty_error = make_label(
        "Quantity must be greater than zero.", "ws-validation-error");
    gtk_widget_set_visible(workspace->order_qty_error, FALSE);
    gtk_box_append(GTK_BOX(quantity_field), workspace->order_qty_error);
    priority_field = make_order_field("Priority", workspace->priority_spin);
    gtk_grid_set_column_spacing(GTK_GRID(order_form), 12);
    gtk_grid_set_row_spacing(GTK_GRID(order_form), 8);
    gtk_widget_set_hexpand(item_field, TRUE);
    gtk_grid_attach(GTK_GRID(order_form), item_field, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(order_form), quantity_field, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(order_form), priority_field, 2, 0, 1, 1);
    workspace->submit_order_button = gtk_button_new_with_label("Submit order");
    gtk_widget_add_css_class(workspace->submit_order_button, "ws-button");
    gtk_widget_add_css_class(workspace->submit_order_button,
                             "ws-button-primary");
    gtk_widget_set_valign(workspace->submit_order_button, GTK_ALIGN_END);
    gtk_grid_attach(GTK_GRID(order_form), workspace->submit_order_button,
                    3, 0, 1, 1);
    gtk_box_append(GTK_BOX(order_body), order_form);

    batch_field = make_order_field("Batch size", workspace->batch_count_spin);
    workspace->algo_dropdown = gtk_drop_down_new_from_strings(algorithms);
    gtk_widget_set_size_request(workspace->algo_dropdown, 150, -1);
    algorithm_field = make_order_field("Algorithm", workspace->algo_dropdown);
    workspace->global_algo_check = gtk_check_button_new_with_label(
        "Use global scheduling override");
    gtk_box_append(GTK_BOX(global_box), workspace->global_algo_check);
    gtk_box_append(GTK_BOX(global_box), global_hint);
    gtk_grid_set_column_spacing(GTK_GRID(batch_form), 16);
    gtk_grid_set_row_spacing(GTK_GRID(batch_form), 10);
    gtk_grid_attach(GTK_GRID(batch_form), batch_field, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(batch_form), algorithm_field, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(batch_form), global_box, 2, 0, 1, 1);
    gtk_box_append(GTK_BOX(batch_body), batch_form);

    submit_batch = gtk_button_new_with_label("Submit batch");
    gtk_widget_add_css_class(submit_batch, "ws-button");
    gtk_widget_add_css_class(submit_batch, "ws-button-secondary");
    gtk_widget_set_hexpand(batch_spacer, TRUE);
    gtk_box_append(GTK_BOX(batch_actions), batch_spacer);
    gtk_box_append(GTK_BOX(batch_actions), submit_batch);

    workspace->ipc_spinner = gtk_spinner_new();
    gtk_widget_set_size_request(workspace->ipc_spinner, 16, 16);
    gtk_widget_set_visible(workspace->ipc_spinner, FALSE);
    workspace->ipc_label = ipc_label;
    gtk_box_append(GTK_BOX(ipc_content), workspace->ipc_spinner);
    gtk_box_append(GTK_BOX(ipc_content), ipc_label);
    workspace->ipc_button = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(workspace->ipc_button), ipc_content);
    gtk_widget_add_css_class(workspace->ipc_button, "ws-button");
    gtk_widget_add_css_class(workspace->ipc_button, "ws-button-secondary");
    gtk_box_append(GTK_BOX(batch_actions), workspace->ipc_button);
    gtk_box_append(GTK_BOX(batch_body), batch_actions);

    scroll = make_scroll_list(&workspace->order_rows);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(orders_history), scroll);
    gtk_widget_add_css_class(orders_empty, "ws-orders-empty");
    gtk_widget_add_css_class(empty_icon, "ws-empty-icon");
    gtk_widget_add_css_class(empty_hint, "ws-empty-desc");
    gtk_label_set_xalign(GTK_LABEL(empty_title), 0.5);
    gtk_label_set_xalign(GTK_LABEL(empty_hint), 0.5);
    gtk_label_set_wrap(GTK_LABEL(empty_hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(empty_hint), 58);
    gtk_box_append(GTK_BOX(orders_empty), empty_icon);
    gtk_box_append(GTK_BOX(orders_empty), empty_title);
    gtk_box_append(GTK_BOX(orders_empty), empty_hint);
    gtk_widget_set_halign(orders_empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(orders_empty, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(orders_history), orders_empty);
    gtk_widget_set_vexpand(orders_history, TRUE);
    gtk_widget_set_size_request(orders_history, -1, 210);
    gtk_box_append(GTK_BOX(orders_body), make_recent_order_table_header());
    gtk_box_append(GTK_BOX(orders_body), orders_history);

    g_signal_connect(workspace->algo_dropdown, "notify::selected",
                     G_CALLBACK(on_algorithm_changed), workspace);
    g_signal_connect(workspace->global_algo_check, "toggled",
                     G_CALLBACK(on_global_algo_toggled), workspace);
    g_signal_connect(workspace->order_name_entry, "changed",
                     G_CALLBACK(on_order_name_changed), workspace);
    g_signal_connect(workspace->order_name_entry, "activate",
                     G_CALLBACK(on_submit_order), workspace);
    g_signal_connect(workspace->order_qty_spin, "value-changed",
                     G_CALLBACK(on_order_quantity_changed), workspace);
    g_signal_connect(workspace->submit_order_button, "clicked",
                     G_CALLBACK(on_submit_order), workspace);
    g_signal_connect(submit_batch, "clicked",
                     G_CALLBACK(on_batch_clicked), workspace);
    g_signal_connect(workspace->ipc_button, "clicked",
                     G_CALLBACK(on_ipc_clicked), workspace);
    workspace->orders_empty = orders_empty;
    on_order_name_changed(GTK_EDITABLE(workspace->order_name_entry),
                          workspace);
    gtk_box_append(GTK_BOX(page_content), order_card);
    gtk_box_append(GTK_BOX(page_content), batch_card);
    gtk_box_append(GTK_BOX(page_content), orders);
    gtk_widget_set_vexpand(orders, TRUE);
    gtk_box_append(GTK_BOX(page_content), status_label(workspace,
                                                       WS_PAGE_ORDERS));
    return root;
}

static GtkWidget *create_metrics(WsWorkspace *workspace)
{
    GtkWidget *page_content;
    GtkWidget *root = make_page(WS_PAGE_METRICS, &page_content);
    GtkWidget *stats = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *deadlock_body;
    GtkWidget *deadlock_card = make_card("Deadlock controls", &deadlock_body);
    GtkWidget *deadlock_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *log_body;
    GtkWidget *log_card = make_card("Order history (max 256)", &log_body);
    GtkWidget *scroll;
    GtkWidget *history = gtk_overlay_new();
    GtkWidget *header = make_order_table_header();

    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("SUBMITTED",
                                  &workspace->orders_submitted));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("COMPLETED",
                                  &workspace->orders_completed));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("FAILED",
                                  &workspace->orders_failed));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("DEADLOCKS",
                                  &workspace->orders_deadlocked));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("CONTEXT SWITCHES",
                                  &workspace->context_switches));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("AVG WAITING",
                                  &workspace->avg_wait));
    gtk_box_append(GTK_BOX(stats),
                   make_stat_tile("AVG TURNAROUND",
                                  &workspace->avg_turnaround));
    gtk_box_append(GTK_BOX(page_content), stats);

    workspace->prevent_deadlock_switch = GTK_SWITCH(gtk_switch_new());
    gtk_switch_set_active(workspace->prevent_deadlock_switch, TRUE);
    workspace->deadlock_state = make_label("PREVENTION ON",
                                            "ws-deadlock-state");
    gtk_widget_add_css_class(workspace->deadlock_state, "ws-mode-badge");
    gtk_widget_add_css_class(workspace->deadlock_state, "ws-mode-safe");
    gtk_box_append(GTK_BOX(deadlock_row),
                   make_label("Prevent circular resource waits",
                              "ws-deadlock-description"));
    gtk_widget_set_hexpand(gtk_widget_get_last_child(deadlock_row), TRUE);
    gtk_box_append(GTK_BOX(deadlock_row),
                   GTK_WIDGET(workspace->prevent_deadlock_switch));
    gtk_box_append(GTK_BOX(deadlock_row), workspace->deadlock_state);
    gtk_box_append(GTK_BOX(deadlock_body), deadlock_row);
    g_signal_connect(workspace->prevent_deadlock_switch, "state-set",
                     G_CALLBACK(on_deadlock_state_set), workspace);
    gtk_box_append(GTK_BOX(page_content), deadlock_card);

    scroll = make_scroll_list(&workspace->metrics_order_rows);
    gtk_overlay_set_child(GTK_OVERLAY(history), scroll);
    workspace->order_empty = make_label(
        "No orders yet. Submit or generate an order to start the history.",
        "ws-empty-history");
    gtk_label_set_wrap(GTK_LABEL(workspace->order_empty), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(workspace->order_empty), 52);
    gtk_label_set_justify(GTK_LABEL(workspace->order_empty),
                          GTK_JUSTIFY_CENTER);
    gtk_widget_set_halign(workspace->order_empty, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(workspace->order_empty, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(history), workspace->order_empty);
    gtk_widget_set_visible(workspace->order_empty, TRUE);
    gtk_widget_set_vexpand(history, TRUE);
    gtk_box_append(GTK_BOX(log_body), create_order_filter_row(workspace));
    gtk_box_append(GTK_BOX(log_body), header);
    gtk_box_append(GTK_BOX(log_body), history);
    gtk_box_append(GTK_BOX(page_content), log_card);
    gtk_widget_set_vexpand(log_card, TRUE);
    gtk_box_append(GTK_BOX(page_content), status_label(workspace,
                                                       WS_PAGE_METRICS));
    return root;
}

WsWorkspace *ws_workspace_new(void)
{
    WsWorkspace *workspace = g_new0(WsWorkspace, 1);

    workspace->stack = ws_pages_create_stack(workspace);
    workspace->robot_views = g_array_new(FALSE, FALSE, sizeof(WsRobotViz));
    workspace->last_submitted_count = -1;
    gtk_stack_set_vhomogeneous(GTK_STACK(workspace->stack), FALSE);
    return workspace;
}

GtkWidget *ws_workspace_get_stack(WsWorkspace *workspace)
{
    return workspace->stack;
}

GtkWidget *ws_workspace_create_page(WsWorkspace *workspace, WsPageId page)
{
    switch (page) {
        case WS_PAGE_OVERVIEW:
            return create_overview(workspace);
        case WS_PAGE_INVENTORY:
            return create_inventory(workspace);
        case WS_PAGE_ORDERS:
            return create_orders(workspace);
        case WS_PAGE_METRICS:
            return create_metrics(workspace);
        case WS_PAGE_COUNT:
        default:
            return gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    }
}

WsStatus ws_workspace_set_warehouse(WsWorkspace *workspace,
                                    WsWarehouse *warehouse)
{
    WsStatus status;

    if (workspace == NULL || warehouse == NULL) {
        return WS_ERR_INVALID_ARG;
    }
    status = waresync_start(warehouse);
    if (status != WS_OK && status != WS_ERR_ALREADY_RUNNING) {
        return status;
    }

    if (workspace->warehouse != NULL) {
        if (workspace->warehouse->running) {
            waresync_stop(workspace->warehouse);
        }
        waresync_destroy(workspace->warehouse);
    }
    workspace->warehouse = warehouse;

    if (workspace->poll_source == 0) {
        workspace->poll_source = g_timeout_add(1000, refresh_snapshot,
                                               workspace);
    }
    workspace->last_submitted_count = -1;
    return WS_OK;
}

void ws_workspace_set_parent(WsWorkspace *workspace, GtkWindow *parent)
{
    workspace->parent = parent;
}

void ws_workspace_start_polling(WsWorkspace *workspace)
{
    if (workspace->poll_source == 0 && workspace->warehouse != NULL) {
        workspace->poll_source = g_timeout_add(1000, refresh_snapshot,
                                               workspace);
    }
}

static void release_warehouse(WsWorkspace *workspace, gboolean update_widgets)
{
    if (workspace->ipc_timeout != 0) {
        g_source_remove(workspace->ipc_timeout);
        workspace->ipc_timeout = 0;
        if (update_widgets && workspace->ipc_spinner != NULL) {
            gtk_spinner_stop(GTK_SPINNER(workspace->ipc_spinner));
            gtk_widget_set_visible(workspace->ipc_spinner, FALSE);
            gtk_label_set_text(GTK_LABEL(workspace->ipc_label),
                               "Generate via IPC");
            gtk_widget_set_sensitive(workspace->ipc_button, TRUE);
        }
    }
    if (workspace->poll_source != 0) {
        g_source_remove(workspace->poll_source);
        workspace->poll_source = 0;
    }
    if (workspace->warehouse != NULL) {
        if (workspace->warehouse->running) {
            waresync_stop(workspace->warehouse);
        }
        waresync_destroy(workspace->warehouse);
        workspace->warehouse = NULL;
    }
    workspace->last_submitted_count = -1;
    if (update_widgets) {
        set_status(workspace, "No warehouse selected.", FALSE);
    }
}

void ws_workspace_clear_warehouse(WsWorkspace *workspace)
{
    if (workspace != NULL) {
        release_warehouse(workspace, TRUE);
    }
}

void ws_workspace_free(WsWorkspace *workspace)
{
    if (workspace == NULL) {
        return;
    }
    if (workspace->toast_source != 0) {
        g_source_remove(workspace->toast_source);
    }
    release_warehouse(workspace, FALSE);
    g_array_unref(workspace->robot_views);
    g_free(workspace);
}
