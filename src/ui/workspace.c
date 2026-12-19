#include "ui/workspace.h"
#include "ui/header.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    WsWorkspace *ws;
    GtkWidget *row_box;
    GtkWidget *item_dropdown;
    GtkWidget *qty_spin;
    GtkWidget *action_btn; /* "+ Add" on row 0, "×" Remove on rows > 0 */
    gboolean is_first;
} WsIntakeRow;

typedef struct {
    double total;
    double reserved;
    double available;
    gboolean in_deadlock;
    gboolean low_stock;
} WsInvBarData;

typedef struct {
    WsWorkspace *ws;
    GtkWidget *dialog;
    GtkWidget *algo_dropdown;
    GtkWidget *quantum_spin;
    GtkWidget *robot_spin;
    GtkWidget *radio_on;
    GtkWidget *radio_off;
    GtkWidget *lock_note;
    GtkWidget *save_status;
    GtkWidget *apply_btn;
} WsConfigDialog;

typedef struct {
    WsWorkspace *ws;
    GtkWidget *dialog;
    GtkWidget *add_name;
    GtkWidget *add_unit;
    GtkWidget *add_qty;
    GtkWidget *add_thresh;
    GtkWidget *status_label;
    GtkWidget *items_box;
} WsSettingsDialog;

struct WsWorkspace {
    WsWarehouse *warehouse;
    GtkWindow *parent;
    guint poll_id;

    WsWorkspaceActionCb on_switch_workspace;
    WsWorkspaceActionCb on_quit;
    gpointer callback_user_data;

    GtkWidget *root;

    /* Slim top header */
    GtkWidget *wh_btn;
    GtkWidget *wh_label;
    GtkWidget *algo_badge;
    GtkWidget *deadlock_badge;
    GtkWidget *play_pause_btn;
    GtkWidget *reset_btn;
    GtkWidget *clock_label;
    GtkWidget *speed_scale;
    GtkWidget *speed_label;
    GtkWidget *config_btn;
    GtkWidget *settings_btn;
    gboolean updating_controls;

    /* High-contrast RED deadlock banner */
    GtkWidget *deadlock_banner;
    GtkWidget *deadlock_chain_label;
    GtkWidget *resolve_btn;

    /* Col 1: Order Intake & Generator */
    GtkWidget *intake_rows_box;
    GList *intake_rows; /* WsIntakeRow* */
    GtkWidget *intake_priority_spin;
    GtkWidget *intake_warning_label;
    GtkWidget *intake_submit_btn;
    GtkWidget *gen_count_dropdown;
    GtkWidget *gen_btn;
    GtkWidget *gen_status_label;

    /* Cached inventory names/units/avail for intake dropdowns */
    char inv_names[WS_MAX_ITEMS][WS_MAX_NAME_LEN];
    char inv_units[WS_MAX_ITEMS][WS_MAX_UNIT_LEN];
    double inv_avail[WS_MAX_ITEMS];
    int inv_count;
    char inv_sig[1024];

    /* Col 2: Ready Queue & Scheduled Arrivals */
    GtkWidget *ready_count_label;
    GtkWidget *ready_list_box;
    GtkWidget *scheduled_count_label;
    GtkWidget *scheduled_list_box;

    /* Col 3: Robot Fulfillment Bay */
    GtkWidget *robot_count_label;
    GtkWidget *robot_bay_box;

    /* Col 4: Read-only Live Inventory Dock */
    GtkWidget *inv_dock_box;

    /* Collapsible Bottom Drawer (collapsed by default) */
    gboolean drawer_expanded;
    GtkWidget *drawer_toggle_btn;
    GtkWidget *drawer_toggle_label;
    GtkWidget *drawer_body;
    GtkWidget *drawer_notebook;
    GtkWidget *pcb_list_box;
    GtkWidget *completed_list_box;
    GtkWidget *failed_list_box;
    GtkWidget *trace_list_box;

    /* Active dialogs (kept updated gently if open) */
    WsConfigDialog *config_dlg;
    WsSettingsDialog *settings_dlg;

    /* Last rendered signatures to avoid excessive widget churn */
    uint64_t last_trace_seq;
    gboolean trace_dirty;
};

static const gchar *const GEN_COUNTS[] = {
    "10", "15", "20", "25", "30", "35", "40", "45", "50", NULL
};

static const gchar *const ALGO_NAMES[] = {
    "FCFS", "SJF", "PRIORITY", "RR", NULL
};

static void clear_container(GtkWidget *box)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box)) != NULL) {
        gtk_box_remove(GTK_BOX(box), child);
    }
}

static GtkWidget *make_label(const gchar *text, const gchar *css_class)
{
    GtkWidget *label = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    if (css_class != NULL) {
        gtk_widget_add_css_class(label, css_class);
    }
    return label;
}

static GtkWidget *make_vscroll(GtkWidget *child)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child);
    gtk_widget_set_vexpand(scroll, TRUE);
    return scroll;
}

static const gchar *robot_state_css_class(WsRobotState state)
{
    switch (state) {
        case WS_ROBOT_IDLE:             return "ws-rstate-idle";
        case WS_ROBOT_MOVING_TO_SHELF:  return "ws-rstate-lock";
        case WS_ROBOT_PICKING:          return "ws-rstate-picking";
        case WS_ROBOT_PACKING:
        case WS_ROBOT_DELIVERING:       return "ws-rstate-packing";
        case WS_ROBOT_WAITING_RESOURCE: return "ws-rstate-blocked";
        case WS_ROBOT_DEADLOCKED:       return "ws-rstate-deadlock";
        case WS_ROBOT_FAILED:           return "ws-rstate-failed";
        default:                        return "ws-rstate-idle";
    }
}

static void format_qty_clean(char *buf, size_t sz, double val)
{
    if (!buf || sz == 0) return;
    if (!isfinite(val)) {
        snprintf(buf, sz, "0");
        return;
    }
    double r = round(val);
    if (fabs(val - r) < 1e-4) {
        if (fabs(r) < 1e-9) r = 0.0;
        snprintf(buf, sz, "%.0f", r);
    } else {
        snprintf(buf, sz, "%.2f", val);
    }
}

static void format_order_items_short(const WsOrder *order, char *buf, size_t sz)
{
    buf[0] = '\0';
    size_t off = 0;
    for (int i = 0; i < order->line_count; i++) {
        char qbuf[24];
        format_qty_clean(qbuf, sizeof(qbuf), order->lines[i].qty);
        int w = snprintf(buf + off, sz - off, "%s%s %s %s",
                         (i > 0) ? " \xC2\xB7 " : "",
                         order->lines[i].item_name,
                         qbuf,
                         order->lines[i].unit);
        if (w <= 0 || (size_t)w >= sz - off) break;
        off += (size_t)w;
    }
}

/* Segmented Fill Bar for Inventory Dock (Available=MongoDB Leaf Green, Reserved=Amber) */
static void draw_inventory_bar(GtkDrawingArea *area, cairo_t *cr,
                               int width, int height, gpointer user_data)
{
    WsInvBarData *d = (WsInvBarData *)user_data;
    (void)area;

    cairo_set_source_rgb(cr, 0.0, 0.08, 0.12); /* #00151F */
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    double total = (d && d->total > 1e-9) ? d->total : 0.0;
    if (total > 0.0) {
        double avail_frac = d->available / total;
        double res_frac = d->reserved / total;
        if (avail_frac < 0.0) avail_frac = 0.0;
        if (avail_frac > 1.0) avail_frac = 1.0;
        if (res_frac < 0.0) res_frac = 0.0;
        if (avail_frac + res_frac > 1.0) res_frac = 1.0 - avail_frac;

        double aw = avail_frac * (double)width;
        double rw = res_frac * (double)width;

        if (aw > 0.5) {
            if (d->low_stock) {
                cairo_set_source_rgb(cr, 1.0, 0.75, 0.06); /* #FFC010 amber */
            } else {
                cairo_set_source_rgb(cr, 0.0, 0.93, 0.39); /* #00ED64 Atlas green */
            }
            cairo_rectangle(cr, 0, 0, aw, height);
            cairo_fill(cr);
        }
        if (rw > 0.5) {
            cairo_set_source_rgb(cr, 0.98, 0.57, 0.24); /* orange for locked */
            cairo_rectangle(cr, aw, 0, rw, height);
            cairo_fill(cr);
        }
    }

    if (d && d->in_deadlock) {
        cairo_set_source_rgb(cr, 1.0, 0.30, 0.30);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, 0.5, 0.5, width - 1.0, height - 1.0);
        cairo_stroke(cr);
    }
}

/* ============================================================================
 * Intake Form Helpers (Col 1)
 * ============================================================================ */

static void set_intake_warning(WsWorkspace *ws, const gchar *msg, gboolean is_error)
{
    if (!ws->intake_warning_label) return;
    gtk_label_set_text(GTK_LABEL(ws->intake_warning_label), msg ? msg : "");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-amber");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-error");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-ok");
    if (msg && msg[0] != '\0') {
        gtk_widget_add_css_class(ws->intake_warning_label,
                                 is_error ? "ws-warn-error" : "ws-warn-amber");
        gtk_widget_set_visible(ws->intake_warning_label, TRUE);
    } else {
        gtk_widget_set_visible(ws->intake_warning_label, FALSE);
    }
}

static GtkStringList *build_item_string_list(WsWorkspace *ws)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    if (ws->inv_count == 0) {
        gtk_string_list_append(list, "(No inventory items)");
        return list;
    }
    for (int i = 0; i < ws->inv_count; i++) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s (%s, %.1f avail)",
                 ws->inv_names[i], ws->inv_units[i], ws->inv_avail[i]);
        gtk_string_list_append(list, buf);
    }
    return list;
}

static void validate_intake_live(WsWorkspace *ws)
{
    if (!ws || ws->inv_count == 0) {
        set_intake_warning(ws, "Add inventory items in Settings first.", TRUE);
        return;
    }

    gboolean has_dup = FALSE;
    gboolean has_bad_qty = FALSE;
    gboolean has_shortage = FALSE;
    char shortage_msg[192] = "";

    int seen[WS_MAX_ITEMS];
    int seen_count = 0;

    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(row->qty_spin));
        if (qty <= 0.0) {
            has_bad_qty = TRUE;
        }
        if (sel < (guint)ws->inv_count) {
            for (int k = 0; k < seen_count; k++) {
                if (seen[k] == (int)sel) {
                    has_dup = TRUE;
                    break;
                }
            }
            if (seen_count < WS_MAX_ITEMS) seen[seen_count++] = (int)sel;

            if (qty > ws->inv_avail[sel] + 1e-9 && !has_shortage) {
                has_shortage = TRUE;
                snprintf(shortage_msg, sizeof(shortage_msg),
                         "Exceeds current stock (%.1f %s avail); will contend/fail at fulfillment.",
                         ws->inv_avail[sel], ws->inv_units[sel]);
            }
        }
    }

    if (has_dup) {
        set_intake_warning(ws, "Duplicate item selected in order. Remove or pick a different item.", TRUE);
    } else if (has_bad_qty) {
        set_intake_warning(ws, "Quantity must be greater than 0.", TRUE);
    } else if (has_shortage) {
        set_intake_warning(ws, shortage_msg, FALSE);
    } else {
        set_intake_warning(ws, "", FALSE);
    }
}

static void on_intake_field_changed(GObject *obj, GParamSpec *pspec, gpointer user_data)
{
    (void)obj;
    (void)pspec;
    validate_intake_live((WsWorkspace *)user_data);
}

static void on_intake_qty_changed(GtkSpinButton *spin, gpointer user_data)
{
    (void)spin;
    validate_intake_live((WsWorkspace *)user_data);
}

static void add_intake_row(WsWorkspace *ws, gboolean is_first);

static void on_intake_remove_clicked(GtkButton *btn, gpointer user_data)
{
    WsIntakeRow *row = (WsIntakeRow *)user_data;
    WsWorkspace *ws = row->ws;
    (void)btn;

    gtk_box_remove(GTK_BOX(ws->intake_rows_box), row->row_box);
    ws->intake_rows = g_list_remove(ws->intake_rows, row);
    g_free(row);
    validate_intake_live(ws);
}

static void on_intake_add_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if ((int)g_list_length(ws->intake_rows) >= WS_MAX_ORDER_LINES) {
        set_intake_warning(ws, "Max 16 line items per order.", TRUE);
        return;
    }
    add_intake_row(ws, FALSE);
    validate_intake_live(ws);
}

static void add_intake_row(WsWorkspace *ws, gboolean is_first)
{
    WsIntakeRow *row = g_new0(WsIntakeRow, 1);
    row->ws = ws;
    row->is_first = is_first;

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(box, "ws-intake-row");

    GtkStringList *model = build_item_string_list(ws);
    GtkWidget *dd = gtk_drop_down_new(G_LIST_MODEL(model), NULL);
    gtk_widget_set_hexpand(dd, TRUE);
    gtk_widget_set_size_request(dd, 120, -1);
    gtk_widget_add_css_class(dd, "ws-compact-dd");

    /* Default new row to the first unused item so duplicates are avoided out of the box */
    if (ws->inv_count > 0) {
        guint pick = 0;
        for (int candidate = 0; candidate < ws->inv_count; candidate++) {
            gboolean used = FALSE;
            for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
                WsIntakeRow *other = (WsIntakeRow *)l->data;
                if ((int)gtk_drop_down_get_selected(GTK_DROP_DOWN(other->item_dropdown)) == candidate) {
                    used = TRUE;
                    break;
                }
            }
            if (!used) {
                pick = (guint)candidate;
                break;
            }
        }
        gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), pick);
    }

    GtkWidget *qty = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(qty), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(qty), 2.0);
    gtk_widget_set_size_request(qty, 64, -1);
    gtk_widget_add_css_class(qty, "ws-compact-spin");

    GtkWidget *btn;
    if (is_first) {
        btn = gtk_button_new_with_label("+");
        gtk_widget_add_css_class(btn, "ws-btn-mini");
        gtk_widget_set_size_request(btn, 36, -1);
        gtk_widget_set_tooltip_text(btn, "Add another item to this order");
        g_signal_connect(btn, "clicked", G_CALLBACK(on_intake_add_clicked), ws);
    } else {
        btn = gtk_button_new_with_label("\xC3\x97");
        gtk_widget_add_css_class(btn, "ws-btn-mini-danger");
        gtk_widget_set_size_request(btn, 36, -1);
        gtk_widget_set_tooltip_text(btn, "Remove item");
        g_signal_connect(btn, "clicked", G_CALLBACK(on_intake_remove_clicked), row);
    }

    gtk_box_append(GTK_BOX(box), dd);
    gtk_box_append(GTK_BOX(box), qty);
    gtk_box_append(GTK_BOX(box), btn);

    row->row_box = box;
    row->item_dropdown = dd;
    row->qty_spin = qty;
    row->action_btn = btn;

    g_signal_connect(dd, "notify::selected", G_CALLBACK(on_intake_field_changed), ws);
    g_signal_connect(qty, "value-changed", G_CALLBACK(on_intake_qty_changed), ws);

    gtk_box_append(GTK_BOX(ws->intake_rows_box), box);
    ws->intake_rows = g_list_append(ws->intake_rows, row);
}

static void refresh_intake_dropdowns(WsWorkspace *ws, const WsSnapshot *snap)
{
    char new_sig[1024];
    new_sig[0] = '\0';
    size_t off = 0;

    int count = (snap->item_count <= WS_MAX_ITEMS) ? snap->item_count : WS_MAX_ITEMS;
    for (int i = 0; i < count; i++) {
        int w = snprintf(new_sig + off, sizeof(new_sig) - off, "%s:%.1f:%s|",
                         snap->items[i].name, snap->items[i].available_qty, snap->items[i].unit);
        if (w <= 0 || (size_t)w >= sizeof(new_sig) - off) break;
        off += (size_t)w;
    }

    if (strcmp(new_sig, ws->inv_sig) == 0) {
        return;
    }
    snprintf(ws->inv_sig, sizeof(ws->inv_sig), "%s", new_sig);
    ws->inv_count = count;
    for (int i = 0; i < count; i++) {
        snprintf(ws->inv_names[i], WS_MAX_NAME_LEN, "%s", snap->items[i].name);
        snprintf(ws->inv_units[i], WS_MAX_UNIT_LEN, "%s", snap->items[i].unit);
        ws->inv_avail[i] = snap->items[i].available_qty;
    }

    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint prev_sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        GtkStringList *list = build_item_string_list(ws);
        gtk_drop_down_set_model(GTK_DROP_DOWN(row->item_dropdown), G_LIST_MODEL(list));
        g_object_unref(list);
        if (count > 0) {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(row->item_dropdown),
                                       (prev_sel < (guint)count) ? prev_sel : 0);
        }
    }
    validate_intake_live(ws);
}

static void on_submit_manual_order(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse || ws->inv_count == 0) {
        set_intake_warning(ws, "No inventory items available.", TRUE);
        return;
    }

    WsOrderLineSpec lines[WS_MAX_ORDER_LINES];
    int line_count = 0;
    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(row->qty_spin));
        if (sel >= (guint)ws->inv_count || qty <= 0.0) {
            set_intake_warning(ws, "Each line needs a valid item and quantity > 0.", TRUE);
            return;
        }
        /* Duplicate check */
        for (int k = 0; k < line_count; k++) {
            if (g_ascii_strcasecmp(lines[k].item_name, ws->inv_names[sel]) == 0) {
                set_intake_warning(ws, "Duplicate item in order rejected. Select distinct items.", TRUE);
                return;
            }
        }
        if (qty > ws->inv_avail[sel] + 1e-9) {
            char shortage_msg[192];
            snprintf(shortage_msg, sizeof(shortage_msg),
                     "Exceeds current stock (%.1f %s avail); will contend/fail at fulfillment.",
                     ws->inv_avail[sel], ws->inv_units[sel]);
            set_intake_warning(ws, shortage_msg, FALSE);
            return;
        }
        snprintf(lines[line_count].item_name, WS_MAX_NAME_LEN, "%s", ws->inv_names[sel]);
        lines[line_count].qty = qty;
        line_count++;
    }

    int prio = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ws->intake_priority_spin));
    int oid = -1;
    WsStatus st = waresync_submit_multi_order(ws->warehouse, lines, line_count, prio, 0.0, &oid);
    if (st != WS_OK) {
        set_intake_warning(ws, waresync_status_to_str(st), TRUE);
        return;
    }

    char ok_msg[96];
    snprintf(ok_msg, sizeof(ok_msg), "Submitted O#%d (auto-stamped @ %.2fs)",
             oid, waresync_get_sim_time(ws->warehouse));
    gtk_label_set_text(GTK_LABEL(ws->gen_status_label), ok_msg);

    /* Reset back to a single clean row */
    GList *extra = ws->intake_rows ? ws->intake_rows->next : NULL;
    while (extra != NULL) {
        GList *next = extra->next;
        WsIntakeRow *r = (WsIntakeRow *)extra->data;
        gtk_box_remove(GTK_BOX(ws->intake_rows_box), r->row_box);
        ws->intake_rows = g_list_remove(ws->intake_rows, r);
        g_free(r);
        extra = next;
    }
    validate_intake_live(ws);
}

static void on_generate_random_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;

    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(ws->gen_count_dropdown));
    int count = 10 + (int)idx * 5;
    if (count < 10) count = 10;
    if (count > 50) count = 50;

    WsStatus st = waresync_generate_random_orders(ws->warehouse, count);
    if (st == WS_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Scheduled %d contention-aware orders (press Play to run).", count);
        gtk_label_set_text(GTK_LABEL(ws->gen_status_label), msg);
    } else {
        gtk_label_set_text(GTK_LABEL(ws->gen_status_label), waresync_status_to_str(st));
    }
}

/* ============================================================================
 * Header Controls & Deadlock Banner Handlers
 * ============================================================================ */

static void on_play_pause_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) return;
    if (snap.deadlock_halted) {
        waresync_free_snapshot(&snap);
        return;
    }
    if (snap.paused) {
        waresync_resume(ws->warehouse);
    } else {
        waresync_pause(ws->warehouse);
    }
    waresync_free_snapshot(&snap);
}

static void on_reset_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;
    waresync_reset(ws->warehouse);
    ws->last_trace_seq = 0;
}

static void on_speed_changed(GtkRange *range, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    if (!ws->warehouse || ws->updating_controls) return;
    double val = gtk_range_get_value(range);
    waresync_set_sim_speed(ws->warehouse, val);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2fx", val);
    gtk_label_set_text(GTK_LABEL(ws->speed_label), buf);
}

static void on_resolve_deadlock_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;
    waresync_resolve_deadlock(ws->warehouse);
}

static void on_drawer_toggle_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    ws->drawer_expanded = !ws->drawer_expanded;
    gtk_widget_set_visible(ws->drawer_body, ws->drawer_expanded);
}

static void on_switch_ws_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (ws->on_switch_workspace) {
        ws->on_switch_workspace(ws->callback_user_data);
    }
}

static void on_open_config_clicked(GtkButton *btn, gpointer user_data)
{
    (void)btn;
    ws_workspace_open_config_dialog((WsWorkspace *)user_data);
}

static void on_open_settings_clicked(GtkButton *btn, gpointer user_data)
{
    (void)btn;
    ws_workspace_open_settings_dialog((WsWorkspace *)user_data);
}

/* ============================================================================
 * Warehouse Config Modal (Deadlock Prevention ON/OFF Radio + Scheduling)
 * ============================================================================ */

static void on_config_save_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    GError *err = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &err);
    if (!file) {
        g_clear_error(&err);
        return;
    }
    char *path = g_file_get_path(file);
    if (path && dlg->ws->warehouse) {
        WsStatus st = waresync_save_file(dlg->ws->warehouse, path);
        gtk_label_set_text(GTK_LABEL(dlg->save_status),
                           st == WS_OK ? "Saved warehouse configuration." : waresync_status_to_str(st));
    }
    g_free(path);
    g_object_unref(file);
}

static void on_config_save_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)btn;
    GtkFileDialog *fd = gtk_file_dialog_new();
    gtk_file_dialog_set_title(fd, "Save Warehouse Configuration (.txt)");
    gtk_file_dialog_set_initial_name(fd, "warehouse.txt");
    gtk_file_dialog_save(fd, GTK_WINDOW(dlg->dialog), NULL, on_config_save_done, dlg);
    g_object_unref(fd);
}

static void on_config_apply_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    WsWorkspace *ws = dlg->ws;
    (void)btn;
    if (!ws->warehouse) return;

    WsSchedAlgo algo = (WsSchedAlgo)gtk_drop_down_get_selected(GTK_DROP_DOWN(dlg->algo_dropdown));
    waresync_set_global_algo(ws->warehouse, true, algo);
    int q = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->quantum_spin));
    waresync_set_rr_quantum(ws->warehouse, q);

    /* Apply robot count if stopped/paused with no held locks */
    if (!ws->warehouse->running) {
        int rc = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->robot_spin));
        waresync_set_robot_count(ws->warehouse, rc);
    }

    /* Deadlock Prevention radio group (strict guard: disabled when running with held locks) */
    gboolean want_on = gtk_check_button_get_active(GTK_CHECK_BUTTON(dlg->radio_on));
    WsStatus ds = waresync_set_deadlock_prevention_strict(ws->warehouse, want_on != FALSE);
    if (ds == WS_ERR_CONFIG_LOCKED) {
        gtk_label_set_text(GTK_LABEL(dlg->save_status),
                           "Algorithms updated. Pause/Reset simulation to toggle Deadlock Prevention.");
        return;
    }

    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_config_close_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)btn;
    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_config_destroy(GtkWidget *widget, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)widget;
    if (dlg->ws->config_dlg == dlg) {
        dlg->ws->config_dlg = NULL;
    }
    g_free(dlg);
}

void ws_workspace_open_config_dialog(WsWorkspace *ws)
{
    if (!ws || !ws->warehouse) return;
    if (ws->config_dlg) {
        gtk_window_present(GTK_WINDOW(ws->config_dlg->dialog));
        return;
    }

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) return;

    WsConfigDialog *dlg = g_new0(WsConfigDialog, 1);
    dlg->ws = ws;
    ws->config_dlg = dlg;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "Warehouse Configuration");
    gtk_window_set_transient_for(GTK_WINDOW(win), ws->parent);
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 480, 460);
    gtk_widget_add_css_class(win, "ws-window");
    dlg->dialog = win;

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(content, "ws-modal-body");

    gtk_box_append(GTK_BOX(content), make_label(snap.warehouse_name, "ws-modal-title"));

    if (snap.filepath[0] != '\0') {
        char ftxt[WS_MAX_PATH_LEN + 64];
        snprintf(ftxt, sizeof(ftxt), "Synced file: %s  (auto-saves: %llu)",
                 snap.filepath, (unsigned long long)snap.save_count);
        gtk_box_append(GTK_BOX(content), make_label(ftxt, "ws-helper-muted"));
    } else {
        gtk_box_append(GTK_BOX(content),
                       make_label("No .txt file linked yet — click Save .txt below.", "ws-helper-muted"));
    }

    /* Scheduling Algorithm */
    gtk_box_append(GTK_BOX(content), make_label("ACTIVE SCHEDULING ALGORITHM", "ws-section-kicker"));
    GtkStringList *algos = gtk_string_list_new(ALGO_NAMES);
    dlg->algo_dropdown = gtk_drop_down_new(G_LIST_MODEL(algos), NULL);
    g_object_unref(algos);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dlg->algo_dropdown), (guint)snap.active_algo);
    gtk_box_append(GTK_BOX(content), dlg->algo_dropdown);

    GtkWidget *row_qr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *qbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(qbox, TRUE);
    gtk_box_append(GTK_BOX(qbox), make_label("RR Quantum (ms)", "ws-field-label"));
    dlg->quantum_spin = gtk_spin_button_new_with_range(50, 2000, 50);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->quantum_spin), snap.rr_quantum_ms);
    gtk_widget_set_tooltip_text(dlg->quantum_spin,
                                "Default 500 ms lets every robot (min 2.0/s) pick at least 1 full unit per slice.");
    gtk_box_append(GTK_BOX(qbox), dlg->quantum_spin);

    GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(rbox, TRUE);
    gtk_box_append(GTK_BOX(rbox), make_label("Robot Fleet Count", "ws-field-label"));
    dlg->robot_spin = gtk_spin_button_new_with_range(1, WS_MAX_ROBOTS_TRACKED, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->robot_spin), snap.robot_count);
    gtk_widget_set_sensitive(dlg->robot_spin, !snap.running);
    gtk_box_append(GTK_BOX(rbox), dlg->robot_spin);
    gtk_box_append(GTK_BOX(row_qr), qbox);
    gtk_box_append(GTK_BOX(row_qr), rbox);
    gtk_box_append(GTK_BOX(content), row_qr);

    /* Deadlock Prevention Radio Group (ON / OFF) */
    gtk_box_append(GTK_BOX(content), make_label("DEADLOCK PREVENTION MODE", "ws-section-kicker"));
    GtkWidget *radio_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(radio_card, "ws-modal-card");

    dlg->radio_on = gtk_check_button_new_with_label(
        "ON  — Strict Canonical Lock Ordering (breaks Circular Wait)");
    dlg->radio_off = gtk_check_button_new_with_label(
        "OFF — Unprotected raw order sequence (enables WFG deadlock demo)");
    gtk_check_button_set_group(GTK_CHECK_BUTTON(dlg->radio_off),
                               GTK_CHECK_BUTTON(dlg->radio_on));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(
        snap.prevent_deadlock ? dlg->radio_on : dlg->radio_off), TRUE);

    gboolean can_edit = snap.can_edit_deadlock_mode;
    gtk_widget_set_sensitive(dlg->radio_on, can_edit);
    gtk_widget_set_sensitive(dlg->radio_off, can_edit);

    dlg->lock_note = make_label(
        can_edit
            ? "Note: Canonical lock ordering is Deadlock PREVENTION (distinct from Banker's Algorithm avoidance)."
            : "Locked while simulation is actively running with held locks. Pause or Reset first to change.",
        can_edit ? "ws-helper-muted" : "ws-warn-amber");

    gtk_box_append(GTK_BOX(radio_card), dlg->radio_on);
    gtk_box_append(GTK_BOX(radio_card), dlg->radio_off);
    gtk_box_append(GTK_BOX(radio_card), dlg->lock_note);
    gtk_box_append(GTK_BOX(content), radio_card);

    dlg->save_status = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(content), dlg->save_status);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(content), spacer);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *save_btn = gtk_button_new_with_label("Save .txt...");
    gtk_widget_add_css_class(save_btn, "ws-button");
    gtk_widget_add_css_class(save_btn, "ws-button-ghost");
    GtkWidget *act_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(act_spacer, TRUE);
    GtkWidget *cancel_btn = gtk_button_new_with_label("Close");
    gtk_widget_add_css_class(cancel_btn, "ws-button");
    gtk_widget_add_css_class(cancel_btn, "ws-button-ghost");
    dlg->apply_btn = gtk_button_new_with_label("Apply Config");
    gtk_widget_add_css_class(dlg->apply_btn, "ws-button");
    gtk_widget_add_css_class(dlg->apply_btn, "ws-button-primary");

    gtk_box_append(GTK_BOX(actions), save_btn);
    gtk_box_append(GTK_BOX(actions), act_spacer);
    gtk_box_append(GTK_BOX(actions), cancel_btn);
    gtk_box_append(GTK_BOX(actions), dlg->apply_btn);
    gtk_box_append(GTK_BOX(content), actions);

    gtk_window_set_child(GTK_WINDOW(win), content);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_config_save_clicked), dlg);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_config_close_clicked), dlg);
    g_signal_connect(dlg->apply_btn, "clicked", G_CALLBACK(on_config_apply_clicked), dlg);
    g_signal_connect(win, "destroy", G_CALLBACK(on_config_destroy), dlg);

    waresync_free_snapshot(&snap);
    gtk_window_present(GTK_WINDOW(win));
}

/* ============================================================================
 * Settings Modal -> Warehouse Inventory Management
 * ============================================================================ */

typedef struct {
    WsSettingsDialog *dlg;
    char item_name[WS_MAX_NAME_LEN];
    GtkWidget *abs_spin;
    GtkWidget *thresh_spin;
    double delta;
} WsAdminRowCtx;

static void rebuild_settings_items(WsSettingsDialog *dlg);

static void set_settings_status(WsSettingsDialog *dlg, const gchar *msg, gboolean is_error)
{
    gtk_label_set_text(GTK_LABEL(dlg->status_label), msg ? msg : "");
    gtk_widget_remove_css_class(dlg->status_label, "ws-warn-error");
    gtk_widget_remove_css_class(dlg->status_label, "ws-warn-ok");
    if (msg && msg[0] != '\0') {
        gtk_widget_add_css_class(dlg->status_label,
                                 is_error ? "ws-warn-error" : "ws-warn-ok");
    }
}

static void on_admin_add_item(GtkButton *btn, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)btn;
    if (!dlg->ws->warehouse) return;

    const gchar *name = gtk_editable_get_text(GTK_EDITABLE(dlg->add_name));
    const gchar *unit = gtk_editable_get_text(GTK_EDITABLE(dlg->add_unit));
    double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(dlg->add_qty));
    double thresh = gtk_spin_button_get_value(GTK_SPIN_BUTTON(dlg->add_thresh));

    WsStatus st = waresync_admin_add_item(dlg->ws->warehouse, name, unit, qty, thresh);
    if (st != WS_OK) {
        set_settings_status(dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(dlg->add_name), "");
    set_settings_status(dlg, "Item added to warehouse inventory.", FALSE);
    rebuild_settings_items(dlg);
}

static void on_admin_set_abs(GtkButton *btn, gpointer user_data)
{
    WsAdminRowCtx *ctx = (WsAdminRowCtx *)user_data;
    (void)btn;
    double val = gtk_spin_button_get_value(GTK_SPIN_BUTTON(ctx->abs_spin));
    double thr = gtk_spin_button_get_value(GTK_SPIN_BUTTON(ctx->thresh_spin));

    WsStatus st = waresync_admin_update_item(ctx->dlg->ws->warehouse,
                                             ctx->item_name, val, false, thr, true);
    if (st != WS_OK) {
        set_settings_status(ctx->dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    set_settings_status(ctx->dlg, "Updated item total & low-stock threshold.", FALSE);
    rebuild_settings_items(ctx->dlg);
}

static void on_admin_restock_delta(GtkButton *btn, gpointer user_data)
{
    WsAdminRowCtx *ctx = (WsAdminRowCtx *)user_data;
    (void)btn;
    WsStatus st = waresync_admin_update_item(ctx->dlg->ws->warehouse,
                                             ctx->item_name, ctx->delta, true, 0.0, false);
    if (st != WS_OK) {
        set_settings_status(ctx->dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "Restocked '%s' by +%.0f.", ctx->item_name, ctx->delta);
    set_settings_status(ctx->dlg, msg, FALSE);
    rebuild_settings_items(ctx->dlg);
}

static void rebuild_settings_items(WsSettingsDialog *dlg)
{
    clear_container(dlg->items_box);
    if (!dlg->ws->warehouse) return;

    WsSnapshot snap;
    if (waresync_get_snapshot(dlg->ws->warehouse, &snap) != WS_OK) return;

    if (snap.item_count == 0) {
        gtk_box_append(GTK_BOX(dlg->items_box),
                       make_label("No inventory items yet. Add one above.", "ws-helper-muted"));
    }

    for (int i = 0; i < snap.item_count; i++) {
        const WsItem *it = &snap.items[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(card, "ws-modal-card");

        char header_txt[160];
        snprintf(header_txt, sizeof(header_txt),
                 "%s (%s)  —  Total: %.1f  |  Locked: %.1f  |  Avail: %.1f",
                 it->name, it->unit, it->total_qty, it->reserved_qty, it->available_qty);
        gtk_box_append(GTK_BOX(card), make_label(header_txt, "ws-settings-item-title"));

        GtkWidget *ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(ctrl), make_label("Total:", "ws-helper-muted"));
        GtkWidget *abs_spin = gtk_spin_button_new_with_range(0.0, 99999.0, 1.0);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(abs_spin), 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(abs_spin), it->total_qty);
        gtk_widget_set_size_request(abs_spin, 86, -1);
        gtk_box_append(GTK_BOX(ctrl), abs_spin);

        gtk_box_append(GTK_BOX(ctrl), make_label("Low:", "ws-helper-muted"));
        GtkWidget *thr_spin = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(thr_spin), 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(thr_spin), it->low_stock_threshold);
        gtk_widget_set_size_request(thr_spin, 70, -1);
        gtk_box_append(GTK_BOX(ctrl), thr_spin);

        GtkWidget *set_btn = gtk_button_new_with_label("Update");
        gtk_widget_add_css_class(set_btn, "ws-btn-mini");
        WsAdminRowCtx *ctx_set = g_new0(WsAdminRowCtx, 1);
        ctx_set->dlg = dlg;
        snprintf(ctx_set->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_set->abs_spin = abs_spin;
        ctx_set->thresh_spin = thr_spin;
        g_object_set_data_full(G_OBJECT(set_btn), "ws-ctx", ctx_set, g_free);
        g_signal_connect(set_btn, "clicked", G_CALLBACK(on_admin_set_abs), ctx_set);
        gtk_box_append(GTK_BOX(ctrl), set_btn);

        GtkWidget *r10 = gtk_button_new_with_label("+10");
        gtk_widget_add_css_class(r10, "ws-btn-mini");
        WsAdminRowCtx *ctx_10 = g_new0(WsAdminRowCtx, 1);
        ctx_10->dlg = dlg;
        snprintf(ctx_10->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_10->delta = 10.0;
        g_object_set_data_full(G_OBJECT(r10), "ws-ctx", ctx_10, g_free);
        g_signal_connect(r10, "clicked", G_CALLBACK(on_admin_restock_delta), ctx_10);
        gtk_box_append(GTK_BOX(ctrl), r10);

        GtkWidget *r25 = gtk_button_new_with_label("+25");
        gtk_widget_add_css_class(r25, "ws-btn-mini");
        WsAdminRowCtx *ctx_25 = g_new0(WsAdminRowCtx, 1);
        ctx_25->dlg = dlg;
        snprintf(ctx_25->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_25->delta = 25.0;
        g_object_set_data_full(G_OBJECT(r25), "ws-ctx", ctx_25, g_free);
        g_signal_connect(r25, "clicked", G_CALLBACK(on_admin_restock_delta), ctx_25);
        gtk_box_append(GTK_BOX(ctrl), r25);

        gtk_box_append(GTK_BOX(card), ctrl);
        gtk_box_append(GTK_BOX(dlg->items_box), card);
    }

    waresync_free_snapshot(&snap);
}

static void on_settings_close(GtkButton *btn, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)btn;
    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_settings_destroy(GtkWidget *widget, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)widget;
    if (dlg->ws->settings_dlg == dlg) {
        dlg->ws->settings_dlg = NULL;
    }
    g_free(dlg);
}

void ws_workspace_open_settings_dialog(WsWorkspace *ws)
{
    if (!ws || !ws->warehouse) return;
    if (ws->settings_dlg) {
        gtk_window_present(GTK_WINDOW(ws->settings_dlg->dialog));
        return;
    }

    WsSettingsDialog *dlg = g_new0(WsSettingsDialog, 1);
    dlg->ws = ws;
    ws->settings_dlg = dlg;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "Settings — Warehouse Inventory Management");
    gtk_window_set_transient_for(GTK_WINDOW(win), ws->parent);
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 620, 560);
    gtk_widget_add_css_class(win, "ws-window");
    dlg->dialog = win;

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(content, "ws-modal-body");
    gtk_box_append(GTK_BOX(content), make_label("Warehouse Inventory Management", "ws-modal-title"));
    gtk_box_append(GTK_BOX(content),
                   make_label("All edits are guarded under mutex locks. Setting Total < Locked/Reserved is forbidden.",
                              "ws-helper-muted"));

    /* Add new item card */
    GtkWidget *add_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(add_card, "ws-modal-card");
    gtk_box_append(GTK_BOX(add_card), make_label("ADD NEW ITEM", "ws-section-kicker"));

    GtkWidget *add_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    dlg->add_name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(dlg->add_name), "Item name (unique)");
    gtk_widget_set_hexpand(dlg->add_name, TRUE);

    dlg->add_unit = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(dlg->add_unit), "kg");
    gtk_entry_set_placeholder_text(GTK_ENTRY(dlg->add_unit), "unit");
    gtk_widget_set_size_request(dlg->add_unit, 64, -1);

    dlg->add_qty = gtk_spin_button_new_with_range(0.0, 99999.0, 5.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(dlg->add_qty), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->add_qty), 20.0);
    gtk_widget_set_size_request(dlg->add_qty, 82, -1);

    dlg->add_thresh = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(dlg->add_thresh), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->add_thresh), 10.0);
    gtk_widget_set_size_request(dlg->add_thresh, 70, -1);
    gtk_widget_set_tooltip_text(dlg->add_thresh, "Low-stock threshold");

    GtkWidget *add_btn = gtk_button_new_with_label("Add Item");
    gtk_widget_add_css_class(add_btn, "ws-button");
    gtk_widget_add_css_class(add_btn, "ws-button-primary");

    gtk_box_append(GTK_BOX(add_row), dlg->add_name);
    gtk_box_append(GTK_BOX(add_row), dlg->add_unit);
    gtk_box_append(GTK_BOX(add_row), dlg->add_qty);
    gtk_box_append(GTK_BOX(add_row), dlg->add_thresh);
    gtk_box_append(GTK_BOX(add_row), add_btn);
    gtk_box_append(GTK_BOX(add_card), add_row);
    gtk_box_append(GTK_BOX(content), add_card);

    dlg->status_label = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(content), dlg->status_label);

    gtk_box_append(GTK_BOX(content), make_label("EXISTING INVENTORY", "ws-section-kicker"));
    dlg->items_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(content), make_vscroll(dlg->items_box));

    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    GtkWidget *close_btn = gtk_button_new_with_label("Close");
    gtk_widget_add_css_class(close_btn, "ws-button");
    gtk_widget_add_css_class(close_btn, "ws-button-ghost");
    gtk_box_append(GTK_BOX(footer), spacer);
    gtk_box_append(GTK_BOX(footer), close_btn);
    gtk_box_append(GTK_BOX(content), footer);

    gtk_window_set_child(GTK_WINDOW(win), content);
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_admin_add_item), dlg);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_settings_close), dlg);
    g_signal_connect(win, "destroy", G_CALLBACK(on_settings_destroy), dlg);

    rebuild_settings_items(dlg);
    gtk_window_present(GTK_WINDOW(win));
}

/* ============================================================================
 * Live Snapshot Polling & Rendering
 * ============================================================================ */

static void render_ready_queue(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->ready_count);
    gtk_label_set_text(GTK_LABEL(ws->ready_count_label), count_buf);

    clear_container(ws->ready_list_box);
    if (snap->ready_count == 0) {
        gtk_box_append(GTK_BOX(ws->ready_list_box),
                       make_label("No orders waiting", "ws-empty-hint"));
        return;
    }

    int limit = (snap->ready_count > 30) ? 30 : snap->ready_count;
    for (int i = 0; i < limit; i++) {
        const WsOrder *o = &snap->ready_orders[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(card, "ws-queue-card");
        if (i == 0) gtk_widget_add_css_class(card, "ws-queue-next");

        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char title[32];
        snprintf(title, sizeof(title), "O#%d", o->id);
        GtkWidget *tl = make_label(title, "ws-card-id");
        gtk_widget_set_hexpand(tl, TRUE);

        char prio_txt[16];
        snprintf(prio_txt, sizeof(prio_txt), "P%d", o->priority);
        GtkWidget *pl = gtk_label_new(prio_txt);
        gtk_widget_add_css_class(pl, "ws-prio-pill");
        gtk_box_append(GTK_BOX(top), tl);
        gtk_box_append(GTK_BOX(top), pl);
        gtk_box_append(GTK_BOX(card), top);

        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        gtk_box_append(GTK_BOX(card), make_label(items_txt, "ws-card-items"));

        /* Progressive disclosure: show saved PCB / retry / preempt info when relevant */
        if (o->retry_after_sec > snap->sim_time_sec + 1e-6) {
            char rb[96];
            snprintf(rb, sizeof(rb), "Retry %.1fs  \xC2\xB7  PCB CS %d",
                     o->retry_after_sec - snap->sim_time_sec, o->pcb.context_switches);
            gtk_box_append(GTK_BOX(card), make_label(rb, "ws-warn-amber"));
        } else if (o->pcb.context_switches > 0 || o->progress_pct > 0.5) {
            char pb[96];
            snprintf(pb, sizeof(pb), "Saved PCB  \xC2\xB7  PC L%d:U%.0f  \xC2\xB7  CS %d",
                     o->pcb.pc_line, o->pcb.pc_unit, o->pcb.context_switches);
            gtk_box_append(GTK_BOX(card), make_label(pb, "ws-chip-info"));
        }

        gtk_box_append(GTK_BOX(ws->ready_list_box), card);
    }
}

static void render_scheduled_arrivals(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->scheduled_order_count);
    gtk_label_set_text(GTK_LABEL(ws->scheduled_count_label), count_buf);

    clear_container(ws->scheduled_list_box);
    if (snap->scheduled_order_count == 0) {
        gtk_box_append(GTK_BOX(ws->scheduled_list_box),
                       make_label("None scheduled", "ws-empty-hint"));
        return;
    }

    int limit = (snap->scheduled_order_count > 25) ? 25 : snap->scheduled_order_count;
    for (int i = 0; i < limit; i++) {
        const WsOrder *o = &snap->scheduled_orders[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        gtk_widget_add_css_class(card, "ws-sched-card");

        double rem = o->scheduled_arrival_sec - snap->sim_time_sec;
        if (rem < 0.0) rem = 0.0;

        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char title[32];
        snprintf(title, sizeof(title), "O#%d", o->id);
        GtkWidget *tl = make_label(title, "ws-card-id");
        gtk_widget_set_hexpand(tl, TRUE);

        char eta[32];
        snprintf(eta, sizeof(eta), "in %.1fs", rem);
        GtkWidget *el = make_label(eta, "ws-eta-badge");
        gtk_label_set_xalign(GTK_LABEL(el), 1.0);
        gtk_box_append(GTK_BOX(top), tl);
        gtk_box_append(GTK_BOX(top), el);
        gtk_box_append(GTK_BOX(card), top);

        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        gtk_box_append(GTK_BOX(card), make_label(items_txt, "ws-card-items"));
        gtk_box_append(GTK_BOX(ws->scheduled_list_box), card);
    }
}

static void render_robot_bay(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->robot_count);
    gtk_label_set_text(GTK_LABEL(ws->robot_count_label), count_buf);

    clear_container(ws->robot_bay_box);
    for (int i = 0; i < snap->robot_count; i++) {
        const WsRobot *r = &snap->robots[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(card, "ws-robot-card");
        if (r->in_deadlock_cycle) {
            gtk_widget_add_css_class(card, "ws-card-deadlock");
        }

        /* Header row: Robot name + subtle rate + bold semantic state pill */
        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char name_txt[32];
        snprintf(name_txt, sizeof(name_txt), "Robot %d", r->id);
        GtkWidget *id_lbl = make_label(name_txt, "ws-robot-id");
        char rate_txt[32];
        snprintf(rate_txt, sizeof(rate_txt), "%.1f/s",
                 waresync_effective_pick_rate(r, snap->sim_speed));
        GtkWidget *rate_lbl = make_label(rate_txt, "ws-robot-rate");
        gtk_widget_set_hexpand(rate_lbl, TRUE);
        char rate_tip[64];
        snprintf(rate_tip, sizeof(rate_tip), "Base: %.1f/s  |  Effective: %.2f/s (%.2fx)",
                 r->base_pick_rate, waresync_effective_pick_rate(r, snap->sim_speed),
                 snap->sim_speed);
        gtk_widget_set_tooltip_text(rate_lbl, rate_tip);

        GtkWidget *badge = gtk_label_new(waresync_robot_state_to_str(r->state));
        gtk_widget_add_css_class(badge, "ws-state-badge");
        gtk_widget_add_css_class(badge, robot_state_css_class(r->state));
        gtk_box_append(GTK_BOX(top), id_lbl);
        gtk_box_append(GTK_BOX(top), rate_lbl);
        gtk_box_append(GTK_BOX(top), badge);
        gtk_box_append(GTK_BOX(card), top);

        /* Order + Progress Bar (only when active) */
        if (r->current_order_id > 0) {
            GtkWidget *orow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            char otxt[96];
            snprintf(otxt, sizeof(otxt), "O#%d  \xC2\xB7  %s", r->current_order_id, r->current_item);
            GtkWidget *ol = make_label(otxt, "ws-card-items");
            gtk_widget_set_hexpand(ol, TRUE);
            char ptxt[16];
            snprintf(ptxt, sizeof(ptxt), "%.0f%%", r->progress_exact_pct);
            GtkWidget *pl = make_label(ptxt, "ws-card-meta");
            gtk_label_set_xalign(GTK_LABEL(pl), 1.0);
            gtk_box_append(GTK_BOX(orow), ol);
            gtk_box_append(GTK_BOX(orow), pl);
            gtk_box_append(GTK_BOX(card), orow);

            GtkWidget *pbar = gtk_progress_bar_new();
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(pbar),
                                          CLAMP(r->progress_exact_pct / 100.0, 0.0, 1.0));
            gtk_widget_add_css_class(pbar, r->in_deadlock_cycle ? "ws-pbar-danger" : "ws-pbar");
            gtk_box_append(GTK_BOX(card), pbar);

            /* Compact live PCB readout for the running process */
            const WsOrder *active_o = NULL;
            for (int oi = snap->order_count - 1; oi >= 0; oi--) {
                if (snap->orders[oi].id == r->current_order_id) {
                    active_o = &snap->orders[oi];
                    break;
                }
            }
            if (active_o != NULL) {
                char pcb_line[160];
                snprintf(pcb_line, sizeof(pcb_line),
                         "PCB PID %d  \xC2\xB7  %s  \xC2\xB7  PC L%d:U%.0f  \xC2\xB7  CPU %.0fms  \xC2\xB7  CS %d",
                         active_o->pcb.pid,
                         waresync_proc_state_to_str(active_o->pcb.state),
                         active_o->pcb.pc_line,
                         active_o->pcb.pc_unit,
                         active_o->pcb.cpu_time_ms,
                         active_o->pcb.context_switches);
                gtk_box_append(GTK_BOX(card), make_label(pcb_line, "ws-pcb-mini"));
            }
        }

        /* Lock chips — ONLY shown when holding or waiting (zero idle noise!) */
        if (r->held_count > 0 || (r->waiting_item_id >= 0 && r->waiting_item_name[0] != '\0')) {
            GtkWidget *locks_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            gtk_widget_add_css_class(locks_row, "ws-locks-row");
            if (r->held_count > 0) {
                char held[140];
                held[0] = '\0';
                size_t off = 0;
                for (int h = 0; h < r->held_count; h++) {
                    int w = snprintf(held + off, sizeof(held) - off, "%s%s",
                                     (h > 0) ? ", " : "", r->held_item_names[h]);
                    if (w > 0 && (size_t)w < sizeof(held) - off) off += (size_t)w;
                }
                char hchip[160];
                snprintf(hchip, sizeof(hchip), "Held: %s", held);
                gtk_box_append(GTK_BOX(locks_row), make_label(hchip, "ws-chip-held"));
            }
            if (r->waiting_item_id >= 0 && r->waiting_item_name[0] != '\0') {
                char wchip[96];
                snprintf(wchip, sizeof(wchip), "Waits: %s", r->waiting_item_name);
                gtk_box_append(GTK_BOX(locks_row),
                               make_label(wchip, r->in_deadlock_cycle ? "ws-chip-deadlock" : "ws-chip-wait"));
            }
            gtk_box_append(GTK_BOX(card), locks_row);
        }

        /* Completed counter only shown once robot has done work (progressive disclosure) */
        if (r->tasks_completed > 0 || r->rollback_count > 0) {
            char stxt[64];
            if (r->rollback_count > 0) {
                snprintf(stxt, sizeof(stxt), "Done %d  \xC2\xB7  Rollbacks %d",
                         r->tasks_completed, r->rollback_count);
            } else {
                snprintf(stxt, sizeof(stxt), "Done %d", r->tasks_completed);
            }
            gtk_box_append(GTK_BOX(card), make_label(stxt, "ws-card-meta"));
        }

        gtk_box_append(GTK_BOX(ws->robot_bay_box), card);
    }
}

static void render_inventory_dock(WsWorkspace *ws, const WsSnapshot *snap)
{
    clear_container(ws->inv_dock_box);
    if (snap->item_count == 0) {
        gtk_box_append(GTK_BOX(ws->inv_dock_box),
                       make_label("No items yet", "ws-empty-hint"));
        return;
    }

    for (int i = 0; i < snap->item_count; i++) {
        const WsItem *it = &snap->items[i];
        gboolean is_low = (it->available_qty <= it->low_stock_threshold + 1e-9);

        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(card, "ws-inv-card");
        if (it->in_deadlock_cycle) {
            gtk_widget_add_css_class(card, "ws-card-deadlock");
        }

        /* Line 1: Clean Item Name + Bold Available Readout */
        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *nl = make_label(it->name, "ws-inv-name");
        gtk_widget_set_hexpand(nl, TRUE);
        char av_q[24], av_txt[48];
        format_qty_clean(av_q, sizeof(av_q), it->available_qty);
        snprintf(av_txt, sizeof(av_txt), "%s %s", av_q, it->unit);
        GtkWidget *avl = gtk_label_new(av_txt);
        gtk_widget_add_css_class(avl, "ws-inv-avail");
        if (is_low) gtk_widget_add_css_class(avl, "ws-inv-avail-low");
        gtk_box_append(GTK_BOX(top), nl);
        gtk_box_append(GTK_BOX(top), avl);
        gtk_box_append(GTK_BOX(card), top);

        /* Line 2: Sleek segmented bar (8px rounded feel) */
        WsInvBarData *bd = g_new0(WsInvBarData, 1);
        bd->total = it->total_qty;
        bd->reserved = it->reserved_qty;
        bd->available = it->available_qty;
        bd->in_deadlock = it->in_deadlock_cycle;
        bd->low_stock = is_low;

        GtkWidget *bar = gtk_drawing_area_new();
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(bar), 7);
        gtk_widget_set_size_request(bar, -1, 7);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(bar), draw_inventory_bar, bd, g_free);
        gtk_box_append(GTK_BOX(card), bar);

        /* Line 3: Minimal total + optional active lock/low pills */
        GtkWidget *meta = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char tot_q[24], res_q[24], nums[64];
        format_qty_clean(tot_q, sizeof(tot_q), it->total_qty);
        if (it->reserved_qty > 1e-4) {
            format_qty_clean(res_q, sizeof(res_q), it->reserved_qty);
            snprintf(nums, sizeof(nums), "Total %s \xC2\xB7 Locked %s", tot_q, res_q);
        } else {
            snprintf(nums, sizeof(nums), "Total %s", tot_q);
        }
        GtkWidget *ml = make_label(nums, "ws-inv-nums");
        gtk_widget_set_hexpand(ml, TRUE);
        gtk_box_append(GTK_BOX(meta), ml);

        if (it->lock_holder_robot_id > 0) {
            char lk[24];
            snprintf(lk, sizeof(lk), "Locked: R%d", it->lock_holder_robot_id);
            GtkWidget *lkb = gtk_label_new(lk);
            gtk_widget_add_css_class(lkb, it->in_deadlock_cycle ? "ws-chip-deadlock" : "ws-chip-held");
            gtk_box_append(GTK_BOX(meta), lkb);
        }
        if (is_low) {
            GtkWidget *lb = gtk_label_new("LOW");
            gtk_widget_add_css_class(lb, "ws-chip-low");
            gtk_box_append(GTK_BOX(meta), lb);
        }
        gtk_box_append(GTK_BOX(card), meta);

        gtk_box_append(GTK_BOX(ws->inv_dock_box), card);
    }
}

static void render_bottom_drawer(WsWorkspace *ws, const WsSnapshot *snap)
{
    int completed = 0;
    int failed = 0;
    for (int i = 0; i < snap->order_count; i++) {
        if (snap->orders[i].state == WS_ORDER_COMPLETED) completed++;
        if (snap->orders[i].state == WS_ORDER_FAILED_STOCK ||
            snap->orders[i].state == WS_ORDER_FAILED_DEADLOCK) failed++;
    }

    char toggle_txt[160];
    snprintf(toggle_txt, sizeof(toggle_txt),
             "%s  Activity & Logs   \xC2\xB7   Done %d   \xC2\xB7   Failed %d   \xC2\xB7   CS %d   \xC2\xB7   Events %d",
             ws->drawer_expanded ? "\xE2\x96\xBC" : "\xE2\x96\xB2",
             completed, failed, snap->metrics.total_context_switches, snap->trace_count);
    gtk_label_set_text(GTK_LABEL(ws->drawer_toggle_label), toggle_txt);

    if (!ws->drawer_expanded) return;

    /* Live PCB Table (active & recent processes, newest/active first) */
    if (ws->pcb_list_box) {
        clear_container(ws->pcb_list_box);
        gtk_box_append(GTK_BOX(ws->pcb_list_box),
                       make_label("PID    STATE        CPU   PC          PRIO  CPUms   Q(ms)       CS   LOCKS           SAVED CONTEXT",
                                  "ws-pcb-header"));
        int p_shown = 0;
        /* Pass 1: active non-terminated PCBs first */
        for (int pass = 0; pass < 2; pass++) {
            for (int i = snap->order_count - 1; i >= 0 && p_shown < 80; i--) {
                const WsOrder *o = &snap->orders[i];
                gboolean is_term = (o->pcb.state == WS_PROC_TERMINATED);
                if ((pass == 0 && is_term) || (pass == 1 && !is_term)) continue;

                char cpu_s[12], pc_s[20], q_s[20], row[320];
                if (o->pcb.assigned_cpu > 0) {
                    snprintf(cpu_s, sizeof(cpu_s), "R%d", o->pcb.assigned_cpu);
                } else {
                    snprintf(cpu_s, sizeof(cpu_s), "-");
                }
                snprintf(pc_s, sizeof(pc_s), "L%d:U%.0f", o->pcb.pc_line, o->pcb.pc_unit);
                snprintf(q_s, sizeof(q_s), "%.0f/%d", o->pcb.quantum_used_ms,
                         o->pcb.quantum_limit_ms > 0 ? o->pcb.quantum_limit_ms : snap->rr_quantum_ms);
                const char *locks = o->pcb.held_locks[0] ? o->pcb.held_locks
                                  : (o->pcb.waiting_lock[0] ? o->pcb.waiting_lock : "-");
                const char *ctx = o->pcb.saved_ctx[0] ? o->pcb.saved_ctx
                                : (o->pcb.last_save_reason[0] ? o->pcb.last_save_reason : "-");

                snprintf(row, sizeof(row),
                         "%-6d %-12s %-5s %-11s P%-4d %-7.0f %-11s %-4d %-15.15s %s%s%s",
                         o->pcb.pid > 0 ? o->pcb.pid : o->id,
                         waresync_proc_state_to_str(o->pcb.state),
                         cpu_s, pc_s, o->priority,
                         o->pcb.cpu_time_ms, q_s,
                         o->pcb.context_switches,
                         locks,
                         o->pcb.last_save_reason[0] ? o->pcb.last_save_reason : "-",
                         (ctx[0] && strcmp(ctx, "-") != 0) ? " " : "",
                         (ctx[0] && strcmp(ctx, "-") != 0) ? ctx : "");
                const gchar *cls = "ws-trace-row";
                if (o->pcb.state == WS_PROC_RUNNING) cls = "ws-pcb-running";
                else if (o->pcb.state == WS_PROC_WAITING) cls = "ws-trace-warn";
                else if (o->pcb.state == WS_PROC_READY) cls = "ws-pcb-ready";
                else if (o->pcb.state == WS_PROC_TERMINATED) cls = "ws-pcb-done";
                gtk_box_append(GTK_BOX(ws->pcb_list_box), make_label(row, cls));
                p_shown++;
            }
        }
        if (p_shown == 0) {
            gtk_box_append(GTK_BOX(ws->pcb_list_box),
                           make_label("No processes yet. Submit or generate orders to inspect live PCBs.",
                                      "ws-empty-hint"));
        }
    }

    clear_container(ws->completed_list_box);
    clear_container(ws->failed_list_box);

    int c_shown = 0, f_shown = 0;
    for (int i = snap->order_count - 1; i >= 0; i--) {
        const WsOrder *o = &snap->orders[i];
        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        if (o->state == WS_ORDER_COMPLETED && c_shown < 80) {
            char line[280];
            snprintf(line, sizeof(line),
                     "[t=%.2fs] O#%d  R%d  P%d  |  %s  |  Rollbacks: %d",
                     o->finish_sim_sec, o->id, o->assigned_robot_id,
                     o->priority, items_txt, o->rollback_count);
            gtk_box_append(GTK_BOX(ws->completed_list_box), make_label(line, "ws-drawer-row-ok"));
            c_shown++;
        } else if ((o->state == WS_ORDER_FAILED_STOCK || o->state == WS_ORDER_FAILED_DEADLOCK) && f_shown < 80) {
            char line[280];
            snprintf(line, sizeof(line),
                     "[t=%.2fs] O#%d  %s  |  %s",
                     o->finish_sim_sec, o->id,
                     o->fail_reason[0] ? o->fail_reason : waresync_order_state_to_str(o->state),
                     items_txt);
            gtk_box_append(GTK_BOX(ws->failed_list_box), make_label(line, "ws-drawer-row-fail"));
            f_shown++;
        }
    }
    if (c_shown == 0) {
        gtk_box_append(GTK_BOX(ws->completed_list_box), make_label("No completed orders yet.", "ws-empty-hint"));
    }
    if (f_shown == 0) {
        gtk_box_append(GTK_BOX(ws->failed_list_box), make_label("No failed/rejected orders.", "ws-empty-hint"));
    }

    /* Trace log (newest first for immediate visibility) */
    uint64_t newest_seq = (snap->trace_count > 0) ? snap->trace_events[snap->trace_count - 1].seq : 0;
    if (ws->trace_dirty || newest_seq != ws->last_trace_seq) {
        ws->trace_dirty = FALSE;
        ws->last_trace_seq = newest_seq;
        clear_container(ws->trace_list_box);
        int start = (snap->trace_count > 120) ? snap->trace_count - 120 : 0;
        for (int i = snap->trace_count - 1; i >= start; i--) {
            const WsTraceEvent *ev = &snap->trace_events[i];
            char line[280];
            snprintf(line, sizeof(line), "[t=%.2fs] [%s] %s",
                     ev->sim_time_sec, ev->category, ev->message);
            const gchar *cls = "ws-trace-row";
            if (strcmp(ev->category, "DEADLOCK_DETECTED") == 0) cls = "ws-trace-danger";
            else if (strcmp(ev->category, "DEADLOCK_RECOVERY") == 0) cls = "ws-trace-ok";
            else if (strcmp(ev->category, "STOCK_SHORTAGE") == 0) cls = "ws-trace-warn";
            else if (strcmp(ev->category, "PCB_SAVE") == 0 ||
                     strcmp(ev->category, "PCB_RESTORE") == 0) cls = "ws-pcb-ready";
            gtk_box_append(GTK_BOX(ws->trace_list_box), make_label(line, cls));
        }
        if (snap->trace_count == 0) {
            gtk_box_append(GTK_BOX(ws->trace_list_box), make_label("Trace log empty.", "ws-empty-hint"));
        }
    }
}

static gboolean refresh_snapshot(gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    if (!ws || !ws->warehouse) return G_SOURCE_CONTINUE;

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) {
        return G_SOURCE_CONTINUE;
    }

    /* Update header badges & controls */
    gtk_label_set_text(GTK_LABEL(ws->wh_label), snap.warehouse_name);
    if (ws->wh_btn != NULL) {
        if (snap.filepath[0] != '\0') {
            char tip[WS_MAX_PATH_LEN + 64];
            snprintf(tip, sizeof(tip), "File: %s  ·  Auto-saves: %llu (click to switch)",
                     snap.filepath, (unsigned long long)snap.save_count);
            gtk_widget_set_tooltip_text(ws->wh_btn, tip);
        } else {
            gtk_widget_set_tooltip_text(ws->wh_btn, "Switch or load another warehouse");
        }
    }

    gtk_label_set_text(GTK_LABEL(ws->algo_badge), waresync_algo_to_str(snap.active_algo));

    gtk_label_set_text(GTK_LABEL(ws->deadlock_badge),
                       snap.prevent_deadlock ? "Safe: ON" : "Safe: OFF");
    gtk_widget_remove_css_class(ws->deadlock_badge, "ws-badge-on");
    gtk_widget_remove_css_class(ws->deadlock_badge, "ws-badge-off");
    gtk_widget_add_css_class(ws->deadlock_badge,
                             snap.prevent_deadlock ? "ws-badge-on" : "ws-badge-off");

    if (snap.deadlock_halted) {
        gtk_button_set_label(GTK_BUTTON(ws->play_pause_btn), "Halted");
        gtk_widget_set_sensitive(ws->play_pause_btn, FALSE);
    } else {
        gtk_widget_set_sensitive(ws->play_pause_btn, TRUE);
        gtk_button_set_label(GTK_BUTTON(ws->play_pause_btn),
                             snap.paused ? "\xE2\x96\xB6 Play" : "\xE2\x8F\xB8 Pause");
    }

    char clk[24];
    snprintf(clk, sizeof(clk), "%.1fs", snap.sim_time_sec);
    gtk_label_set_text(GTK_LABEL(ws->clock_label), clk);

    ws->updating_controls = TRUE;
    gtk_range_set_value(GTK_RANGE(ws->speed_scale), snap.sim_speed);
    char spd[16];
    snprintf(spd, sizeof(spd), "%.2gx", snap.sim_speed);
    gtk_label_set_text(GTK_LABEL(ws->speed_label), spd);
    ws->updating_controls = FALSE;

    /* Deadlock alert banner */
    if (snap.deadlock_detected) {
        gtk_label_set_text(GTK_LABEL(ws->deadlock_chain_label),
                           snap.cycle_chain[0] ? snap.cycle_chain : "Circular wait detected in Wait-For Graph.");
        gtk_widget_set_visible(ws->deadlock_banner, TRUE);
    } else {
        gtk_widget_set_visible(ws->deadlock_banner, FALSE);
    }

    /* Update intake dropdowns & 4-column pipeline */
    refresh_intake_dropdowns(ws, &snap);
    render_ready_queue(ws, &snap);
    render_scheduled_arrivals(ws, &snap);
    render_robot_bay(ws, &snap);
    render_inventory_dock(ws, &snap);
    render_bottom_drawer(ws, &snap);

    waresync_free_snapshot(&snap);
    return G_SOURCE_CONTINUE;
}

/* ============================================================================
 * Build Main Layout: Slim Header + Deadlock Banner + 4-Column Pipeline + Drawer
 * (ZERO sidebar!)
 * ============================================================================ */

static GtkWidget *build_top_header(WsWorkspace *ws)
{
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(hdr, "ws-pipe-header");

    GtkWidget *mark = ws_header_create_brand_mark();
    gtk_widget_set_size_request(mark, 26, 26);
    gtk_box_append(GTK_BOX(hdr), mark);

    GtkWidget *brand = make_label("WareSync", "ws-pipe-brand");
    gtk_box_append(GTK_BOX(hdr), brand);

    /* Warehouse selector button */
    GtkWidget *wh_btn = gtk_button_new();
    ws->wh_btn = wh_btn;
    ws->wh_label = gtk_label_new("Warehouse");
    gtk_widget_add_css_class(ws->wh_label, "ws-wh-name");
    GtkWidget *wh_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(wh_box), ws->wh_label);
    gtk_box_append(GTK_BOX(wh_box), gtk_label_new("\xE2\x96\xBE"));
    gtk_button_set_child(GTK_BUTTON(wh_btn), wh_box);
    gtk_widget_add_css_class(wh_btn, "ws-hdr-pill");
    gtk_widget_set_tooltip_text(wh_btn, "Switch or load another warehouse");
    g_signal_connect(wh_btn, "clicked", G_CALLBACK(on_switch_ws_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), wh_btn);

    /* Status badges */
    ws->algo_badge = gtk_label_new("FCFS");
    gtk_widget_add_css_class(ws->algo_badge, "ws-hdr-badge");
    gtk_widget_set_tooltip_text(ws->algo_badge, "Active scheduling algorithm");
    gtk_box_append(GTK_BOX(hdr), ws->algo_badge);

    ws->deadlock_badge = gtk_label_new("Safe: ON");
    gtk_widget_add_css_class(ws->deadlock_badge, "ws-hdr-badge");
    gtk_widget_add_css_class(ws->deadlock_badge, "ws-badge-on");
    gtk_widget_set_tooltip_text(ws->deadlock_badge, "Deadlock Prevention (Canonical Lock Ordering)");
    gtk_box_append(GTK_BOX(hdr), ws->deadlock_badge);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(hdr), spacer);

    /* Global Simulation Controls: Play/Pause, Reset, simTime, Speed Slider */
    ws->play_pause_btn = gtk_button_new_with_label("\xE2\x8F\xB8 Pause");
    gtk_widget_add_css_class(ws->play_pause_btn, "ws-btn-mini-primary");
    g_signal_connect(ws->play_pause_btn, "clicked", G_CALLBACK(on_play_pause_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->play_pause_btn);

    ws->reset_btn = gtk_button_new_with_label("Reset");
    gtk_widget_add_css_class(ws->reset_btn, "ws-btn-mini");
    g_signal_connect(ws->reset_btn, "clicked", G_CALLBACK(on_reset_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->reset_btn);

    ws->clock_label = gtk_label_new("0.0s");
    gtk_widget_add_css_class(ws->clock_label, "ws-clock-pill");
    gtk_widget_set_tooltip_text(ws->clock_label, "Simulation clock (simTime)");
    gtk_box_append(GTK_BOX(hdr), ws->clock_label);

    GtkWidget *spd_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(spd_box, "ws-speed-box");
    ws->speed_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                               WS_MIN_SIM_SPEED, WS_MAX_SIM_SPEED, 0.25);
    gtk_scale_set_draw_value(GTK_SCALE(ws->speed_scale), FALSE);
    gtk_range_set_value(GTK_RANGE(ws->speed_scale), 1.0);
    gtk_widget_set_size_request(ws->speed_scale, 90, -1);
    gtk_widget_set_tooltip_text(ws->speed_scale, "Simulation speed (0.25x to 8x)");
    g_signal_connect(ws->speed_scale, "value-changed", G_CALLBACK(on_speed_changed), ws);
    ws->speed_label = gtk_label_new("1x");
    gtk_widget_add_css_class(ws->speed_label, "ws-speed-val");
    gtk_widget_set_size_request(ws->speed_label, 38, -1);
    gtk_box_append(GTK_BOX(spd_box), ws->speed_scale);
    gtk_box_append(GTK_BOX(spd_box), ws->speed_label);
    gtk_box_append(GTK_BOX(hdr), spd_box);

    /* Modal Triggers */
    ws->config_btn = gtk_button_new_with_label("Config");
    gtk_widget_add_css_class(ws->config_btn, "ws-btn-mini");
    gtk_widget_set_tooltip_text(ws->config_btn, "Warehouse Config & Deadlock Prevention");
    g_signal_connect(ws->config_btn, "clicked", G_CALLBACK(on_open_config_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->config_btn);

    ws->settings_btn = gtk_button_new_with_label("Settings");
    gtk_widget_add_css_class(ws->settings_btn, "ws-btn-mini");
    gtk_widget_set_tooltip_text(ws->settings_btn, "Manage Inventory in Settings");
    g_signal_connect(ws->settings_btn, "clicked", G_CALLBACK(on_open_settings_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->settings_btn);

    return hdr;
}

static GtkWidget *build_deadlock_banner(WsWorkspace *ws)
{
    GtkWidget *banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(banner, "ws-deadlock-banner");

    GtkWidget *text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(text_col, TRUE);
    gtk_box_append(GTK_BOX(text_col),
                   make_label("\xE2\x9A\xA0  DEADLOCK DETECTED — Circular Wait Halted", "ws-deadlock-title"));
    ws->deadlock_chain_label = make_label("", "ws-deadlock-chain");
    gtk_box_append(GTK_BOX(text_col), ws->deadlock_chain_label);

    ws->resolve_btn = gtk_button_new_with_label("Resolve Deadlock");
    gtk_widget_add_css_class(ws->resolve_btn, "ws-btn-resolve");
    gtk_widget_set_valign(ws->resolve_btn, GTK_ALIGN_CENTER);
    g_signal_connect(ws->resolve_btn, "clicked", G_CALLBACK(on_resolve_deadlock_clicked), ws);

    gtk_box_append(GTK_BOX(banner), text_col);
    gtk_box_append(GTK_BOX(banner), ws->resolve_btn);
    gtk_widget_set_visible(banner, FALSE);

    ws->deadlock_banner = banner;
    return banner;
}

static GtkWidget *build_col1_intake(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 300, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(hdr), make_label("Order Intake", "ws-col-title"));
    gtk_box_append(GTK_BOX(col), hdr);

    GtkWidget *intake_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(intake_card, "ws-panel-card");

    ws->intake_rows_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    add_intake_row(ws, TRUE);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_rows_box);

    GtkWidget *prio_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(prio_row), make_label("Priority", "ws-field-label"));
    ws->intake_priority_spin = gtk_spin_button_new_with_range(1, 10, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(ws->intake_priority_spin), 5);
    gtk_widget_set_size_request(ws->intake_priority_spin, 72, -1);
    gtk_box_append(GTK_BOX(prio_row), ws->intake_priority_spin);
    GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(sp, TRUE);
    gtk_box_append(GTK_BOX(prio_row), sp);
    gtk_box_append(GTK_BOX(intake_card), prio_row);

    ws->intake_warning_label = make_label("", "ws-warn-amber");
    gtk_widget_set_visible(ws->intake_warning_label, FALSE);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_warning_label);

    ws->intake_submit_btn = gtk_button_new_with_label("Submit Order");
    gtk_widget_add_css_class(ws->intake_submit_btn, "ws-button");
    gtk_widget_add_css_class(ws->intake_submit_btn, "ws-button-primary");
    g_signal_connect(ws->intake_submit_btn, "clicked", G_CALLBACK(on_submit_manual_order), ws);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_submit_btn);
    gtk_box_append(GTK_BOX(col), intake_card);

    /* Minimal Contention-Aware Generator Card */
    GtkWidget *gen_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(gen_card, "ws-panel-card");
    gtk_box_append(GTK_BOX(gen_card), make_label("RANDOM BATCH", "ws-section-kicker"));

    GtkWidget *gen_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkStringList *cnt_list = gtk_string_list_new(GEN_COUNTS);
    ws->gen_count_dropdown = gtk_drop_down_new(G_LIST_MODEL(cnt_list), NULL);
    g_object_unref(cnt_list);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(ws->gen_count_dropdown), 0);
    gtk_widget_set_size_request(ws->gen_count_dropdown, 74, -1);

    ws->gen_btn = gtk_button_new_with_label("Generate Random Orders");
    gtk_widget_set_hexpand(ws->gen_btn, TRUE);
    gtk_widget_add_css_class(ws->gen_btn, "ws-button");
    gtk_widget_add_css_class(ws->gen_btn, "ws-button-outline-green");
    gtk_widget_set_tooltip_text(ws->gen_btn, "Seeds stock contention & inverted pairs with staggered arrivals");
    g_signal_connect(ws->gen_btn, "clicked", G_CALLBACK(on_generate_random_clicked), ws);

    gtk_box_append(GTK_BOX(gen_row), ws->gen_count_dropdown);
    gtk_box_append(GTK_BOX(gen_row), ws->gen_btn);
    gtk_box_append(GTK_BOX(gen_card), gen_row);

    ws->gen_status_label = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(gen_card), ws->gen_status_label);
    gtk_box_append(GTK_BOX(col), gen_card);

    return col;
}

static GtkWidget *build_col2_queue(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 270, -1);

    GtkWidget *rh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(rh), make_label("Ready Queue", "ws-col-title"));
    GtkWidget *rs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(rs, TRUE);
    gtk_box_append(GTK_BOX(rh), rs);
    ws->ready_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->ready_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(rh), ws->ready_count_label);
    gtk_box_append(GTK_BOX(col), rh);

    ws->ready_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
    GtkWidget *rscroll = make_vscroll(ws->ready_list_box);
    gtk_widget_add_css_class(rscroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), rscroll);

    GtkWidget *sh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(sh), make_label("UPCOMING", "ws-section-kicker"));
    GtkWidget *ss = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(ss, TRUE);
    gtk_box_append(GTK_BOX(sh), ss);
    ws->scheduled_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->scheduled_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(sh), ws->scheduled_count_label);
    gtk_box_append(GTK_BOX(col), sh);

    ws->scheduled_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *sscroll = make_vscroll(ws->scheduled_list_box);
    gtk_widget_add_css_class(sscroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), sscroll);

    return col;
}

static GtkWidget *build_col3_robots(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_add_css_class(col, "ws-pipe-arena");
    gtk_widget_set_hexpand(col, TRUE);
    gtk_widget_set_size_request(col, 380, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(hdr), make_label("Robots", "ws-col-title"));
    GtkWidget *rs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(rs, TRUE);
    gtk_box_append(GTK_BOX(hdr), rs);
    ws->robot_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->robot_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(hdr), ws->robot_count_label);
    gtk_box_append(GTK_BOX(col), hdr);

    ws->robot_bay_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *scroll = make_vscroll(ws->robot_bay_box);
    gtk_widget_add_css_class(scroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), scroll);

    return col;
}

static GtkWidget *build_col4_inventory(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 275, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(hdr), make_label("Inventory", "ws-col-title"));
    GtkWidget *ro = make_label("Read-only", "ws-col-sub");
    gtk_label_set_xalign(GTK_LABEL(ro), 1.0);
    gtk_widget_set_hexpand(ro, TRUE);
    gtk_box_append(GTK_BOX(hdr), ro);
    gtk_box_append(GTK_BOX(col), hdr);

    ws->inv_dock_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll = make_vscroll(ws->inv_dock_box);
    gtk_widget_add_css_class(scroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), scroll);

    GtkWidget *manage_btn = gtk_button_new_with_label("Manage in Settings");
    gtk_widget_add_css_class(manage_btn, "ws-button");
    gtk_widget_add_css_class(manage_btn, "ws-button-ghost");
    g_signal_connect(manage_btn, "clicked", G_CALLBACK(on_open_settings_clicked), ws);
    gtk_box_append(GTK_BOX(col), manage_btn);

    return col;
}

static GtkWidget *build_bottom_drawer(WsWorkspace *ws)
{
    GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(wrap, "ws-bottom-drawer");

    ws->drawer_toggle_btn = gtk_button_new();
    gtk_widget_add_css_class(ws->drawer_toggle_btn, "ws-drawer-toggle");
    ws->drawer_toggle_label = make_label(
        "\xE2\x96\xB2  Activity & Logs   \xC2\xB7   Done 0   \xC2\xB7   Failed 0   \xC2\xB7   CS 0   \xC2\xB7   Events 0",
        "ws-drawer-toggle-text");
    gtk_button_set_child(GTK_BUTTON(ws->drawer_toggle_btn), ws->drawer_toggle_label);
    g_signal_connect(ws->drawer_toggle_btn, "clicked", G_CALLBACK(on_drawer_toggle_clicked), ws);
    gtk_box_append(GTK_BOX(wrap), ws->drawer_toggle_btn);

    ws->drawer_body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(ws->drawer_body, -1, 210);
    gtk_widget_set_visible(ws->drawer_body, FALSE); /* Collapsed by default */

    ws->drawer_notebook = gtk_notebook_new();
    gtk_widget_add_css_class(ws->drawer_notebook, "ws-drawer-tabs");

    ws->pcb_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->pcb_list_box),
                             gtk_label_new("PCB Table"));

    ws->completed_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->completed_list_box),
                             gtk_label_new("Completed Orders"));

    ws->failed_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->failed_list_box),
                             gtk_label_new("Failed / Rejected Orders"));

    ws->trace_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->trace_list_box),
                             gtk_label_new("Event / Concurrency Trace Log"));

    gtk_box_append(GTK_BOX(ws->drawer_body), ws->drawer_notebook);
    gtk_box_append(GTK_BOX(wrap), ws->drawer_body);
    return wrap;
}

WsWorkspace *ws_workspace_new(void)
{
    WsWorkspace *ws = g_new0(WsWorkspace, 1);

    ws->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(ws->root, "ws-pipeline-root");

    gtk_box_append(GTK_BOX(ws->root), build_top_header(ws));
    gtk_box_append(GTK_BOX(ws->root), build_deadlock_banner(ws));

    GtkWidget *canvas = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(canvas, "ws-pipeline-canvas");
    gtk_widget_set_vexpand(canvas, TRUE);
    gtk_widget_set_hexpand(canvas, TRUE);

    gtk_box_append(GTK_BOX(canvas), build_col1_intake(ws));
    gtk_box_append(GTK_BOX(canvas), build_col2_queue(ws));
    gtk_box_append(GTK_BOX(canvas), build_col3_robots(ws));
    gtk_box_append(GTK_BOX(canvas), build_col4_inventory(ws));
    gtk_box_append(GTK_BOX(ws->root), canvas);

    gtk_box_append(GTK_BOX(ws->root), build_bottom_drawer(ws));
    return ws;
}

GtkWidget *ws_workspace_get_widget(WsWorkspace *workspace)
{
    return workspace->root;
}

void ws_workspace_set_parent(WsWorkspace *workspace, GtkWindow *parent)
{
    if (workspace) workspace->parent = parent;
}

void ws_workspace_set_callbacks(WsWorkspace *workspace,
                                WsWorkspaceActionCb on_switch_workspace,
                                WsWorkspaceActionCb on_quit,
                                gpointer user_data)
{
    if (!workspace) return;
    workspace->on_switch_workspace = on_switch_workspace;
    workspace->on_quit = on_quit;
    workspace->callback_user_data = user_data;
}

WsStatus ws_workspace_set_warehouse(WsWorkspace *workspace, WsWarehouse *warehouse)
{
    if (!workspace || !warehouse) return WS_ERR_INVALID_ARG;
    ws_workspace_clear_warehouse(workspace);
    workspace->warehouse = warehouse;
    workspace->inv_sig[0] = '\0';
    workspace->last_trace_seq = 0;
    workspace->trace_dirty = TRUE;

    if (!warehouse->running) {
        WsStatus st = waresync_start(warehouse);
        if (st != WS_OK) {
            workspace->warehouse = NULL;
            return st;
        }
    }
    refresh_snapshot(workspace);
    return WS_OK;
}

void ws_workspace_start_polling(WsWorkspace *workspace)
{
    if (!workspace || workspace->poll_id != 0) return;
    workspace->poll_id = g_timeout_add(140, refresh_snapshot, workspace);
}

void ws_workspace_clear_warehouse(WsWorkspace *workspace)
{
    if (!workspace) return;
    if (workspace->poll_id != 0) {
        g_source_remove(workspace->poll_id);
        workspace->poll_id = 0;
    }
    if (workspace->config_dlg) {
        gtk_window_destroy(GTK_WINDOW(workspace->config_dlg->dialog));
    }
    if (workspace->settings_dlg) {
        gtk_window_destroy(GTK_WINDOW(workspace->settings_dlg->dialog));
    }
    if (workspace->warehouse) {
        waresync_stop(workspace->warehouse);
        waresync_destroy(workspace->warehouse);
        workspace->warehouse = NULL;
    }
    workspace->inv_sig[0] = '\0';
    workspace->inv_count = 0;
    workspace->last_trace_seq = 0;
    workspace->trace_dirty = TRUE;
    if (workspace->pcb_list_box) clear_container(workspace->pcb_list_box);
    if (workspace->trace_list_box) clear_container(workspace->trace_list_box);
    if (workspace->completed_list_box) clear_container(workspace->completed_list_box);
    if (workspace->failed_list_box) clear_container(workspace->failed_list_box);
}

void ws_workspace_free(WsWorkspace *workspace)
{
    if (!workspace) return;
    ws_workspace_clear_warehouse(workspace);
    g_list_free_full(workspace->intake_rows, g_free);
    g_free(workspace);
}
