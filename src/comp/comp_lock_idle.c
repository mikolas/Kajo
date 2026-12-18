/* comp_lock_idle.c — ext-session-lock-v1, ext-idle-notify-v1, idle-inhibit-v1,
 * and wlr-output-power-management-v1 (Phase 2c).
 */
#include "comp_server.h"

#include "comp_log.h"
#include "fx/comp_fx.h"

#include <stdlib.h>
#include <talloc.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>

static const float k_lock_backdrop_color[4] = { 0.066667f, 0.066667f, 0.066667f, 1.0f }; /* #111111 */
static const double k_dpms_wake_debounce_sec = 0.25;

static void
set_all_outputs_capture_blocked(CompServer *s, bool blocked)
{
    if (!s)
        return;
    CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        if (o->wlr_output)
            comp_fx_output_set_capture_blocked(o->wlr_output, blocked);
    }
}

static void
reset_outputs_lock_present(CompServer *s)
{
    if (!s)
        return;
    CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        o->pending_lock_present = false;
        o->lock_presented       = false;
    }
}

typedef struct {
    CompServer                        *server;
    struct wlr_session_lock_v1        *lock;
    bool                               locked_sent;
} CompSessionLock;

typedef struct {
    CompSessionLock                    *parent_lock;
    struct wlr_session_lock_surface_v1 *lsurf;
    struct wlr_scene_tree              *scene_tree;
} CompLockSurface;

typedef struct {
    CompServer                  *server;
    struct wlr_idle_inhibitor_v1 *inhibitor;
} CompIdleInhibitor;

void
comp_lock_idle_reconfigure_output(CompServer *s)
{
    if (!s || !s->tree_lock)
        return;

    double vw = 0.0, vh = 0.0;
    comp_server_viewport_size(s, &vw, &vh);

    int bg_x = 0, bg_y = 0, bg_w = (int)vw, bg_h = (int)vh;
    if (s->output_layout) {
        struct wlr_box total = {0};
        wlr_output_layout_get_box(s->output_layout, NULL, &total);
        if (total.width > 0 && total.height > 0) {
            bg_x = total.x;
            bg_y = total.y;
            bg_w = total.width;
            bg_h = total.height;
        }
    }

    if (s->desktop_bg) {
        wlr_scene_node_set_position(&s->desktop_bg->node, bg_x, bg_y);
        wlr_scene_rect_set_size(s->desktop_bg, bg_w, bg_h);
    }

    if (s->lock_backdrop) {
        wlr_scene_node_set_enabled(&s->lock_backdrop->node, s->locked);
        wlr_scene_node_set_position(&s->lock_backdrop->node, bg_x, bg_y);
        wlr_scene_rect_set_size(s->lock_backdrop, bg_w, bg_h);
    }

    if (s->active_lock) {
        struct wlr_session_lock_surface_v1 *lsurf;
        wl_list_for_each(lsurf, &s->active_lock->surfaces, link) {
            struct wlr_box obox = {0};
            comp_server_output_box(s, lsurf->output, &obox);
            CompLockSurface *cls = lsurf->data;
            if (cls && cls->scene_tree)
                wlr_scene_node_set_position(&cls->scene_tree->node, obox.x, obox.y);
            uint32_t w = (obox.width > 0) ? (uint32_t)obox.width : 1u;
            uint32_t h = (obox.height > 0) ? (uint32_t)obox.height : 1u;
            wlr_session_lock_surface_v1_configure(lsurf, w, h);
        }
    }
}

/* ── ext-session-lock-v1 ── */

static int
lock_surface_destructor(CompLockSurface *cls)
{
    CompServer *s = cls->parent_lock->server;
    if (cls->lsurf && cls->lsurf->data == cls)
        cls->lsurf->data = NULL;
    if (cls->lsurf && s->lock_surface == cls->lsurf->surface) {
        s->lock_surface = NULL;
        if (s->locked && s->active_lock) {
            struct wlr_session_lock_surface_v1 *other;
            wl_list_for_each(other, &s->active_lock->surfaces, link) {
                if (other != cls->lsurf && other->surface && other->surface->mapped) {
                    s->lock_surface = other->surface;
                    break;
                }
            }
        }
        comp_server_restore_keyboard_focus(s);
    }
    if (s->scene && cls->scene_tree) {
        wlr_scene_node_destroy(&cls->scene_tree->node);
        cls->scene_tree = NULL;
    }
    return 0;
}

static void
handle_lock_surface_map(void *owner, void *data)
{
    CompLockSurface *cls = owner;
    CompServer *s = cls->parent_lock->server;
    (void)data;

    s->lock_surface = cls->lsurf->surface;
    comp_server_restore_keyboard_focus(s);
    comp_server_schedule_frames(s);
}

static void
handle_lock_surface_destroy(void *owner, void *data)
{
    CompLockSurface *cls = owner;
    (void)data;
    talloc_free(cls);
}

static void
handle_lock_new_surface(void *owner, void *data)
{
    CompSessionLock *csl = owner;
    CompServer *s = csl->server;
    struct wlr_session_lock_surface_v1 *lsurf = data;

    CompLockSurface *cls = talloc_zero(csl, CompLockSurface);
    COMP_WARN_RETURN_VOID(cls != NULL);
    cls->parent_lock = csl;
    cls->lsurf       = lsurf;
    lsurf->data      = cls;
    talloc_set_destructor(cls, lock_surface_destructor);

    cls->scene_tree = wlr_scene_subsurface_tree_create(s->tree_lock, lsurf->surface);
    if (!cls->scene_tree) {
        talloc_free(cls);
        return;
    }

    struct wlr_box obox = {0};
    comp_server_output_box(s, lsurf->output, &obox);
    wlr_scene_node_set_position(&cls->scene_tree->node, obox.x, obox.y);
    uint32_t w = (obox.width > 0) ? (uint32_t)obox.width : 1u;
    uint32_t h = (obox.height > 0) ? (uint32_t)obox.height : 1u;
    wlr_session_lock_surface_v1_configure(lsurf, w, h);

    if (!comp_listen(cls, &lsurf->surface->events.map, handle_lock_surface_map) ||
        !comp_listen(cls, &lsurf->events.destroy, handle_lock_surface_destroy)) {
        talloc_free(cls);
        return;
    }
}

static void
handle_lock_unlock(void *owner, void *data)
{
    CompSessionLock *csl = owner;
    CompServer *s = csl->server;
    (void)data;

    s->locked       = false;
    s->active_lock  = NULL;
    s->lock_surface = NULL;
    reset_outputs_lock_present(s);
    set_all_outputs_capture_blocked(s, false);
    if (s->lock_backdrop)
        wlr_scene_node_set_enabled(&s->lock_backdrop->node, false);

    comp_layer_arrange(s);
    comp_server_restore_keyboard_focus(s);
    comp_server_schedule_frames(s);
}

static void
handle_lock_destroy(void *owner, void *data)
{
    CompSessionLock *csl = owner;
    CompServer *s = csl->server;
    (void)data;

    if (s->active_lock == csl->lock)
        s->active_lock = NULL;
    csl->lock->data = NULL;
    s->lock_surface = NULL;
    /* Note: if destroyed without unlock (client crashed), s->locked stays true
     * and s->lock_backdrop stays enabled (fail-secure per ext-session-lock-v1). */
    talloc_free(csl);
    comp_server_restore_keyboard_focus(s);
    comp_server_schedule_frames(s);
}

void
comp_lock_idle_notify_output_presented(CompServer *s)
{
    if (!s || !s->locked || !s->active_lock || !s->active_lock->data)
        return;
    CompSessionLock *csl = s->active_lock->data;
    if (csl->locked_sent)
        return;
    const CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        if (o->wlr_output && o->wlr_output->enabled && !o->lock_presented)
            return;
    }
    csl->locked_sent = true;
    wlr_session_lock_v1_send_locked(csl->lock);
}

static bool
has_any_enabled_output(const CompServer *s)
{
    const CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        if (o->wlr_output && o->wlr_output->enabled)
            return true;
    }
    return false;
}

static void
handle_new_session_lock(void *owner, void *data)
{
    CompServer *s = owner;
    struct wlr_session_lock_v1 *lock = data;

    if (s->active_lock) {
        wlr_session_lock_v1_destroy(lock);
        return;
    }

    CompSessionLock *csl = talloc_zero(s, CompSessionLock);
    if (!csl) {
        wlr_session_lock_v1_destroy(lock);
        return;
    }
    talloc_set_name_const(csl, "CompSessionLock");
    csl->server = s;
    csl->lock   = lock;

    if (!comp_listen(csl, &lock->events.new_surface, handle_lock_new_surface) ||
        !comp_listen(csl, &lock->events.unlock, handle_lock_unlock) ||
        !comp_listen(csl, &lock->events.destroy, handle_lock_destroy)) {
        talloc_free(csl);
        wlr_session_lock_v1_destroy(lock);
        return;
    }

    lock->data     = csl;
    s->locked      = true;
    s->active_lock = lock;
    comp_overview_close_immediate(s);
    comp_switcher_cancel(s);
    comp_screenshot_cancel(s);
    comp_window_end_grab(s);
    if (s->drag_active)
        comp_drag_end(s, (uint32_t)(comp_now_sec() * 1000.0), true);
    comp_input_cancel_all_touches(s);
    comp_input_disarm_all_repeats(s);
    s->xwayland_or_focus = NULL;
    comp_protocols_check_pointer_constraint(s, NULL);
    if (s->seat)
        wlr_seat_pointer_clear_focus(s->seat);
    comp_window_destroy_capture_sources(s);
    set_all_outputs_capture_blocked(s, true);
    reset_outputs_lock_present(s);
    comp_lock_idle_reconfigure_output(s);
    comp_layer_arrange(s);
    comp_server_restore_keyboard_focus(s);

    if (has_any_enabled_output(s)) {
        comp_server_schedule_frames(s);
    } else {
        csl->locked_sent = true;
        wlr_session_lock_v1_send_locked(lock);
    }
}

/* ── ext-idle-notify-v1, idle-inhibit-v1 & Greeter 5-min DPMS timer ── */

static int
greeter_dpms_timeout_ms(void)
{
    const char *env = getenv("KAJO_GREETER_DPMS_MS");
    if (env && *env) {
        int v = atoi(env);
        if (v >= 50 && v <= 3600000)
            return v;
    }
    return 300000; /* 5 minutes (spec §6.5.2) */
}

void
comp_lock_idle_set_dpms_blanked(CompServer *s, bool blanked)
{
    if (!s)
        return;
    s->dpms_blanked = blanked;
    if (blanked)
        s->dpms_blanked_at_sec = comp_now_sec();
    else
        s->greeter_dpms_blanked = false;
}

void
comp_lock_idle_on_session_active(CompServer *s, bool active)
{
    if (!s || !active)
        return;
    s->greeter_dpms_blanked = false;
    s->dpms_blanked         = false;
    if (s->opts.greeter_mode && s->greeter_dpms_timer)
        wl_event_source_timer_update(s->greeter_dpms_timer, greeter_dpms_timeout_ms());
    if (s->idle_notifier && s->seat)
        wlr_idle_notifier_v1_notify_activity(s->idle_notifier, s->seat);
}

static int
handle_greeter_dpms_timer(void *data)
{
    CompServer *s = data;
    if (!s || !s->opts.greeter_mode)
        return 0;
    s->greeter_dpms_blanked = true;
    comp_lock_idle_set_dpms_blanked(s, true);
    CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        if (!o->wlr_output || !o->wlr_output->enabled)
            continue;
        struct wlr_output_state st;
        wlr_output_state_init(&st);
        wlr_output_state_set_enabled(&st, false);
        if (wlr_output_test_state(o->wlr_output, &st) &&
            wlr_output_commit_state(o->wlr_output, &st)) {
            o->pending_lock_present = false;
            o->lock_presented       = false;
        }
        wlr_output_state_finish(&st);
    }
    if (s->locked)
        comp_lock_idle_notify_output_presented(s);
    wlr_log(WLR_INFO, "greeter idle timeout: outputs blanked via DPMS");
    return 0;
}

void
comp_lock_idle_notify_activity(CompServer *s)
{
    if (!s)
        return;
    if (s->idle_notifier && s->seat)
        wlr_idle_notifier_v1_notify_activity(s->idle_notifier, s->seat);
    if (s->dpms_blanked || s->greeter_dpms_blanked) {
        bool allow_wake = s->greeter_dpms_blanked ||
                          (comp_now_sec() - s->dpms_blanked_at_sec >= k_dpms_wake_debounce_sec);
        if (allow_wake && (!s->session || s->session->active)) {
            s->dpms_blanked         = false;
            s->greeter_dpms_blanked = false;
            comp_output_apply_config(s);
            comp_server_schedule_frames(s);
        }
    }
    if (s->opts.greeter_mode && s->greeter_dpms_timer)
        wl_event_source_timer_update(s->greeter_dpms_timer, greeter_dpms_timeout_ms());
}

void
comp_lock_idle_update_inhibitors(CompServer *s)
{
    if (!s || !s->idle_notifier || !s->idle_inhibit_mgr)
        return;

    bool inhibited = false;
    struct wlr_idle_inhibitor_v1 *inh;
    wl_list_for_each(inh, &s->idle_inhibit_mgr->inhibitors, link) {
        if (inh->surface && inh->surface->mapped &&
            comp_server_surface_scene_coords(s, inh->surface, NULL, NULL)) {
            inhibited = true;
            break;
        }
    }
    wlr_idle_notifier_v1_set_inhibited(s->idle_notifier, inhibited);
}

static void
handle_inhibitor_surface_change(void *owner, void *data)
{
    CompIdleInhibitor *ci = owner;
    (void)data;
    comp_lock_idle_update_inhibitors(ci->server);
}

static void
handle_inhibitor_destroy(void *owner, void *data)
{
    CompIdleInhibitor *ci = owner;
    CompServer *s = ci->server;
    (void)data;
    talloc_free(ci);
    comp_lock_idle_update_inhibitors(s);
}

static void
handle_new_inhibitor(void *owner, void *data)
{
    CompServer *s = owner;
    struct wlr_idle_inhibitor_v1 *inh = data;

    CompIdleInhibitor *ci = talloc_zero(s, CompIdleInhibitor);
    COMP_WARN_RETURN_VOID(ci != NULL);
    ci->server    = s;
    ci->inhibitor = inh;

    if (inh->surface) {
        comp_listen(ci, &inh->surface->events.map, handle_inhibitor_surface_change);
        comp_listen(ci, &inh->surface->events.unmap, handle_inhibitor_surface_change);
    }
    comp_listen(ci, &inh->events.destroy, handle_inhibitor_destroy);
    comp_lock_idle_update_inhibitors(s);
}

/* ── wlr-output-power-management-v1 ── */

static void
handle_output_power_set_mode(void *owner, void *data)
{
    CompServer *s = owner;
    const struct wlr_output_power_v1_set_mode_event *ev = data;
    if (!ev || !ev->output)
        return;

    struct wlr_output_state st;
    wlr_output_state_init(&st);
    bool enable = (ev->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
    wlr_output_state_set_enabled(&st, enable);
    bool committed = wlr_output_test_state(ev->output, &st) &&
                     wlr_output_commit_state(ev->output, &st);
    wlr_output_state_finish(&st);

    if (!committed)
        return;

    if (enable) {
        comp_lock_idle_set_dpms_blanked(s, false);
        wlr_output_schedule_frame(ev->output);
    } else if (s) {
        CompOutput *o;
        wl_list_for_each(o, &s->outputs, link) {
            if (o->wlr_output == ev->output) {
                o->pending_lock_present = false;
                o->lock_presented       = false;
                break;
            }
        }
        if (!has_any_enabled_output(s))
            comp_lock_idle_set_dpms_blanked(s, true);
        if (s->locked)
            comp_lock_idle_notify_output_presented(s);
    }
}

void
comp_lock_idle_init(CompServer *s)
{
    if (s->tree_background) {
        s->desktop_bg = wlr_scene_rect_create(s->tree_background, 0, 0, k_lock_backdrop_color);
        if (s->desktop_bg)
            wlr_scene_node_lower_to_bottom(&s->desktop_bg->node);
    }
    if (s->tree_lock) {
        s->lock_backdrop = wlr_scene_rect_create(s->tree_lock, 0, 0, k_lock_backdrop_color);
        if (s->lock_backdrop)
            wlr_scene_node_set_enabled(&s->lock_backdrop->node, false);
    }

    s->session_lock_mgr = wlr_session_lock_manager_v1_create(s->display);
    s->idle_notifier    = wlr_idle_notifier_v1_create(s->display);
    s->idle_inhibit_mgr = wlr_idle_inhibit_v1_create(s->display);
    s->output_power_mgr = wlr_output_power_manager_v1_create(s->display);

    if (s->session_lock_mgr)
        comp_listen_ctx(s->listeners, s, &s->session_lock_mgr->events.new_lock, handle_new_session_lock);
    if (s->idle_inhibit_mgr)
        comp_listen_ctx(s->listeners, s, &s->idle_inhibit_mgr->events.new_inhibitor, handle_new_inhibitor);
    if (s->output_power_mgr)
        comp_listen_ctx(s->listeners, s, &s->output_power_mgr->events.set_mode, handle_output_power_set_mode);

    if (s->opts.greeter_mode && s->loop) {
        s->greeter_dpms_timer = wl_event_loop_add_timer(s->loop, handle_greeter_dpms_timer, s);
        if (s->greeter_dpms_timer)
            wl_event_source_timer_update(s->greeter_dpms_timer, greeter_dpms_timeout_ms());
    }
}
