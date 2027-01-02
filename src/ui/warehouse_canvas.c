#include "ui/warehouse_canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAX_FLYING_ARCS   24
#define MAX_PARTICLES     64
#define MAX_FLOATING_TAGS 24
#define MAX_SHELF_VIS     WS_MAX_ITEMS

typedef struct {
    gboolean active;
    double t;         /* 0..1 */
    double dur;       /* seconds */
    double x0, y0;
    double cx, cy;    /* quadratic bezier control */
    double x1, y1;
    double r, g, b;
    char label[24];
    gboolean is_wave; /* expanding signal ring instead of flying packet */
} WsFlyingArc;

typedef struct {
    gboolean active;
    double x, y;
    double vx, vy;
    double life;      /* 1 -> 0 */
    double size;
    double r, g, b;
} WsParticle;

typedef struct {
    gboolean active;
    double x, y;
    double life;      /* 1 -> 0 */
    double r, g, b;
    char text[32];
} WsFloatTag;

typedef struct {
    int id;
    double x, y;
    double target_x, target_y;
    double wheel_phase;
    double arm_phase;
    double pick_flash;
    double carry_crates;
    double last_progress;
    uint64_t last_pick_seq;
    uint64_t last_event_seq;
    gboolean initialized;
} WsRobotAnim;

typedef struct {
    int item_id;
    char name[WS_MAX_NAME_LEN];
    char unit[WS_MAX_UNIT_LEN];
    double total_qty;
    double reserved_qty;
    double available_qty;
    double low_thresh;
    int lock_holder_robot_id;
    int turn_order_id;
    int queued_waiter_count;
    gboolean in_deadlock_cycle;
    double flash;
} WsShelfVis;

typedef struct {
    int id;
    int prio;
    int aging_boost;
    gboolean has_turn;
    gboolean escalated;
    gboolean saved_pcb;
    char waiting_item[WS_MAX_NAME_LEN];
    char item_summary[WS_MAX_NAME_LEN];
    int wait_pos;
} WsMiniOrder;

typedef struct {
    int id;
    WsRobotState state;
    int current_order_id;
    int target_item_id;
    int held_count;
    int held_item_ids[WS_MAX_ORDER_LINES];
    char held_summary[48];
    char current_item[WS_MAX_NAME_LEN];
    int waiting_item_id;
    char waiting_item_name[WS_MAX_NAME_LEN];
    double progress_pct;
    double pick_rate;
    gboolean in_pathway;
    gboolean in_packing;
    gboolean in_deadlock_cycle;
    int defer_count;
    int signals_sent;
    uint64_t last_pick_seq;
    uint64_t last_event_seq;
    char last_event_kind[16];
    int last_event_order_id;
    int last_event_item_id;
} WsRobotCache;

struct WsWarehouseCanvas {
    GtkWidget *area;
    guint tick_id;
    gboolean active;
    gboolean expanded;
    gint64 last_frame_us;
    double anim_time;

    /* Layout geometry cache (updated on draw) */
    double last_w, last_h;

    /* Snapshot-derived display state */
    gboolean has_data;
    gboolean paused;
    gboolean deadlock_halted;
    gboolean deadlock_detected;
    gboolean prevent_deadlock;
    double sim_speed;
    WsSchedAlgo active_algo;

    int pathway_used, pathway_cap, pathway_waiters;
    int packing_used, packing_cap, packing_waiters;

    int shelf_count;
    WsShelfVis shelves[MAX_SHELF_VIS];

    int ready_total;
    int ready_vis_count;
    WsMiniOrder ready_vis[12];

    int wait_total;
    int wait_vis_count;
    WsMiniOrder wait_vis[12];

    int robot_count;
    WsRobotCache robots[WS_MAX_ROBOTS_TRACKED];
    WsRobotAnim robot_anim[WS_MAX_ROBOTS_TRACKED];

    WsFlyingArc arcs[MAX_FLYING_ARCS];
    WsParticle particles[MAX_PARTICLES];
    WsFloatTag tags[MAX_FLOATING_TAGS];
};

static double clampd(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void round_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    double rr = fmin(r, fmin(w * 0.5, h * 0.5));
    if (rr < 0.0) rr = 0.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - rr, y + rr, rr, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - rr, y + h - rr, rr, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + rr, y + h - rr, rr, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + rr, y + rr, rr, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

static void draw_txt(cairo_t *cr, const char *text, double x, double y,
                     double size, gboolean bold, double r, double g, double b, double a) {
    cairo_select_font_face(cr, "Segoe UI", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, text ? text : "");
}

static void draw_txt_centered(cairo_t *cr, const char *text, double cx, double y,
                              double size, gboolean bold, double r, double g, double b, double a) {
    cairo_text_extents_t ext;
    cairo_select_font_face(cr, "Segoe UI", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, text ? text : "", &ext);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, cx - (ext.width * 0.5 + ext.x_bearing), y);
    cairo_show_text(cr, text ? text : "");
}

static void draw_mono(cairo_t *cr, const char *text, double x, double y,
                      double size, gboolean bold, double r, double g, double b, double a) {
    cairo_select_font_face(cr, "Cascadia Code", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, text ? text : "");
}

static void spawn_particle_burst(WsWarehouseCanvas *c, double x, double y,
                                 int count, double r, double g, double b) {
    int spawned = 0;
    for (int i = 0; i < MAX_PARTICLES && spawned < count; i++) {
        if (!c->particles[i].active) {
            double ang = (2.0 * M_PI * (double)spawned) / (double)count +
                         fmod(c->anim_time * 3.7 + i * 0.9, 0.8);
            double spd = 28.0 + (double)((i * 19) % 45);
            c->particles[i].active = TRUE;
            c->particles[i].x = x;
            c->particles[i].y = y;
            c->particles[i].vx = cos(ang) * spd;
            c->particles[i].vy = sin(ang) * spd - 14.0;
            c->particles[i].life = 1.0;
            c->particles[i].size = 2.0 + (double)(i % 3) * 0.8;
            c->particles[i].r = r;
            c->particles[i].g = g;
            c->particles[i].b = b;
            spawned++;
        }
    }
}

static void spawn_tag(WsWarehouseCanvas *c, double x, double y,
                      const char *text, double r, double g, double b) {
    for (int i = 0; i < MAX_FLOATING_TAGS; i++) {
        if (!c->tags[i].active) {
            c->tags[i].active = TRUE;
            c->tags[i].x = x;
            c->tags[i].y = y;
            c->tags[i].life = 1.0;
            c->tags[i].r = r;
            c->tags[i].g = g;
            c->tags[i].b = b;
            snprintf(c->tags[i].text, sizeof(c->tags[i].text), "%s", text);
            return;
        }
    }
}

static void spawn_arc(WsWarehouseCanvas *c,
                      double x0, double y0, double x1, double y1,
                      double lift, double dur,
                      double r, double g, double b,
                      const char *label, gboolean is_wave) {
    for (int i = 0; i < MAX_FLYING_ARCS; i++) {
        if (!c->arcs[i].active) {
            WsFlyingArc *a = &c->arcs[i];
            a->active = TRUE;
            a->t = 0.0;
            a->dur = (dur > 0.1) ? dur : 0.7;
            a->x0 = x0;
            a->y0 = y0;
            a->x1 = x1;
            a->y1 = y1;
            a->cx = (x0 + x1) * 0.5;
            a->cy = fmin(y0, y1) - lift;
            a->r = r;
            a->g = g;
            a->b = b;
            a->is_wave = is_wave;
            snprintf(a->label, sizeof(a->label), "%s", label ? label : "");
            return;
        }
    }
}

/* Compute zone rectangles deterministically so draw & event spawning match */
typedef struct {
    double ready_x, ready_y, ready_w, ready_h;
    double wait_x, wait_y, wait_w, wait_h;
    double shelf_x, shelf_y, shelf_w, shelf_h;
    double pack_x, pack_y, pack_w, pack_h;
    double path_y;
    double floor_y;
    double floor_x0, floor_x1;
} WsLayout;

static void compute_viewport(const WsWarehouseCanvas *c,
                             double raw_w, double raw_h,
                             double *out_scale, double *out_lw, double *out_lh) {
    double s = 1.0;
    if (c && c->expanded) {
        s = clampd(fmin(raw_w / 780.0, raw_h / 410.0), 1.25, 2.35);
    } else if (raw_w > 760.0 && raw_h > 380.0) {
        s = clampd(fmin(raw_w / 720.0, raw_h / 360.0), 1.0, 1.45);
    }
    *out_scale = s;
    *out_lw = raw_w / s;
    *out_lh = raw_h / s;
}

static void compute_layout(double w, double h, WsLayout *L) {
    double pad = 12.0;
    double side_w = clampd(w * 0.19, 108.0, 148.0);
    double pack_w = clampd(w * 0.16, 92.0, 128.0);

    L->ready_x = pad;
    L->ready_y = 32.0;
    L->ready_w = side_w;
    L->ready_h = clampd((h - 80.0) * 0.52, 100.0, 152.0);

    L->wait_x = pad;
    L->wait_y = L->ready_y + L->ready_h + 10.0;
    L->wait_w = side_w;
    L->wait_h = fmax(76.0, h - L->wait_y - 26.0);

    L->pack_w = pack_w;
    L->pack_x = w - pad - pack_w;
    L->pack_y = 32.0;
    L->pack_h = fmax(160.0, h - 60.0);

    L->shelf_x = L->ready_x + L->ready_w + 14.0;
    L->shelf_w = fmax(160.0, L->pack_x - 14.0 - L->shelf_x);
    L->shelf_y = 34.0;
    L->shelf_h = clampd(h * 0.42, 128.0, 168.0);

    L->path_y = L->shelf_y + L->shelf_h + 24.0;
    L->floor_y = clampd(h - 60.0, L->path_y + 44.0, h - 46.0);
    L->floor_x0 = L->shelf_x + 22.0;
    L->floor_x1 = L->shelf_x + L->shelf_w - 22.0;
}

static int find_shelf_vis_idx(const WsWarehouseCanvas *c, int item_id) {
    if (item_id < 0) return -1;
    for (int i = 0; i < c->shelf_count; i++) {
        if (c->shelves[i].item_id == item_id) return i;
    }
    return -1;
}

static void shelf_rect(const WsWarehouseCanvas *c, const WsLayout *L, int sidx,
                       double *out_x, double *out_y, double *out_w, double *out_h) {
    int n = (c->shelf_count > 0) ? c->shelf_count : 1;
    int rows = (n > 1) ? 2 : 1;
    int cols_top = (n + 1) / rows;
    int cols_bot = n - cols_top;
    int row = (rows == 1 || sidx < cols_top) ? 0 : 1;
    int col = (row == 0) ? sidx : (sidx - cols_top);
    int row_cols = (row == 0) ? cols_top : cols_bot;
    double col_gap = (cols_top > 8) ? 4.0 : ((cols_top > 5) ? 6.0 : 8.0);
    double row_gap = 14.0;
    double sw = (L->shelf_w - col_gap * (double)(cols_top - 1)) / (double)cols_top;
    if (sw > 96.0) sw = 96.0;
    if (sw < 18.0) sw = 18.0;
    double sh = (rows == 2) ? (L->shelf_h - row_gap) * 0.5 : L->shelf_h;
    double row_used = sw * (double)row_cols + col_gap * (double)(row_cols - 1);
    double start_x = L->shelf_x + (L->shelf_w - row_used) * 0.5;
    *out_x = start_x + (double)col * (sw + col_gap);
    *out_y = L->shelf_y + (double)row * (sh + row_gap);
    *out_w = sw;
    *out_h = sh;
}

static void shelf_center(const WsWarehouseCanvas *c, const WsLayout *L, int sidx,
                         double *out_x, double *out_y) {
    double sx, sy, sw, sh;
    shelf_rect(c, L, sidx, &sx, &sy, &sw, &sh);
    *out_x = sx + sw * 0.5;
    *out_y = sy + sh * 0.55;
}

static void draw_txt_fit_centered(cairo_t *cr, const char *text, double cx, double y,
                                  double max_w, double pref_size, double min_size,
                                  gboolean bold, gboolean mono,
                                  double r, double g, double b, double a) {
    cairo_text_extents_t ext;
    double sz = pref_size;
    cairo_select_font_face(cr, mono ? "Cascadia Code" : "Segoe UI", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, sz);
    cairo_text_extents(cr, text ? text : "", &ext);
    if (max_w > 4.0 && ext.width > max_w && ext.width > 1e-3) {
        sz = fmax(min_size, sz * (max_w / ext.width));
        cairo_set_font_size(cr, sz);
        cairo_text_extents(cr, text ? text : "", &ext);
    }
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_move_to(cr, cx - (ext.width * 0.5 + ext.x_bearing), y);
    cairo_show_text(cr, text ? text : "");
}

static void robot_home_pos(const WsWarehouseCanvas *c, const WsLayout *L, int ridx,
                           double *out_x, double *out_y) {
    int n = (c->robot_count > 0) ? c->robot_count : 1;
    double span = fmax(40.0, L->floor_x1 - L->floor_x0);
    if (n == 1) {
        *out_x = (L->floor_x0 + L->floor_x1) * 0.5;
    } else {
        *out_x = L->floor_x0 + span * ((double)ridx / (double)(n - 1));
    }
    *out_y = L->floor_y;
}

static void robot_state_color(WsRobotState st, double *r, double *g, double *b) {
    switch (st) {
        case WS_ROBOT_MOVING_TO_SHELF:  *r = 0.02; *g = 0.60; *b = 0.93; break; /* cyan */
        case WS_ROBOT_PICKING:          *r = 0.00; *g = 0.93; *b = 0.39; break; /* atlas green */
        case WS_ROBOT_PACKING:
        case WS_ROBOT_DELIVERING:       *r = 0.36; *g = 0.75; *b = 1.00; break; /* sky blue */
        case WS_ROBOT_WAITING_RESOURCE: *r = 1.00; *g = 0.75; *b = 0.06; break; /* amber */
        case WS_ROBOT_DEADLOCKED:       *r = 1.00; *g = 0.30; *b = 0.30; break; /* red */
        case WS_ROBOT_FAILED:           *r = 1.00; *g = 0.36; *b = 0.36; break; /* light red */
        default:                        *r = 0.56; *g = 0.65; *b = 0.69; break; /* muted slate */
    }
}

/* Draw articulated 2-segment robotic arm + animated pincer/claw hand! */
static void draw_robot_arm(cairo_t *cr,
                           double sx, double sy,
                           double tx, double ty,
                           double grip_open, /* 0=closed around crate, 1=wide open */
                           gboolean holding_crate,
                           gboolean sealing_beam,
                           double accent_r, double accent_g, double accent_b) {
    double dx = tx - sx;
    double dy = ty - sy;
    double dist = sqrt(dx * dx + dy * dy);
    double max_reach = 74.0;
    double min_reach = 14.0;
    if (dist < 1e-3) {
        dx = 0.0;
        dy = -1.0;
        dist = 1.0;
    }
    double clamped = clampd(dist, min_reach, max_reach);
    double ux = dx / dist;
    double uy = dy / dist;
    double ex_end = sx + ux * clamped;
    double ey_end = sy + uy * clamped;

    /* 2-bone analytical inverse kinematics for natural bent elbow */
    double l1 = 38.0;
    double l2 = 38.0;
    double cos_a = clampd((l1 * l1 + clamped * clamped - l2 * l2) / (2.0 * l1 * clamped), -1.0, 1.0);
    double sin_a = sqrt(fmax(0.0, 1.0 - cos_a * cos_a));
    /* Bend elbow cleanly outward */
    double px = -uy;
    double py = ux;
    if (ux < 0.0) {
        px = -px;
        py = -py;
    }
    double elbow_x = sx + (ux * cos_a + px * sin_a) * l1;
    double elbow_y = sy + (uy * cos_a + py * sin_a) * l1;

    /* Soft shadow arm */
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_source_rgba(cr, 0.0, 0.05, 0.08, 0.55);
    cairo_set_line_width(cr, 7.5);
    cairo_move_to(cr, sx, sy + 2.0);
    cairo_line_to(cr, elbow_x, elbow_y + 2.0);
    cairo_line_to(cr, ex_end, ey_end + 2.0);
    cairo_stroke(cr);

    /* Metallic upper arm segment */
    cairo_set_source_rgb(cr, 0.14, 0.30, 0.38);
    cairo_set_line_width(cr, 5.5);
    cairo_move_to(cr, sx, sy);
    cairo_line_to(cr, elbow_x, elbow_y);
    cairo_stroke(cr);

    /* Accent hydraulic stripe on upper arm */
    cairo_set_source_rgba(cr, accent_r, accent_g, accent_b, 0.80);
    cairo_set_line_width(cr, 1.8);
    cairo_move_to(cr, sx, sy);
    cairo_line_to(cr, elbow_x, elbow_y);
    cairo_stroke(cr);

    /* Forearm segment */
    cairo_set_source_rgb(cr, 0.18, 0.38, 0.47);
    cairo_set_line_width(cr, 4.5);
    cairo_move_to(cr, elbow_x, elbow_y);
    cairo_line_to(cr, ex_end, ey_end);
    cairo_stroke(cr);

    /* Shoulder & Elbow pivot joints */
    cairo_arc(cr, sx, sy, 4.8, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.07, 0.17, 0.22);
    cairo_fill(cr);
    cairo_arc(cr, sx, sy, 4.8, 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, accent_r, accent_g, accent_b, 0.9);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);

    cairo_arc(cr, elbow_x, elbow_y, 3.8, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.78, 0.86, 0.89);
    cairo_fill(cr);
    cairo_arc(cr, elbow_x, elbow_y, 1.8, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.04, 0.12, 0.17);
    cairo_fill(cr);

    /* Hand / Articulated Pincer Claw */
    double base_ang = atan2(ey_end - elbow_y, ex_end - elbow_x);
    double spread = 0.22 + grip_open * 0.42;
    double f1_len = 9.0;
    double f2_len = 7.0;

    for (int side = -1; side <= 1; side += 2) {
        double a1 = base_ang + (double)side * spread;
        double kx = ex_end + cos(a1) * f1_len;
        double ky = ey_end + sin(a1) * f1_len;
        double a2 = a1 - (double)side * 0.42;
        double tip_x = kx + cos(a2) * f2_len;
        double tip_y = ky + sin(a2) * f2_len;

        cairo_set_source_rgb(cr, 0.88, 0.94, 0.96);
        cairo_set_line_width(cr, 2.6);
        cairo_move_to(cr, ex_end, ey_end);
        cairo_line_to(cr, kx, ky);
        cairo_line_to(cr, tip_x, tip_y);
        cairo_stroke(cr);

        /* Rubberized gripper pad */
        cairo_arc(cr, tip_x, tip_y, 1.7, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, accent_r, accent_g, accent_b, 1.0);
        cairo_fill(cr);
    }

    /* Wrist cap */
    cairo_arc(cr, ex_end, ey_end, 3.0, 0.0, 2.0 * M_PI);
    cairo_set_source_rgb(cr, 0.10, 0.22, 0.28);
    cairo_fill(cr);
    cairo_arc(cr, ex_end, ey_end, 1.4, 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, accent_r, accent_g, accent_b, 0.95);
    cairo_fill(cr);

    /* Crate held tightly inside the claw hand! */
    if (holding_crate) {
        double hx = ex_end + cos(base_ang) * 11.0;
        double hy = ey_end + sin(base_ang) * 11.0;
        round_rect(cr, hx - 7.0, hy - 6.0, 14.0, 12.0, 2.2);
        cairo_set_source_rgb(cr, 0.86, 0.65, 0.28);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.00, 0.93, 0.39, 0.95);
        cairo_set_line_width(cr, 1.4);
        round_rect(cr, hx - 7.0, hy - 6.0, 14.0, 12.0, 2.2);
        cairo_stroke(cr);
        /* Packing tape stripe */
        cairo_set_source_rgba(cr, 1.0, 0.92, 0.72, 0.85);
        cairo_rectangle(cr, hx - 7.0, hy - 1.2, 14.0, 2.4);
        cairo_fill(cr);
    }

    /* Packing station sealing laser glow */
    if (sealing_beam) {
        double hx = ex_end + cos(base_ang) * 10.0;
        double hy = ey_end + sin(base_ang) * 10.0;
        cairo_set_source_rgba(cr, 0.36, 0.78, 1.0, 0.45);
        cairo_move_to(cr, ex_end, ey_end);
        cairo_line_to(cr, hx - 6.0, hy + 8.0);
        cairo_line_to(cr, hx + 6.0, hy + 8.0);
        cairo_close_path(cr);
        cairo_fill(cr);
    }
}

static void draw_robot_body(cairo_t *cr,
                            const WsWarehouseCanvas *c,
                            const WsLayout *L,
                            int ridx) {
    const WsRobotCache *rc = &c->robots[ridx];
    const WsRobotAnim *ra = &c->robot_anim[ridx];

    double x = ra->x;
    double y = ra->y;
    double ar, ag, ab;
    robot_state_color(rc->state, &ar, &ag, &ab);

    if (rc->state == WS_ROBOT_DEADLOCKED) {
        x += sin(c->anim_time * 38.0 + ridx) * 1.4;
    }

    double bob = (rc->state == WS_ROBOT_PICKING)
                     ? sin(ra->arm_phase * 2.0 * M_PI) * 1.6
                     : (rc->state == WS_ROBOT_IDLE ? sin(c->anim_time * 2.2 + ridx) * 0.9 : 0.0);
    y += bob;

    /* Ground shadow */
    cairo_save(cr);
    cairo_translate(cr, x, ra->y + 18.0);
    cairo_scale(cr, 1.0, 0.32);
    cairo_arc(cr, 0.0, 0.0, 24.0, 0.0, 2.0 * M_PI);
    cairo_set_source_rgba(cr, 0.0, 0.03, 0.05, 0.60);
    cairo_fill(cr);
    cairo_restore(cr);

    /* Determine articulated arm hand target (shelf crate / packing bay / resting) */
    double shoulder_x = x;
    double shoulder_y = y - 10.0;
    double hand_tx = x + 16.0;
    double hand_ty = y - 24.0;
    double grip_open = 0.35;
    gboolean holding_crate = FALSE;
    gboolean sealing_beam = FALSE;

    if (rc->state == WS_ROBOT_PICKING) {
        int sidx = find_shelf_vis_idx(c, rc->target_item_id);
        double sx = x, sy = L->shelf_y + L->shelf_h - 6.0;
        if (sidx >= 0) {
            double rx, ry, rw, rh;
            shelf_rect(c, L, sidx, &rx, &ry, &rw, &rh);
            sx = rx + rw * 0.5;
            sy = ry + rh - 6.0;
        }

        double cycle = fmod(ra->arm_phase, 1.0);
        if (cycle < 0.32) {
            /* Phase A: Reach UP toward shelf with open claw */
            double u = cycle / 0.32;
            u = 1.0 - (1.0 - u) * (1.0 - u);
            hand_tx = shoulder_x + (sx - shoulder_x) * (0.25 + 0.70 * u);
            hand_ty = (shoulder_y - 16.0) + (sy - (shoulder_y - 16.0)) * u;
            grip_open = 0.95;
        } else if (cycle < 0.50) {
            /* Phase B: Clamp fingers onto crate at shelf! */
            double u = (cycle - 0.32) / 0.18;
            hand_tx = sx;
            hand_ty = sy;
            grip_open = 0.95 * (1.0 - u);
            holding_crate = (u > 0.45);
        } else if (cycle < 0.84) {
            /* Phase C: Retract arm carrying crate down to robot tray */
            double u = (cycle - 0.50) / 0.34;
            u = u * u * (3.0 - 2.0 * u);
            double drop_x = x + 15.0;
            double drop_y = y - 8.0;
            hand_tx = sx + (drop_x - sx) * u;
            hand_ty = sy + (drop_y - sy) * u;
            grip_open = 0.0;
            holding_crate = TRUE;
        } else {
            /* Phase D: Release crate onto cargo tray & open claw */
            double u = (cycle - 0.84) / 0.16;
            hand_tx = x + 15.0;
            hand_ty = y - 8.0 - u * 14.0;
            grip_open = u;
        }
        /* Clamp visual reach comfortably inside joint envelope */
        double vx = hand_tx - shoulder_x;
        double vy = hand_ty - shoulder_y;
        double d = sqrt(vx * vx + vy * vy);
        if (d > 70.0) {
            hand_tx = shoulder_x + (vx / d) * 70.0;
            hand_ty = shoulder_y + (vy / d) * 70.0;
        }
    } else if (rc->state == WS_ROBOT_MOVING_TO_SHELF) {
        hand_tx = x + 18.0 * cos(c->anim_time * 3.0 + ridx);
        hand_ty = y - 34.0;
        grip_open = 0.65;
    } else if (rc->state == WS_ROBOT_PACKING || rc->state == WS_ROBOT_DELIVERING) {
        double sweep = sin(c->anim_time * 9.0 + ridx) * 8.0;
        hand_tx = x + 36.0;
        hand_ty = y - 16.0 + sweep;
        grip_open = 0.25;
        sealing_beam = TRUE;
    } else if (rc->state == WS_ROBOT_WAITING_RESOURCE) {
        hand_tx = x + sin(c->anim_time * 2.5 + ridx) * 8.0;
        hand_ty = y - 30.0;
        grip_open = 0.55;
    } else if (rc->state == WS_ROBOT_DEADLOCKED) {
        hand_tx = x + sin(c->anim_time * 18.0 + ridx) * 6.0;
        hand_ty = y - 32.0;
        grip_open = 1.0;
    }

    /* Draw active status halo beneath robot */
    if (rc->state != WS_ROBOT_IDLE) {
        double pulse = 0.55 + 0.45 * sin(c->anim_time * (rc->state == WS_ROBOT_DEADLOCKED ? 10.0 : 4.0) + ridx);
        cairo_arc(cr, x, y + 2.0, 26.0 + pulse * 4.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, ar, ag, ab, 0.10 + 0.12 * pulse);
        cairo_fill(cr);
        cairo_arc(cr, x, y + 2.0, 26.0 + pulse * 2.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, ar, ag, ab, 0.35 + 0.30 * pulse);
        cairo_set_line_width(cr, rc->state == WS_ROBOT_DEADLOCKED ? 2.0 : 1.1);
        cairo_stroke(cr);
    }

    /* Draw articulated arm BEHIND beacon/front rim */
    draw_robot_arm(cr, shoulder_x, shoulder_y, hand_tx, hand_ty,
                   grip_open, holding_crate, sealing_beam, ar, ag, ab);

    /* Tread Wheels */
    for (int side = -1; side <= 1; side += 2) {
        double wx = x + (double)side * 15.0;
        double wy = y + 13.0;
        round_rect(cr, wx - 6.0, wy - 4.0, 12.0, 8.0, 3.0);
        cairo_set_source_rgb(cr, 0.05, 0.10, 0.14);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.45, 0.60, 0.68, 0.55);
        double tread = fmod(ra->wheel_phase, 6.0);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, wx - 3.0 + tread * 0.4, wy - 3.0);
        cairo_line_to(cr, wx - 3.0 + tread * 0.4, wy + 3.0);
        cairo_stroke(cr);
    }

    /* Metallic Chassis Body */
    round_rect(cr, x - 20.0, y - 9.0, 40.0, 22.0, 6.0);
    cairo_pattern_t *grad = cairo_pattern_create_linear(x, y - 9.0, x, y + 13.0);
    cairo_pattern_add_color_stop_rgb(grad, 0.0, 0.11, 0.27, 0.36);
    cairo_pattern_add_color_stop_rgb(grad, 1.0, 0.04, 0.13, 0.19);
    cairo_set_source(cr, grad);
    cairo_fill(cr);
    cairo_pattern_destroy(grad);

    round_rect(cr, x - 20.0, y - 9.0, 40.0, 22.0, 6.0);
    cairo_set_source_rgba(cr, ar, ag, ab, rc->state == WS_ROBOT_IDLE ? 0.45 : 0.92);
    cairo_set_line_width(cr, rc->state == WS_ROBOT_DEADLOCKED ? 2.2 : 1.5);
    cairo_stroke(cr);

    /* Cargo Bay Crates stacked on robot front tray */
    int crate_vis = (rc->current_order_id > 0) ? (int)clampd(ceil(rc->progress_pct / 34.0), 0.0, 3.0) : 0;
    for (int k = 0; k < crate_vis; k++) {
        double cx = x + 13.0 - (double)k * 2.0;
        double cy = y - 13.0 - (double)k * 5.0;
        round_rect(cr, cx - 5.0, cy - 2.5, 10.0, 5.0, 1.2);
        cairo_set_source_rgb(cr, 0.85, 0.62, 0.25);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.35);
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
    }

    /* Dome Beacon */
    cairo_arc(cr, x - 8.0, y - 11.0, 5.0, M_PI, 2.0 * M_PI);
    cairo_set_source_rgba(cr, ar, ag, ab, 0.95);
    cairo_fill(cr);
    if (rc->state != WS_ROBOT_IDLE) {
        cairo_arc(cr, x - 8.0, y - 12.0, 8.5, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, ar, ag, ab, 0.18 + 0.14 * sin(c->anim_time * 8.0));
        cairo_fill(cr);
    }

    /* Robot ID plate */
    char rid_txt[16];
    snprintf(rid_txt, sizeof(rid_txt), "R%d", rc->id);
    /* Stagger vertical offset per robot to avoid label overlap */
    double rid_lbl_y = (ridx % 2 == 0) ? (y + 6.0) : (y + 12.0);
    draw_mono(cr, rid_txt, x - 11.0, rid_lbl_y, 10.5, TRUE, 0.97, 0.99, 0.98, 1.0);

    /* Mini progress bar embedded on robot footer */
    if (rc->current_order_id > 0) {
        double bw = c->expanded ? 54.0 : 34.0;
        round_rect(cr, x - bw * 0.5, y + 20.0, bw, 4.5, 2.2);
        cairo_set_source_rgba(cr, 0.0, 0.06, 0.09, 0.9);
        cairo_fill(cr);
        double fw = bw * clampd(rc->progress_pct / 100.0, 0.0, 1.0);
        if (fw > 1.0) {
            round_rect(cr, x - bw * 0.5, y + 20.0, fw, 4.5, 2.2);
            cairo_set_source_rgba(cr, ar, ag, ab, 1.0);
            cairo_fill(cr);
        }
        char otag[48];
        if (c->expanded && rc->current_item[0]) {
            snprintf(otag, sizeof(otag), "O#%d %.0f%% \xC2\xB7 %.10s", rc->current_order_id,
                     rc->progress_pct, rc->current_item);
        } else {
            snprintf(otag, sizeof(otag), "O#%d %.0f%%", rc->current_order_id, rc->progress_pct);
        }
        /* Stagger adjacent active labels vertically & fit width to avoid overlap */
        double lbl_y = (ridx % 2 == 0) ? (y + 31.0) : (y + 39.5);
        double max_lbl_y = (c->expanded ? (L->floor_y + 42.0) : (L->floor_y + 39.5));
        if (lbl_y > max_lbl_y) lbl_y = max_lbl_y;
        double lbl_max_w = c->expanded ? 64.0 : 46.0;
        draw_txt_fit_centered(cr, otag, x, lbl_y, lbl_max_w,
                              c->expanded ? 9.4 : 8.6, 6.2, TRUE, FALSE, ar, ag, ab, 0.98);
        if (c->expanded) {
            draw_txt_centered(cr, waresync_robot_state_to_str(rc->state),
                              x, lbl_y + 11.0, 8.2, TRUE, ar, ag, ab, 0.92);
            if (rc->held_summary[0] != '\0') {
                char hb[64];
                snprintf(hb, sizeof(hb), (rc->held_count == 1) ? "Box: %s" : "Locks: %s",
                         rc->held_summary);
                draw_txt_centered(cr, hb, x, lbl_y + 21.0, 7.6, FALSE, 0.0, 0.93, 0.39, 0.92);
            } else if (rc->waiting_item_name[0] != '\0') {
                char wb[WS_MAX_NAME_LEN + 16];
                snprintf(wb, sizeof(wb), "Wait: %s", rc->waiting_item_name);
                draw_txt_centered(cr, wb, x, lbl_y + 21.0, 7.6, FALSE, 1.0, 0.78, 0.14, 0.95);
            }
        }
    } else {
        draw_txt_centered(cr, "IDLE", x, y + 32.0, c->expanded ? 9.2 : 8.5,
                          FALSE, 0.56, 0.65, 0.69, 0.78);
    }

    /* Brief failure X flash */
    if (rc->state == WS_ROBOT_FAILED) {
        cairo_set_source_rgb(cr, 1.0, 0.30, 0.30);
        cairo_set_line_width(cr, 3.0);
        cairo_move_to(cr, x - 8.0, y - 22.0);
        cairo_line_to(cr, x + 8.0, y - 6.0);
        cairo_move_to(cr, x + 8.0, y - 22.0);
        cairo_line_to(cr, x - 8.0, y - 6.0);
        cairo_stroke(cr);
    }
}
static void draw_shelves(cairo_t *cr, const WsWarehouseCanvas *c, const WsLayout *L) {
    if (c->shelf_count == 0) {
        round_rect(cr, L->shelf_x, L->shelf_y, L->shelf_w, L->shelf_h, 8.0);
        cairo_set_source_rgba(cr, 0.04, 0.14, 0.19, 0.6);
        cairo_fill(cr);
        draw_txt_centered(cr, "Add inventory items in Settings",
                          L->shelf_x + L->shelf_w * 0.5, L->shelf_y + L->shelf_h * 0.55,
                          11.0, FALSE, 0.56, 0.65, 0.69, 0.8);
        return;
    }

    int n = c->shelf_count;
    for (int i = 0; i < n; i++) {
        const WsShelfVis *sv = &c->shelves[i];
        double sx, sy, sw, sh;
        shelf_rect(c, L, i, &sx, &sy, &sw, &sh);
        gboolean locked = (sv->lock_holder_robot_id > 0);
        gboolean has_turn = (sv->turn_order_id > 0);
        gboolean low = (sv->available_qty <= sv->low_thresh + 1e-9);

        /* Deadlock / Turn / Lock outer halo */
        if (sv->in_deadlock_cycle) {
            double p = 0.5 + 0.5 * sin(c->anim_time * 12.0);
            round_rect(cr, sx - 3.0, sy - 3.0, sw + 6.0, sh + 6.0, 10.0);
            cairo_set_source_rgba(cr, 1.0, 0.25, 0.25, 0.22 + 0.25 * p);
            cairo_fill(cr);
        } else if (has_turn) {
            double p = 0.5 + 0.5 * sin(c->anim_time * 7.0);
            round_rect(cr, sx - 2.5, sy - 2.5, sw + 5.0, sh + 5.0, 9.0);
            cairo_set_source_rgba(cr, 0.02, 0.60, 0.93, 0.20 + 0.22 * p);
            cairo_fill(cr);
        } else if (locked || sv->flash > 0.02) {
            round_rect(cr, sx - 2.0, sy - 2.0, sw + 4.0, sh + 4.0, 9.0);
            cairo_set_source_rgba(cr, 0.0, 0.93, 0.39, 0.14 + sv->flash * 0.35);
            cairo_fill(cr);
        }

        /* Rack card body */
        round_rect(cr, sx, sy, sw, sh, 7.0);
        cairo_set_source_rgb(cr, 0.05, 0.17, 0.23);
        cairo_fill(cr);
        round_rect(cr, sx, sy, sw, sh, 7.0);
        if (sv->in_deadlock_cycle) {
            cairo_set_source_rgb(cr, 1.0, 0.30, 0.30);
            cairo_set_line_width(cr, 2.0);
        } else if (has_turn) {
            cairo_set_source_rgb(cr, 0.36, 0.78, 1.0);
            cairo_set_line_width(cr, 1.6);
        } else if (locked) {
            cairo_set_source_rgb(cr, 0.0, 0.93, 0.39);
            cairo_set_line_width(cr, 1.6);
        } else {
            cairo_set_source_rgb(cr, 0.14, 0.28, 0.35);
            cairo_set_line_width(cr, 1.0);
        }
        cairo_stroke(cr);

        /* Inner shelf planks & stacked crates (shifted down for 2-line header) */
        double inner_x = sx + 5.0;
        double inner_w = fmax(8.0, sw - 10.0);
        double rack_top = sy + 24.0;
        double rack_bot = sy + sh - 16.0;
        double rack_h = fmax(14.0, rack_bot - rack_top);
        int rows = 2;
        int cols = (int)clampd(floor(inner_w / 14.0), 2.0, 5.0);
        double max_crates = (double)(rows * cols);
        double frac = (sv->total_qty > 1e-6) ? clampd(sv->available_qty / sv->total_qty, 0.0, 1.0) : 0.0;
        double rfrac = (sv->total_qty > 1e-6) ? clampd(sv->reserved_qty / sv->total_qty, 0.0, 1.0) : 0.0;
        int avail_crates = (int)ceil(frac * max_crates - 1e-6);
        int res_crates = (int)ceil(rfrac * max_crates - 1e-6);
        if (avail_crates + res_crates > rows * cols) {
            res_crates = rows * cols - avail_crates;
        }

        for (int r = 0; r < rows; r++) {
            double py = rack_bot - (double)r * (rack_h * 0.5);
            cairo_set_source_rgba(cr, 0.20, 0.35, 0.42, 0.65);
            cairo_set_line_width(cr, 1.5);
            cairo_move_to(cr, inner_x, py);
            cairo_line_to(cr, inner_x + inner_w, py);
            cairo_stroke(cr);

            double cw = (inner_w - (double)(cols - 1) * 3.0) / (double)cols;
            double ch = rack_h * 0.36;
            for (int col = 0; col < cols; col++) {
                int idx = r * cols + col;
                double cx = inner_x + (double)col * (cw + 3.0);
                double cy = py - ch - 1.5;
                if (idx < avail_crates) {
                    round_rect(cr, cx, cy, cw, ch, 1.5);
                    if (low) cairo_set_source_rgb(cr, 1.0, 0.75, 0.06);
                    else cairo_set_source_rgb(cr, 0.0, 0.85, 0.36);
                    cairo_fill(cr);
                } else if (idx < avail_crates + res_crates) {
                    round_rect(cr, cx, cy, cw, ch, 1.5);
                    cairo_set_source_rgb(cr, 0.98, 0.57, 0.24);
                    cairo_fill(cr);
                } else {
                    round_rect(cr, cx, cy, cw, ch, 1.5);
                    cairo_set_source_rgba(cr, 0.0, 0.07, 0.11, 0.55);
                    cairo_fill(cr);
                }
            }
        }

        /* Item Name (2 lines inside rack header, scaled to fit without clipping) */
        char line1[WS_MAX_NAME_LEN] = {0};
        char line2[WS_MAX_NAME_LEN] = {0};
        const char *sp = strchr(sv->name, ' ');
        double font_sz = c->expanded ? 9.0 : 8.2;
        double text_max_w = fmax(12.0, sw - 6.0);

        if (sp && sp > sv->name && *(sp + 1) != '\0') {
            size_t l1_len = (size_t)(sp - sv->name);
            if (l1_len >= sizeof(line1)) l1_len = sizeof(line1) - 1;
            memcpy(line1, sv->name, l1_len);
            line1[l1_len] = '\0';
            snprintf(line2, sizeof(line2), "%s", sp + 1);

            draw_txt_fit_centered(cr, line1, sx + sw * 0.5, sy + 9.5,
                                  text_max_w, font_sz, 5.8, TRUE, FALSE,
                                  0.96, 0.98, 0.98, 1.0);
            draw_txt_fit_centered(cr, line2, sx + sw * 0.5, sy + 18.5,
                                  text_max_w, font_sz, 5.8, TRUE, FALSE,
                                  0.96, 0.98, 0.98, 1.0);
        } else {
            snprintf(line1, sizeof(line1), "%s", sv->name);
            draw_txt_fit_centered(cr, line1, sx + sw * 0.5, sy + 14.0,
                                  text_max_w, font_sz, 5.8, TRUE, FALSE,
                                  0.96, 0.98, 0.98, 1.0);
        }

        /* Available qty footer (centered and scaled so counts like 334/334 never clip) */
        char qbuf[40];
        if (c->expanded) {
            snprintf(qbuf, sizeof(qbuf), "%.0f/%.0f %s", sv->available_qty, sv->total_qty, sv->unit);
        } else {
            snprintf(qbuf, sizeof(qbuf), "%.0f/%.0f", sv->available_qty, sv->total_qty);
        }
        draw_txt_fit_centered(cr, qbuf, sx + sw * 0.5, sy + sh - 4.5,
                              text_max_w, 8.6, 5.8, FALSE, TRUE,
                              low ? 1.0 : 0.75, low ? 0.75 : 0.84, low ? 0.06 : 0.87, 0.95);

        /* Lock Holder / Turn Token / Waiter Pips */
        if (locked) {
            char lb[16];
            snprintf(lb, sizeof(lb), "R%d", sv->lock_holder_robot_id);
            round_rect(cr, sx + sw - 26.0, sy - 8.0, 24.0, 14.0, 7.0);
            cairo_set_source_rgb(cr, sv->in_deadlock_cycle ? 1.0 : 0.0,
                                 sv->in_deadlock_cycle ? 0.28 : 0.93,
                                 sv->in_deadlock_cycle ? 0.28 : 0.39);
            cairo_fill(cr);
            draw_mono(cr, lb, sx + sw - 20.5, sy + 2.0, 8.5, TRUE, 0.0, 0.10, 0.14, 1.0);
        } else if (has_turn) {
            char tb[20];
            snprintf(tb, sizeof(tb), "T#%d", sv->turn_order_id);
            round_rect(cr, sx + sw - 34.0, sy - 8.0, 32.0, 14.0, 7.0);
            cairo_set_source_rgb(cr, 0.02, 0.60, 0.93);
            cairo_fill(cr);
            draw_mono(cr, tb, sx + sw - 29.0, sy + 2.0, 8.2, TRUE, 1.0, 1.0, 1.0, 1.0);
        }
        if (sv->queued_waiter_count > 0) {
            char wb[16];
            snprintf(wb, sizeof(wb), "+%dW", sv->queued_waiter_count);
            round_rect(cr, sx + 2.0, sy - 8.0, 26.0, 14.0, 7.0);
            cairo_set_source_rgb(cr, 1.0, 0.75, 0.06);
            cairo_fill(cr);
            draw_mono(cr, wb, sx + 6.0, sy + 2.0, 8.2, TRUE, 0.0, 0.10, 0.14, 1.0);
        }
    }
}

static void draw_side_docks(cairo_t *cr, const WsWarehouseCanvas *c, const WsLayout *L) {
    /* LEFT TOP: READY CHUTE */
    round_rect(cr, L->ready_x, L->ready_y, L->ready_w, L->ready_h, 9.0);
    cairo_set_source_rgb(cr, 0.04, 0.14, 0.19);
    cairo_fill(cr);
    round_rect(cr, L->ready_x, L->ready_y, L->ready_w, L->ready_h, 9.0);
    cairo_set_source_rgba(cr, 0.0, 0.93, 0.39, 0.40);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    char rhdr[32];
    snprintf(rhdr, sizeof(rhdr), "READY (%d)", c->ready_total);
    draw_txt(cr, rhdr, L->ready_x + 8.0, L->ready_y + 15.0, 9.5, TRUE, 0.0, 0.93, 0.39, 0.95);

    if (c->ready_vis_count == 0) {
        draw_txt_centered(cr, "Empty", L->ready_x + L->ready_w * 0.5,
                          L->ready_y + L->ready_h * 0.56, 10.0, FALSE, 0.56, 0.65, 0.69, 0.65);
    } else {
        double ry = L->ready_y + 24.0;
        double row_h = c->expanded ? 19.0 : 20.0;
        double row_step = c->expanded ? 22.0 : 24.0;
        for (int i = 0; i < c->ready_vis_count && ry + row_h < L->ready_y + L->ready_h - 4.0; i++) {
            const WsMiniOrder *mo = &c->ready_vis[i];
            round_rect(cr, L->ready_x + 7.0, ry, L->ready_w - 14.0, row_h, 5.0);
            if (mo->has_turn) {
                cairo_set_source_rgba(cr, 0.02, 0.60, 0.93, 0.25);
            } else if (i == 0) {
                cairo_set_source_rgba(cr, 0.0, 0.93, 0.39, 0.16);
            } else {
                cairo_set_source_rgb(cr, 0.06, 0.20, 0.26);
            }
            cairo_fill(cr);
            round_rect(cr, L->ready_x + 7.0, ry, L->ready_w - 14.0, row_h, 5.0);
            cairo_set_source_rgba(cr,
                                  mo->has_turn ? 0.36 : 0.0,
                                  mo->has_turn ? 0.78 : 0.93,
                                  mo->has_turn ? 1.0 : 0.39,
                                  (i == 0 || mo->has_turn) ? 0.75 : 0.25);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            char lbl[72];
            if (mo->has_turn) {
                snprintf(lbl, sizeof(lbl), "O#%d TURN", mo->id);
            } else if (c->active_algo == WS_ALGO_PRIORITY && mo->aging_boost > 0) {
                snprintf(lbl, sizeof(lbl), "O#%d P%d+%d", mo->id, mo->prio, mo->aging_boost);
            } else if (c->expanded && mo->item_summary[0]) {
                if (c->active_algo == WS_ALGO_PRIORITY) {
                    snprintf(lbl, sizeof(lbl), "O#%d P%d %.9s", mo->id, mo->prio, mo->item_summary);
                } else {
                    snprintf(lbl, sizeof(lbl), "O#%d %.12s", mo->id, mo->item_summary);
                }
            } else if (c->active_algo == WS_ALGO_PRIORITY) {
                snprintf(lbl, sizeof(lbl), "O#%d  P%d%s", mo->id, mo->prio,
                         mo->saved_pcb ? " *" : "");
            } else {
                snprintf(lbl, sizeof(lbl), "O#%d%s", mo->id,
                         mo->saved_pcb ? " *" : "");
            }
            draw_mono(cr, lbl, L->ready_x + 12.0, ry + 13.0, c->expanded ? 8.4 : 9.0, TRUE,
                      mo->has_turn ? 0.55 : 0.94, mo->has_turn ? 0.86 : 0.98, 1.0, 0.96);
            ry += row_step;
        }
    }

    /* LEFT BOTTOM: WAITING / BLOCKED (FIFO Mutex Signal Queue) */
    round_rect(cr, L->wait_x, L->wait_y, L->wait_w, L->wait_h, 9.0);
    cairo_set_source_rgb(cr, 0.07, 0.14, 0.17);
    cairo_fill(cr);
    round_rect(cr, L->wait_x, L->wait_y, L->wait_w, L->wait_h, 9.0);
    cairo_set_source_rgba(cr, 1.0, 0.75, 0.06, c->wait_total > 0 ? 0.75 : 0.32);
    cairo_set_line_width(cr, c->wait_total > 0 ? 1.6 : 1.0);
    cairo_stroke(cr);

    char whdr[32];
    snprintf(whdr, sizeof(whdr), "WAITING (%d)", c->wait_total);
    draw_txt(cr, whdr, L->wait_x + 8.0, L->wait_y + 15.0, 9.5, TRUE, 1.0, 0.75, 0.06, 0.95);

    if (c->wait_vis_count == 0) {
        draw_txt_centered(cr, "No parked orders", L->wait_x + L->wait_w * 0.5,
                          L->wait_y + L->wait_h * 0.58, 9.0, FALSE, 0.56, 0.65, 0.69, 0.62);
    } else {
        double wy = L->wait_y + 23.0;
        for (int i = 0; i < c->wait_vis_count && wy + 19.0 < L->wait_y + L->wait_h - 3.0; i++) {
            const WsMiniOrder *mo = &c->wait_vis[i];
            round_rect(cr, L->wait_x + 7.0, wy, L->wait_w - 14.0, 19.0, 5.0);
            cairo_set_source_rgba(cr, 1.0, 0.75, 0.06, 0.14);
            cairo_fill(cr);
            char lbl[40];
            snprintf(lbl, sizeof(lbl), "#%d O#%d %.6s", mo->wait_pos > 0 ? mo->wait_pos : i + 1,
                     mo->id, mo->waiting_item);
            draw_mono(cr, lbl, L->wait_x + 12.0, wy + 13.0, 8.6, TRUE, 1.0, 0.84, 0.35, 0.95);
            wy += 22.0;
        }
    }

    /* RIGHT: PACKING STATION (Counting Semaphore Bay) */
    round_rect(cr, L->pack_x, L->pack_y, L->pack_w, L->pack_h, 9.0);
    cairo_set_source_rgb(cr, 0.04, 0.14, 0.21);
    cairo_fill(cr);
    round_rect(cr, L->pack_x, L->pack_y, L->pack_w, L->pack_h, 9.0);
    cairo_set_source_rgba(cr, 0.36, 0.75, 1.0, c->packing_used > 0 ? 0.78 : 0.36);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);

    char phdr[32];
    snprintf(phdr, sizeof(phdr), "PACK SEM %d/%d", c->packing_used,
             c->packing_cap > 0 ? c->packing_cap : 2);
    draw_txt_centered(cr, phdr, L->pack_x + L->pack_w * 0.5, L->pack_y + 16.0,
                      9.2, TRUE, 0.48, 0.82, 1.0, 0.95);

    int stalls = (c->packing_cap > 0 && c->packing_cap <= 6)
                     ? c->packing_cap
                     : (c->packing_cap > 6 ? 6 : 2);
    double avail_h = L->pack_h - 40.0;
    double sg = 10.0;
    double stall_h = (avail_h - sg * (double)(stalls - 1)) / (double)stalls;
    if (stall_h > 64.0) stall_h = 64.0;
    double sy = L->pack_y + 28.0;

    for (int s = 0; s < stalls; s++) {
        gboolean busy = (s < c->packing_used);
        round_rect(cr, L->pack_x + 9.0, sy, L->pack_w - 18.0, stall_h, 6.0);
        cairo_set_source_rgba(cr, busy ? 0.04 : 0.02, busy ? 0.30 : 0.10, busy ? 0.44 : 0.15, 0.85);
        cairo_fill(cr);
        round_rect(cr, L->pack_x + 9.0, sy, L->pack_w - 18.0, stall_h, 6.0);
        cairo_set_source_rgba(cr, 0.36, 0.75, 1.0, busy ? 0.90 : 0.25);
        cairo_set_line_width(cr, busy ? 1.6 : 1.0);
        cairo_stroke(cr);

        /* Conveyor rollers moving gently while running */
        double roll_off = fmod(c->anim_time * (busy ? 28.0 : 8.0), 12.0);
        cairo_set_source_rgba(cr, 0.55, 0.78, 0.90, busy ? 0.55 : 0.20);
        cairo_set_line_width(cr, 1.4);
        for (double rx = L->pack_x + 14.0 + roll_off; rx < L->pack_x + L->pack_w - 14.0; rx += 12.0) {
            cairo_move_to(cr, rx, sy + stall_h - 9.0);
            cairo_line_to(cr, rx, sy + stall_h - 4.0);
            cairo_stroke(cr);
        }

        if (busy) {
            /* Sealed package box + animated tape sheen */
            double bx = L->pack_x + L->pack_w * 0.5 - 12.0;
            double by = sy + stall_h * 0.5 - 11.0;
            round_rect(cr, bx, by, 24.0, 18.0, 2.5);
            cairo_set_source_rgb(cr, 0.85, 0.64, 0.28);
            cairo_fill(cr);
            cairo_set_source_rgba(cr, 0.36, 0.82, 1.0, 0.95);
            cairo_rectangle(cr, bx, by + 7.5, 24.0, 3.0);
            cairo_fill(cr);
        } else {
            draw_txt_centered(cr, "FREE", L->pack_x + L->pack_w * 0.5, sy + stall_h * 0.5,
                              8.5, FALSE, 0.56, 0.65, 0.69, 0.55);
        }
        sy += stall_h + sg;
    }

    if (c->packing_waiters > 0) {
        char pwt[24];
        snprintf(pwt, sizeof(pwt), "+%d waiting", c->packing_waiters);
        draw_txt_centered(cr, pwt, L->pack_x + L->pack_w * 0.5,
                          L->pack_y + L->pack_h - 8.0, 8.6, TRUE, 1.0, 0.75, 0.06, 0.95);
    }
}

static void draw_pathway_corridor(cairo_t *cr, const WsWarehouseCanvas *c, const WsLayout *L) {
    /* Dashed horizontal corridor markings */
    double dash[] = { 8.0, 8.0 };
    cairo_set_dash(cr, dash, 2, -fmod(c->anim_time * 22.0, 16.0));
    cairo_set_source_rgba(cr, 0.0, 0.93, 0.39, 0.18);
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, L->shelf_x, L->path_y);
    cairo_line_to(cr, L->shelf_x + L->shelf_w, L->path_y);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0.0);

    /* Centered Pathway Semaphore slot pill */
    int cap = (c->pathway_cap > 0) ? c->pathway_cap : 2;
    int shown_slots = (cap > 6) ? 6 : cap;
    double pill_w = 132.0 + (double)shown_slots * 11.0;
    double px = L->shelf_x + (L->shelf_w - pill_w) * 0.5;
    double py = L->path_y - 10.0;

    round_rect(cr, px, py, pill_w, 19.0, 9.5);
    cairo_set_source_rgb(cr, 0.02, 0.10, 0.15);
    cairo_fill(cr);
    round_rect(cr, px, py, pill_w, 19.0, 9.5);
    cairo_set_source_rgba(cr, 0.02, 0.60, 0.93, 0.55);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    char lbl[32];
    snprintf(lbl, sizeof(lbl), "PATHWAY SEM %d/%d", c->pathway_used, cap);
    draw_mono(cr, lbl, px + 9.0, py + 12.8, 8.2, TRUE, 0.55, 0.85, 1.0, 0.95);

    double dot_x = px + pill_w - (double)shown_slots * 10.5 - 6.0;
    for (int s = 0; s < shown_slots; s++) {
        gboolean occ = (s < c->pathway_used);
        cairo_arc(cr, dot_x + (double)s * 10.5, py + 9.5, 3.3, 0.0, 2.0 * M_PI);
        if (occ) cairo_set_source_rgb(cr, 0.0, 0.93, 0.39);
        else cairo_set_source_rgba(cr, 0.25, 0.42, 0.50, 0.60);
        cairo_fill(cr);
    }
}

/* Draw glowing red animated Wait-For Graph cycle arrows during Deadlock */
static void draw_wfg_arrows(cairo_t *cr, const WsWarehouseCanvas *c, const WsLayout *L) {
    double dash[] = { 6.0, 4.0 };
    cairo_set_dash(cr, dash, 2, -fmod(c->anim_time * 40.0, 10.0));
    cairo_set_line_width(cr, 2.2);

    for (int i = 0; i < c->robot_count; i++) {
        const WsRobotCache *rc = &c->robots[i];
        if (!rc->in_deadlock_cycle && rc->state != WS_ROBOT_WAITING_RESOURCE) continue;
        int sidx = find_shelf_vis_idx(c, rc->waiting_item_id);
        if (sidx < 0) continue;

        double srx, sry, srw, srh;
        shelf_rect(c, L, sidx, &srx, &sry, &srw, &srh);
        double x0 = c->robot_anim[i].x;
        double y0 = c->robot_anim[i].y - 14.0;
        double x1 = srx + srw * 0.5;
        double y1 = sry + srh + 2.0;

        cairo_set_source_rgba(cr,
                              rc->in_deadlock_cycle ? 1.0 : 1.0,
                              rc->in_deadlock_cycle ? 0.28 : 0.75,
                              rc->in_deadlock_cycle ? 0.28 : 0.06,
                              0.88);
        cairo_move_to(cr, x0, y0);
        cairo_line_to(cr, x1, y1);
        cairo_stroke(cr);

        /* Arrowhead */
        double ang = atan2(y1 - y0, x1 - x0);
        cairo_set_dash(cr, NULL, 0, 0.0);
        cairo_move_to(cr, x1, y1);
        cairo_line_to(cr, x1 - cos(ang - 0.45) * 9.0, y1 - sin(ang - 0.45) * 9.0);
        cairo_line_to(cr, x1 - cos(ang + 0.45) * 9.0, y1 - sin(ang + 0.45) * 9.0);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_set_dash(cr, dash, 2, -fmod(c->anim_time * 40.0, 10.0));
    }
    cairo_set_dash(cr, NULL, 0, 0.0);
}

static void draw_arcs_particles_tags(cairo_t *cr, const WsWarehouseCanvas *c) {
    /* Flying order transfer arcs & expanding signal rings */
    for (int i = 0; i < MAX_FLYING_ARCS; i++) {
        const WsFlyingArc *a = &c->arcs[i];
        if (!a->active) continue;
        double u = clampd(a->t, 0.0, 1.0);
        double alpha = 1.0 - u;

        if (a->is_wave) {
            double rad = 10.0 + u * 54.0;
            cairo_arc(cr, a->x0, a->y0, rad, 0.0, 2.0 * M_PI);
            cairo_set_source_rgba(cr, a->r, a->g, a->b, alpha * 0.78);
            cairo_set_line_width(cr, 2.6 * (1.0 - u * 0.6));
            cairo_stroke(cr);
            continue;
        }

        /* Faint trajectory curve */
        cairo_move_to(cr, a->x0, a->y0);
        cairo_curve_to(cr, a->cx, a->cy, a->cx, a->cy, a->x1, a->y1);
        cairo_set_source_rgba(cr, a->r, a->g, a->b, alpha * 0.35);
        cairo_set_line_width(cr, 1.6);
        cairo_stroke(cr);

        /* Flying glowing order packet */
        double iu = 1.0 - u;
        double px = iu * iu * a->x0 + 2.0 * iu * u * a->cx + u * u * a->x1;
        double py = iu * iu * a->y0 + 2.0 * iu * u * a->cy + u * u * a->y1;

        cairo_arc(cr, px, py, 10.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, a->r, a->g, a->b, alpha * 0.28);
        cairo_fill(cr);

        round_rect(cr, px - 18.0, py - 8.0, 36.0, 16.0, 8.0);
        cairo_set_source_rgba(cr, a->r, a->g, a->b, 0.92 * alpha + 0.08);
        cairo_fill(cr);
        draw_mono(cr, a->label, px - 14.0, py + 3.0, 8.0, TRUE, 0.0, 0.08, 0.12, 1.0);
    }

    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; i++) {
        const WsParticle *p = &c->particles[i];
        if (!p->active) continue;
        cairo_arc(cr, p->x, p->y, p->size * p->life + 0.4, 0.0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, p->r, p->g, p->b, p->life * 0.92);
        cairo_fill(cr);
    }

    /* Floating labels (+1, DEFER!, SIGNAL!, PCB SAVED) */
    for (int i = 0; i < MAX_FLOATING_TAGS; i++) {
        const WsFloatTag *t = &c->tags[i];
        if (!t->active) continue;
        draw_txt_centered(cr, t->text, t->x, t->y, 9.2, TRUE, t->r, t->g, t->b, t->life);
    }
}

static void draw_legend(cairo_t *cr, double w, double h) {
    double lx = w - 348.0;
    if (lx < 12.0) lx = 12.0;
    double ly = h - 10.0;
    const struct { const char *t; double r, g, b; } items[] = {
        { "Pick",     0.00, 0.93, 0.39 },
        { "Lock/Sig", 0.02, 0.60, 0.93 },
        { "Defer",    1.00, 0.75, 0.06 },
        { "Pack",     0.36, 0.75, 1.00 },
        { "Deadlock", 1.00, 0.30, 0.30 }
    };
    double x = lx;
    for (int i = 0; i < 5; i++) {
        cairo_arc(cr, x + 3.5, ly - 3.0, 3.0, 0.0, 2.0 * M_PI);
        cairo_set_source_rgb(cr, items[i].r, items[i].g, items[i].b);
        cairo_fill(cr);
        draw_txt(cr, items[i].t, x + 9.5, ly, 8.8, FALSE, 0.70, 0.80, 0.84, 0.85);
        x += 66.0;
    }
}

static void on_draw(GtkDrawingArea *area, cairo_t *cr,
                    int width, int height, gpointer user_data) {
    WsWarehouseCanvas *c = (WsWarehouseCanvas *)user_data;
    double raw_w = (double)width;
    double raw_h = (double)height;
    (void)area;

    c->last_w = raw_w;
    c->last_h = raw_h;

    double scale = 1.0, w = raw_w, h = raw_h;
    compute_viewport(c, raw_w, raw_h, &scale, &w, &h);

    cairo_save(cr);
    cairo_scale(cr, scale, scale);

    /* Background gradient */
    cairo_pattern_t *bg = cairo_pattern_create_linear(0, 0, 0, h);
    cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.00, 0.08, 0.12);
    cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.01, 0.11, 0.16);
    cairo_set_source(cr, bg);
    round_rect(cr, 0.0, 0.0, w, h, c->expanded ? 6.0 : 10.0);
    cairo_fill(cr);
    cairo_pattern_destroy(bg);

    /* Subtle dot-grid matrix */
    cairo_set_source_rgba(cr, 0.15, 0.30, 0.37, 0.32);
    for (double gx = 18.0; gx < w - 10.0; gx += 24.0) {
        for (double gy = 18.0; gy < h - 10.0; gy += 24.0) {
            cairo_rectangle(cr, gx, gy, 1.5, 1.5);
        }
    }
    cairo_fill(cr);

    /* Outer border (turns red pulse on deadlock) */
    round_rect(cr, 0.75, 0.75, w - 1.5, h - 1.5, c->expanded ? 6.0 : 10.0);
    if (c->deadlock_detected) {
        double p = 0.5 + 0.5 * sin(c->anim_time * 9.0);
        cairo_set_source_rgba(cr, 1.0, 0.25, 0.25, 0.55 + 0.45 * p);
        cairo_set_line_width(cr, 2.0);
    } else {
        cairo_set_source_rgba(cr, 0.14, 0.28, 0.36, 0.90);
        cairo_set_line_width(cr, 1.2);
    }
    cairo_stroke(cr);

    if (!c->has_data) {
        draw_txt_centered(cr, "Waiting for simulation snapshot...", w * 0.5, h * 0.5,
                          12.0, FALSE, 0.56, 0.65, 0.69, 0.8);
        cairo_restore(cr);
        return;
    }

    WsLayout L;
    compute_layout(w, h, &L);

    /* Top arena caption */
    char cap_txt[96];
    snprintf(cap_txt, sizeof(cap_txt), "LIVE WAREHOUSE FLOOR  \xC2\xB7  %s  \xC2\xB7  %s",
             waresync_algo_to_str(c->active_algo),
             c->paused ? "PAUSED" : (c->deadlock_halted ? "DEADLOCK HALTED" :
                 (c->prevent_deadlock ? "1 BOX LOCK MAX + DEFER" : "WFG DEMO MODE")));
    draw_txt(cr, cap_txt, 14.0, 20.0, 9.6, TRUE,
             c->deadlock_halted ? 1.0 : (c->paused ? 1.0 : 0.0),
             c->deadlock_halted ? 0.38 : (c->paused ? 0.78 : 0.93),
             c->deadlock_halted ? 0.38 : (c->paused ? 0.12 : 0.39),
             0.92);

    draw_side_docks(cr, c, &L);
    draw_shelves(cr, c, &L);
    draw_pathway_corridor(cr, c, &L);
    draw_wfg_arrows(cr, c, &L);

    for (int i = 0; i < c->robot_count; i++) {
        draw_robot_body(cr, c, &L, i);
    }

    draw_arcs_particles_tags(cr, c);
    draw_legend(cr, w, h);
    cairo_restore(cr);
}

static gboolean on_tick(gpointer user_data) {
    WsWarehouseCanvas *c = (WsWarehouseCanvas *)user_data;
    if (!c || !c->active) return G_SOURCE_CONTINUE;

    gint64 now_us = g_get_monotonic_time();
    double dt = (c->last_frame_us > 0) ? (double)(now_us - c->last_frame_us) / 1000000.0 : 0.033;
    c->last_frame_us = now_us;
    dt = clampd(dt, 0.005, 0.08);

    double motion_scale = (c->paused || c->deadlock_halted) ? 0.0 : clampd(c->sim_speed, 0.25, 4.0);
    c->anim_time += dt * (c->paused ? 0.25 : 1.0);

    double raw_w = (c->last_w > 100.0) ? c->last_w : 640.0;
    double raw_h = (c->last_h > 100.0) ? c->last_h : 320.0;
    double scale = 1.0, w = raw_w, h = raw_h;
    compute_viewport(c, raw_w, raw_h, &scale, &w, &h);
    WsLayout L;
    compute_layout(w, h, &L);

    /* Compute deterministic target positions first, then enforce lane separation */
    double targets_x[WS_MAX_ROBOTS_TRACKED];
    double targets_y[WS_MAX_ROBOTS_TRACKED];
    double min_corridor_y = L.path_y + 34.0;
    for (int i = 0; i < c->robot_count; i++) {
        WsRobotCache *rc = &c->robots[i];
        double tx, ty;
        if (rc->state == WS_ROBOT_PACKING || rc->state == WS_ROBOT_DELIVERING) {
            tx = clampd(L.pack_x - 30.0, L.floor_x0, L.floor_x1);
            ty = clampd(L.path_y + 38.0 + (double)(i % 3) * 14.0, min_corridor_y, L.floor_y);
        } else if (rc->state == WS_ROBOT_PICKING ||
                   rc->state == WS_ROBOT_MOVING_TO_SHELF ||
                   rc->state == WS_ROBOT_WAITING_RESOURCE ||
                   rc->state == WS_ROBOT_DEADLOCKED) {
            int sidx = find_shelf_vis_idx(c, rc->target_item_id >= 0 ? rc->target_item_id : rc->waiting_item_id);
            if (sidx >= 0) {
                double sx, sy;
                shelf_center(c, &L, sidx, &sx, &sy);
                tx = clampd(sx, L.floor_x0, L.floor_x1);
                ty = clampd(L.path_y + 36.0 + (double)(i % 2) * 14.0, min_corridor_y, L.floor_y);
            } else {
                robot_home_pos(c, &L, i, &tx, &ty);
            }
        } else {
            robot_home_pos(c, &L, i, &tx, &ty);
        }
        targets_x[i] = tx;
        targets_y[i] = ty;
    }

    /* Deterministic horizontal slot separation so active robots never stack near PATHWAY SEM */
    if (c->robot_count > 1) {
        int order[WS_MAX_ROBOTS_TRACKED];
        for (int i = 0; i < c->robot_count; i++) order[i] = i;
        for (int a = 0; a < c->robot_count - 1; a++) {
            for (int b = a + 1; b < c->robot_count; b++) {
                int ia = order[a], ib = order[b];
                if (targets_x[ib] < targets_x[ia] - 0.5 ||
                    (fabs(targets_x[ib] - targets_x[ia]) <= 0.5 && c->robots[ib].id < c->robots[ia].id)) {
                    order[a] = ib;
                    order[b] = ia;
                }
            }
        }
        double span = fmax(40.0, L.floor_x1 - L.floor_x0);
        double max_even = span / (double)(c->robot_count - 1);
        double min_dx = fmin(c->expanded ? 70.0 : 52.0, max_even);
        for (int pass = 0; pass < 4; pass++) {
            for (int k = 1; k < c->robot_count; k++) {
                int prev = order[k - 1];
                int curr = order[k];
                double dx = targets_x[curr] - targets_x[prev];
                if (dx < min_dx) {
                    double push = (min_dx - dx) * 0.5;
                    targets_x[prev] -= push;
                    targets_x[curr] += push;
                }
            }
            for (int k = 0; k < c->robot_count; k++) {
                targets_x[order[k]] = clampd(targets_x[order[k]], L.floor_x0, L.floor_x1);
            }
        }
        /* Final guaranteed forward/backward clamp inside bounds */
        for (int k = 1; k < c->robot_count; k++) {
            int prev = order[k - 1];
            int curr = order[k];
            if (targets_x[curr] < targets_x[prev] + min_dx) {
                targets_x[curr] = targets_x[prev] + min_dx;
            }
        }
        int last = order[c->robot_count - 1];
        if (targets_x[last] > L.floor_x1) {
            targets_x[last] = L.floor_x1;
            for (int k = c->robot_count - 2; k >= 0; k--) {
                int curr = order[k];
                int next = order[k + 1];
                if (targets_x[curr] > targets_x[next] - min_dx) {
                    targets_x[curr] = targets_x[next] - min_dx;
                }
            }
        }
    }

    /* Update smooth robot positions & arm pick phases */
    double lerp_k = 1.0 - exp(-9.0 * dt);
    for (int i = 0; i < c->robot_count; i++) {
        WsRobotCache *rc = &c->robots[i];
        WsRobotAnim *ra = &c->robot_anim[i];
        double tx = targets_x[i];
        double ty = targets_y[i];

        if (!ra->initialized) {
            ra->x = tx;
            ra->y = ty;
            ra->initialized = TRUE;
        } else if (!c->paused && !c->deadlock_halted) {
            double dx = tx - ra->x;
            double dy = ty - ra->y;
            ra->x += dx * lerp_k;
            ra->y += dy * lerp_k;
            ra->wheel_phase += (fabs(dx) + fabs(dy)) * dt * 0.6;
        }

        if (rc->state == WS_ROBOT_PICKING && motion_scale > 0.0) {
            double cycle_rate = clampd(rc->pick_rate * 0.45 * motion_scale, 0.7, 2.4);
            ra->arm_phase += dt * cycle_rate;
        }
        if (ra->pick_flash > 0.0) ra->pick_flash = fmax(0.0, ra->pick_flash - dt * 2.5);
    }

    for (int s = 0; s < c->shelf_count; s++) {
        if (c->shelves[s].flash > 0.0) {
            c->shelves[s].flash = fmax(0.0, c->shelves[s].flash - dt * 2.2);
        }
    }

    for (int i = 0; i < MAX_FLYING_ARCS; i++) {
        if (!c->arcs[i].active) continue;
        c->arcs[i].t += dt / c->arcs[i].dur;
        if (c->arcs[i].t >= 1.0) c->arcs[i].active = FALSE;
    }

    for (int i = 0; i < MAX_PARTICLES; i++) {
        WsParticle *p = &c->particles[i];
        if (!p->active) continue;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->vy += 45.0 * dt;
        p->life -= dt * 1.45;
        if (p->life <= 0.0) p->active = FALSE;
    }

    for (int i = 0; i < MAX_FLOATING_TAGS; i++) {
        WsFloatTag *t = &c->tags[i];
        if (!t->active) continue;
        t->y -= 26.0 * dt;
        t->life -= dt * 0.95;
        if (t->life <= 0.0) t->active = FALSE;
    }

    gtk_widget_queue_draw(c->area);
    return G_SOURCE_CONTINUE;
}

void ws_warehouse_canvas_update_snapshot(WsWarehouseCanvas *c, const WsSnapshot *snap) {
    if (!c || !snap) return;

    c->has_data = TRUE;
    c->paused = snap->paused;
    c->deadlock_halted = snap->deadlock_halted;
    c->deadlock_detected = snap->deadlock_detected;
    c->prevent_deadlock = snap->prevent_deadlock;
    c->sim_speed = snap->sim_speed;
    c->active_algo = snap->active_algo;
    c->pathway_used = snap->pathway_used;
    c->pathway_cap = snap->pathway_capacity;
    c->pathway_waiters = snap->pathway_waiters;
    c->packing_used = snap->packing_used;
    c->packing_cap = snap->packing_capacity;
    c->packing_waiters = snap->packing_waiters;

    double raw_w = (c->last_w > 100.0) ? c->last_w : 640.0;
    double raw_h = (c->last_h > 100.0) ? c->last_h : 320.0;
    double scale = 1.0, w = raw_w, h = raw_h;
    compute_viewport(c, raw_w, raw_h, &scale, &w, &h);
    WsLayout L;
    compute_layout(w, h, &L);

    /* Preserve shelf flashes across snapshot updates */
    double old_flash[WS_MAX_ITEMS];
    memset(old_flash, 0, sizeof(old_flash));
    for (int i = 0; i < c->shelf_count; i++) {
        if (c->shelves[i].item_id >= 0 && c->shelves[i].item_id < WS_MAX_ITEMS) {
            old_flash[c->shelves[i].item_id] = c->shelves[i].flash;
        }
    }

    /* Display every inventory item in stable order (up to WS_MAX_ITEMS) */
    int sc = 0;
    for (int i = 0; i < snap->item_count && sc < MAX_SHELF_VIS; i++) {
        const WsItem *it = &snap->items[i];
        WsShelfVis *sv = &c->shelves[sc++];
        sv->item_id = it->id;
        snprintf(sv->name, WS_MAX_NAME_LEN, "%s", it->name);
        snprintf(sv->unit, WS_MAX_UNIT_LEN, "%s", it->unit);
        sv->total_qty = it->total_qty;
        sv->reserved_qty = it->reserved_qty;
        sv->available_qty = it->available_qty;
        sv->low_thresh = it->low_stock_threshold;
        sv->lock_holder_robot_id = it->lock_holder_robot_id;
        sv->turn_order_id = it->turn_order_id;
        sv->queued_waiter_count = it->queued_waiter_count;
        sv->in_deadlock_cycle = it->in_deadlock_cycle;
        sv->flash = (it->id >= 0 && it->id < WS_MAX_ITEMS) ? old_flash[it->id] : 0.0;
    }
    c->shelf_count = sc;

    /* Cache Ready & Waiting docks (up to 12 in expanded/fullscreen mode) */
    int max_vis = c->expanded ? 12 : 6;
    c->ready_total = snap->ready_count;
    c->ready_vis_count = (snap->ready_count > max_vis) ? max_vis : snap->ready_count;
    for (int i = 0; i < c->ready_vis_count; i++) {
        const WsOrder *o = &snap->ready_orders[i];
        WsMiniOrder *mo = &c->ready_vis[i];
        mo->id = o->id;
        mo->prio = o->base_priority;
        mo->aging_boost = o->aging_boost;
        mo->has_turn = o->has_waiter_turn;
        mo->escalated = o->escalated;
        mo->saved_pcb = (o->pcb.context_switches > 0 || o->progress_pct > 0.5);
        snprintf(mo->item_summary, sizeof(mo->item_summary), "%s", o->item_name);
    }

    c->wait_total = snap->waiting_order_count;
    c->wait_vis_count = (snap->waiting_order_count > max_vis) ? max_vis : snap->waiting_order_count;
    for (int i = 0; i < c->wait_vis_count; i++) {
        const WsOrder *o = &snap->waiting_orders[i];
        WsMiniOrder *mo = &c->wait_vis[i];
        mo->id = o->id;
        mo->wait_pos = o->wait_queue_pos;
        snprintf(mo->waiting_item, WS_MAX_NAME_LEN, "%s", o->waiting_item_name);
    }

    /* Cache robots & detect discrete animation events (grab, defer, preempt, signal, complete!) */
    int rc_cnt = (snap->robot_count <= WS_MAX_ROBOTS_TRACKED) ? snap->robot_count : WS_MAX_ROBOTS_TRACKED;
    c->robot_count = rc_cnt;
    for (int i = 0; i < rc_cnt; i++) {
        const WsRobot *sr = &snap->robots[i];
        WsRobotCache *rc = &c->robots[i];
        WsRobotAnim *ra = &c->robot_anim[i];

        rc->id = sr->id;
        rc->state = sr->state;
        rc->current_order_id = sr->current_order_id;
        rc->target_item_id = sr->target_item_id;
        snprintf(rc->current_item, sizeof(rc->current_item), "%s", sr->current_item);
        rc->held_count = sr->held_count;
        rc->held_summary[0] = '\0';
        size_t hoff = 0;
        for (int h_i = 0; h_i < sr->held_count && h_i < WS_MAX_ORDER_LINES; h_i++) {
            rc->held_item_ids[h_i] = sr->held_item_ids[h_i];
            int hw = snprintf(rc->held_summary + hoff, sizeof(rc->held_summary) - hoff,
                              "%s%.10s", (h_i > 0) ? "," : "", sr->held_item_names[h_i]);
            if (hw > 0 && (size_t)hw < sizeof(rc->held_summary) - hoff) hoff += (size_t)hw;
        }
        rc->waiting_item_id = sr->waiting_item_id;
        snprintf(rc->waiting_item_name, sizeof(rc->waiting_item_name), "%s", sr->waiting_item_name);
        rc->progress_pct = sr->progress_exact_pct;
        rc->pick_rate = waresync_effective_pick_rate(sr, snap->sim_speed);
        rc->in_pathway = sr->in_pathway;
        rc->in_packing = sr->in_packing;
        rc->in_deadlock_cycle = sr->in_deadlock_cycle;
        rc->defer_count = sr->defer_count;
        rc->signals_sent = sr->signals_sent;
        rc->last_pick_seq = sr->last_pick_seq;
        rc->last_event_seq = sr->last_event_seq;
        snprintf(rc->last_event_kind, sizeof(rc->last_event_kind), "%s", sr->last_event_kind);
        rc->last_event_order_id = sr->last_event_order_id;
        rc->last_event_item_id = sr->last_event_item_id;

        if (!ra->initialized) {
            ra->last_pick_seq = sr->last_pick_seq;
            ra->last_event_seq = sr->last_event_seq;
            continue;
        }

        /* Trigger pickup sparks & shelf flash on each whole-unit pick */
        if (sr->last_pick_seq > ra->last_pick_seq) {
            ra->last_pick_seq = sr->last_pick_seq;
            int sidx = find_shelf_vis_idx(c, sr->target_item_id);
            double px = ra->x, py = ra->y - 26.0;
            if (sidx >= 0) {
                shelf_center(c, &L, sidx, &px, &py);
                c->shelves[sidx].flash = 1.0;
            }
            spawn_particle_burst(c, px, py, 7, 0.0, 0.93, 0.39);
            spawn_tag(c, px, py - 10.0, "+1 PICK", 0.0, 0.95, 0.44);
        }

        /* Trigger flying arcs & signal waves on PCB/queue transitions */
        if (sr->last_event_seq > ra->last_event_seq) {
            ra->last_event_seq = sr->last_event_seq;
            char olbl[20];
            snprintf(olbl, sizeof(olbl), "O#%d", sr->last_event_order_id);
            double rx = ra->x;
            double ry = ra->y - 12.0;

            if (strcmp(sr->last_event_kind, "DEFER") == 0) {
                spawn_arc(c, rx, ry,
                          L.wait_x + L.wait_w * 0.5, L.wait_y + 28.0,
                          48.0, 0.78, 1.0, 0.75, 0.06, olbl, FALSE);
                spawn_tag(c, rx, ry - 18.0, "DEFER -> WAIT", 1.0, 0.80, 0.16);
            } else if (strcmp(sr->last_event_kind, "SIGNAL") == 0) {
                int sidx = find_shelf_vis_idx(c, sr->last_event_item_id);
                double sx = rx, sy = L.shelf_y + L.shelf_h * 0.5;
                if (sidx >= 0) shelf_center(c, &L, sidx, &sx, &sy);
                /* Expanding sonar wave from released shelf */
                spawn_arc(c, sx, sy, sx, sy, 0.0, 0.72, 0.02, 0.68, 1.0, "", TRUE);
                /* Flying wake packet from WAITING -> READY */
                spawn_arc(c, L.wait_x + L.wait_w * 0.5, L.wait_y + 18.0,
                          L.ready_x + L.ready_w * 0.5, L.ready_y + 34.0,
                          26.0, 0.68, 0.02, 0.72, 1.0, olbl, FALSE);
                spawn_tag(c, sx, sy - 16.0, "SIGNAL!", 0.45, 0.86, 1.0);
            } else if (strcmp(sr->last_event_kind, "PREEMPT") == 0) {
                spawn_arc(c, rx, ry,
                          L.ready_x + L.ready_w * 0.5, L.ready_y + 36.0,
                          58.0, 0.82, 0.36, 0.75, 1.0, olbl, FALSE);
                spawn_tag(c, rx, ry - 18.0, "PCB SAVED", 0.45, 0.82, 1.0);
            } else if (strcmp(sr->last_event_kind, "COMPLETE") == 0) {
                double bx = L.pack_x + L.pack_w * 0.5;
                double by = L.pack_y + L.pack_h * 0.45;
                spawn_particle_burst(c, bx, by, 10, 0.0, 0.93, 0.39);
                spawn_tag(c, bx, by - 18.0, "DONE", 0.0, 0.95, 0.45);
            } else if (strcmp(sr->last_event_kind, "SHORTAGE") == 0) {
                spawn_particle_burst(c, rx, ry, 8, 1.0, 0.30, 0.30);
                spawn_tag(c, rx, ry - 16.0, "SHORTAGE", 1.0, 0.42, 0.42);
            }
        }
    }
}

WsWarehouseCanvas *ws_warehouse_canvas_new(void) {
    WsWarehouseCanvas *c = g_new0(WsWarehouseCanvas, 1);
    c->area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(c->area, TRUE);
    gtk_widget_set_size_request(c->area, 380, 344);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(c->area), 344);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(c->area), on_draw, c, NULL);
    c->active = FALSE;
    return c;
}

GtkWidget *ws_warehouse_canvas_get_widget(WsWarehouseCanvas *canvas) {
    return canvas ? canvas->area : NULL;
}

void ws_warehouse_canvas_set_active(WsWarehouseCanvas *canvas, gboolean active) {
    if (!canvas) return;
    if (active && !canvas->active) {
        canvas->active = TRUE;
        canvas->last_frame_us = g_get_monotonic_time();
        canvas->tick_id = g_timeout_add(33, on_tick, canvas);
    } else if (!active && canvas->active) {
        canvas->active = FALSE;
        if (canvas->tick_id != 0) {
            g_source_remove(canvas->tick_id);
            canvas->tick_id = 0;
        }
    }
}

void ws_warehouse_canvas_set_expanded(WsWarehouseCanvas *canvas, gboolean expanded) {
    if (!canvas || canvas->expanded == expanded) return;
    canvas->expanded = expanded;
    /* Re-anchor robots smoothly inside the new scaled logical viewport */
    for (int i = 0; i < WS_MAX_ROBOTS_TRACKED; i++) {
        canvas->robot_anim[i].initialized = FALSE;
    }
    memset(canvas->arcs, 0, sizeof(canvas->arcs));
    memset(canvas->particles, 0, sizeof(canvas->particles));
    memset(canvas->tags, 0, sizeof(canvas->tags));
    gtk_widget_set_vexpand(canvas->area, expanded);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(canvas->area), expanded ? 480 : 344);
    gtk_widget_queue_draw(canvas->area);
}

void ws_warehouse_canvas_free(WsWarehouseCanvas *canvas) {
    if (!canvas) return;
    ws_warehouse_canvas_set_active(canvas, FALSE);
    g_free(canvas);
}
