/* comp_xwayland.c — on-demand XWayland server, XWM window lifecycle, and
 * unscaled workarea management (spec §2.5.5, Phase 2c).
 */
#include "comp_server.h"

#include "comp_log.h"
#include "comp_window_private.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <talloc.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/xcursor.h>
#include <wlr/xwayland/xwayland.h>

typedef struct {
    struct wl_list               link;         /* CompServer.xwayland_wins */
    CompServer                  *server;
    struct wlr_xwayland_surface *xsurf;
    struct CompWindow           *win;          /* non-NULL for managed (!override_redirect) windows */
    struct wlr_scene_tree       *scene_tree;   /* used only for override_redirect surfaces */
    struct wlr_surface          *or_surface;   /* active surface while mapped override_redirect */
    void                        *assoc_ctx;    /* talloc ctx for map/unmap/commit listeners */
    bool                         mapped;
} CompXWaylandWin;

static void set_xwayland_default_cursor(CompServer *s);

void
comp_xwayland_update_workarea(CompServer *s)
{
    if (!s || !s->xwayland || !s->xwayland->xwm)
        return;

    CompRect area = {0};
    comp_server_working_area(s, &area);

    /* XWayland in upstream wlroots receives logical wl_output coordinates, so
     * _NET_WORKAREA must be advertised in logical coordinates to match xsurf->x/y. */
    struct wlr_box box = {
        .x      = (int)lround(area.x),
        .y      = (int)lround(area.y),
        .width  = (int)lround(area.w),
        .height = (int)lround(area.h),
    };
    if (box.width < 1)  box.width = 1;
    if (box.height < 1) box.height = 1;
    wlr_xwayland_set_workareas(s->xwayland, &box, 1);

    set_xwayland_default_cursor(s);

    /* Upstream wlroots upscales XWayland surfaces by out->scale from 96 DPI;
     * setting Xft.dpi to 96 avoids double-scaling Xft fonts on HiDPI outputs. */
    int dpi = 96;
    if (dpi != s->xwayland_last_dpi && s->xwayland->display_name) {
        s->xwayland_last_dpi = dpi;
        const char *no_env = getenv("KAJO_COMP_NO_DBUS_ENV");
        if (!no_env || no_env[0] == '\0' || no_env[0] == '0') {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "printf 'Xft.dpi: %d\\n' | xrdb -merge 2>/dev/null", dpi);
            const char * const argv[] = { "sh", "-c", cmd, NULL };
            (void)comp_spawn(s, argv);
        }
    }
}

void
comp_xwayland_deactivate(CompServer *s)
{
    if (!s || s->xwayland_shutting_down || !s->active_xsurf)
        return;
    struct wlr_xwayland_surface *prev = s->active_xsurf;
    s->active_xsurf = NULL;
    wlr_xwayland_surface_activate(prev, false);
}

void
comp_xwayland_set_activated(CompServer *s, struct wlr_xwayland_surface *xsurf, bool activated)
{
    if (!s || s->xwayland_shutting_down || !xsurf || xsurf->override_redirect)
        return;
    if (!activated) {
        if (s->active_xsurf == xsurf)
            s->active_xsurf = NULL;
        wlr_xwayland_surface_activate(xsurf, false);
        return;
    }
    if (s->active_xsurf && s->active_xsurf != xsurf) {
        struct wlr_xwayland_surface *prev = s->active_xsurf;
        s->active_xsurf = NULL;
        wlr_xwayland_surface_activate(prev, false);
    }
    enum wlr_xwayland_icccm_input_model model = wlr_xwayland_surface_icccm_input_model(xsurf);
    switch (model) {
    case WLR_ICCCM_INPUT_MODEL_NONE:
        break;
    case WLR_ICCCM_INPUT_MODEL_GLOBAL:
        if (s->active_xsurf != xsurf)
            wlr_xwayland_surface_offer_focus(xsurf);
        break;
    case WLR_ICCCM_INPUT_MODEL_PASSIVE:
    case WLR_ICCCM_INPUT_MODEL_LOCAL:
        wlr_xwayland_surface_activate(xsurf, true);
        s->active_xsurf = xsurf;
        break;
    }
}

bool
comp_xwayland_focus_surface(CompServer *s, struct wlr_xwayland_surface *xsurf)
{
    if (!s || !xsurf || xsurf->override_redirect)
        return false;
    if (wlr_xwayland_surface_icccm_input_model(xsurf) == WLR_ICCCM_INPUT_MODEL_NONE) {
        comp_xwayland_deactivate(s);
        return false;
    }
    comp_xwayland_set_activated(s, xsurf, true);
    return true;
}

bool
comp_xwayland_handle_or_click(CompServer *s, struct wlr_surface *surface)
{
    if (!s || !surface)
        return false;
    struct wlr_xwayland_surface *xsurf = wlr_xwayland_surface_try_from_wlr_surface(surface);
    if (!xsurf || !xsurf->override_redirect)
        return false;
    if (!s->locked && !s->exclusive_layer_surface &&
        wlr_xwayland_surface_override_redirect_wants_focus(xsurf)) {
        s->xwayland_or_focus = surface;
        comp_server_restore_keyboard_focus(s);
    }
    return true;
}

static int
xwayland_win_destructor(CompXWaylandWin *xw)
{
    CompServer *s = xw->server;
    wl_list_remove(&xw->link);
    if (s->active_xsurf == xw->xsurf)
        s->active_xsurf = NULL;
    if (xw->or_surface && s->xwayland_or_focus == xw->or_surface)
        s->xwayland_or_focus = NULL;
    xw->or_surface = NULL;
    if (xw->win) {
        talloc_free(xw->win);
        xw->win = NULL;
    }
    if (s->scene && xw->scene_tree) {
        wlr_scene_node_destroy(&xw->scene_tree->node);
        xw->scene_tree = NULL;
    }
    return 0;
}

static void
handle_xsurf_map(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;

    if (xw->mapped || !xw->xsurf || !xw->xsurf->surface)
        return;
    xw->mapped = true;

    if (!xw->xsurf->override_redirect) {
        if (xw->or_surface && s->xwayland_or_focus == xw->or_surface)
            s->xwayland_or_focus = NULL;
        xw->or_surface = NULL;
        if (s->scene && xw->scene_tree) {
            wlr_scene_node_destroy(&xw->scene_tree->node);
            xw->scene_tree = NULL;
        }
        if (!xw->win)
            xw->win = comp_window_create_xwayland(s, xw->xsurf);
        if (xw->win)
            comp_window_map_xwayland(xw->win);
        return;
    }

    if (xw->win) {
        talloc_free(xw->win);
        xw->win = NULL;
    }
    struct wlr_scene_tree *parent = s->tree_xwayland_or ? s->tree_xwayland_or : s->tree_top;
    xw->scene_tree = wlr_scene_subsurface_tree_create(parent, xw->xsurf->surface);
    if (xw->scene_tree) {
        wlr_scene_node_set_position(&xw->scene_tree->node, xw->xsurf->x, xw->xsurf->y);
        wlr_scene_node_raise_to_top(&xw->scene_tree->node);
    }
    xw->or_surface = xw->xsurf->surface;

    if (!s->locked && !s->exclusive_layer_surface &&
        wlr_xwayland_surface_override_redirect_wants_focus(xw->xsurf)) {
        s->xwayland_or_focus = xw->xsurf->surface;
        comp_server_restore_keyboard_focus(s);
    }
    comp_server_schedule_frames(s);
}

static void
handle_xsurf_unmap(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;

    if (!xw->mapped)
        return;
    xw->mapped = false;
    if (s->active_xsurf == xw->xsurf)
        s->active_xsurf = NULL;
    bool had_or_focus = (xw->or_surface && s->xwayland_or_focus == xw->or_surface);
    if (had_or_focus)
        s->xwayland_or_focus = NULL;
    xw->or_surface = NULL;

    bool was_or = (xw->scene_tree != NULL && !xw->win);
    if (s->scene && xw->scene_tree) {
        wlr_scene_node_destroy(&xw->scene_tree->node);
        xw->scene_tree = NULL;
    }
    if (xw->win)
        comp_window_unmap_xwayland(xw->win);

    if (!s->xwayland_shutting_down && (was_or || had_or_focus)) {
        comp_server_restore_keyboard_focus(s);
        comp_server_schedule_frames(s);
    }
}

static void
handle_xsurf_commit(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->mapped && xw->win && xw->xsurf && !xw->xsurf->override_redirect &&
        !xw->server->xwayland_shutting_down) {
        comp_window_on_xwayland_commit(xw->win);
    }
}

static void
handle_xsurf_associate(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    talloc_free(xw->assoc_ctx);
    xw->assoc_ctx = talloc_named_const(xw, 0, "CompXWaylandWin assoc");
    if (!xw->assoc_ctx || !xw->xsurf->surface)
        return;
    comp_listen_ctx(xw->assoc_ctx, xw, &xw->xsurf->surface->events.commit, handle_xsurf_commit);
    comp_listen_ctx(xw->assoc_ctx, xw, &xw->xsurf->surface->events.map, handle_xsurf_map);
    comp_listen_ctx(xw->assoc_ctx, xw, &xw->xsurf->surface->events.unmap, handle_xsurf_unmap);
    if (xw->xsurf->surface->mapped)
        handle_xsurf_map(xw, NULL);
}

static void
handle_xsurf_dissociate(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    handle_xsurf_unmap(xw, NULL);
    talloc_free(xw->assoc_ctx);
    xw->assoc_ctx = NULL;
}

static void
handle_xsurf_set_override_redirect(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;
    if (!xw->xsurf)
        return;

    bool is_or = xw->xsurf->override_redirect;
    bool was_mapped = xw->mapped;
    if (is_or && xw->win) {
        if (s->active_xsurf == xw->xsurf)
            s->active_xsurf = NULL;
        talloc_free(xw->win);
        xw->win = NULL;
        xw->mapped = false;
        if (!s->xwayland_shutting_down && was_mapped) {
            comp_window_relayout(s);
            comp_ipc_emit_workspaces(s);
            comp_ipc_emit_windows(s);
        }
    } else if (!is_or && xw->scene_tree) {
        if (xw->or_surface && s->xwayland_or_focus == xw->or_surface)
            s->xwayland_or_focus = NULL;
        xw->or_surface = NULL;
        if (s->scene)
            wlr_scene_node_destroy(&xw->scene_tree->node);
        xw->scene_tree = NULL;
        xw->mapped = false;
        if (!s->xwayland_shutting_down)
            comp_server_restore_keyboard_focus(s);
    }

    if (was_mapped && !s->xwayland_shutting_down &&
        xw->xsurf->surface && xw->xsurf->surface->mapped) {
        handle_xsurf_map(xw, NULL);
    }
}

static void
handle_xsurf_request_configure(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    struct wlr_xwayland_surface_configure_event *ev = data;
    if (!ev || xw->server->xwayland_shutting_down)
        return;
    if (xw->mapped && xw->win && !xw->xsurf->override_redirect) {
        comp_window_xwayland_request_configure(xw->win, ev);
        return;
    }
    wlr_xwayland_surface_configure(xw->xsurf, ev->x, ev->y, ev->width, ev->height);
    if (xw->scene_tree)
        wlr_scene_node_set_position(&xw->scene_tree->node, ev->x, ev->y);
}

static void
handle_xsurf_set_geometry(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->scene_tree && xw->xsurf->override_redirect)
        wlr_scene_node_set_position(&xw->scene_tree->node, xw->xsurf->x, xw->xsurf->y);
}

static void
handle_xsurf_request_activate(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;
    if (!xw->mapped || s->locked || s->xwayland_shutting_down)
        return;
    if (xw->win) {
        CompWinId fid = s->layout ? comp_layout_focused_window(s->layout) : 0;
        bool same_pid_focused = (fid != 0 && xw->xsurf->pid > 0 && s->active_xsurf &&
                                 s->active_xsurf->pid == xw->xsurf->pid);
        if (fid == 0 || same_pid_focused)
            comp_window_focus(s, xw->win);
        else
            comp_window_set_xwayland_urgent(xw->win, true);
        return;
    }
    wlr_xwayland_surface_activate(xw->xsurf, true);
}

static void
handle_xsurf_request_fullscreen(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win)
        comp_window_set_xwayland_fullscreen(xw->win, xw->xsurf->fullscreen);
}

static void
handle_xsurf_request_maximize(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win) {
        comp_window_set_xwayland_maximized(
            xw->win, xw->xsurf->maximized_horz || xw->xsurf->maximized_vert);
    }
}

static void
handle_xsurf_request_move(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win)
        comp_window_begin_xwayland_move(xw->win);
}

static void
handle_xsurf_request_resize(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    const struct wlr_xwayland_resize_event *ev = data;
    if (xw->win && ev)
        comp_window_begin_xwayland_resize(xw->win, ev->edges);
}

static void
handle_xsurf_request_minimize(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (!xw->xsurf || xw->server->xwayland_shutting_down)
        return;
    /* Scrolling-tiling does not minimize windows; clear iconic/hidden state. */
    wlr_xwayland_surface_set_minimized(xw->xsurf, false);
}

static void
handle_xsurf_request_close(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->xsurf && !xw->server->xwayland_shutting_down)
        wlr_xwayland_surface_close(xw->xsurf);
}

static void
handle_xsurf_request_demands_attention(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win && xw->xsurf)
        comp_window_set_xwayland_urgent(xw->win, xw->xsurf->demands_attention);
}

static void
handle_xsurf_set_props(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win)
        comp_window_on_xwayland_props_changed(xw->win);
}

static void
handle_xsurf_focus_in(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;
    if (s->locked || s->exclusive_layer_surface || s->xwayland_shutting_down ||
        comp_overview_is_active(s) || comp_switcher_is_active(s) ||
        comp_screenshot_is_active(s) ||
        !xw->xsurf || !xw->xsurf->surface || !xw->xsurf->surface->mapped) {
        return;
    }
    if (!xw->xsurf->override_redirect) {
        CompWinId focused = s->layout ? comp_layout_focused_window(s->layout) : 0;
        if (!xw->win || xw->win->id != focused)
            return;
        s->active_xsurf = xw->xsurf;
    }
    comp_server_enter_keyboard_surface(s, xw->xsurf->surface);
}

static void
handle_xsurf_set_metadata(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    (void)data;
    if (xw->win)
        comp_window_update_xwayland_metadata(xw->win);
}

static void
handle_xsurf_destroy(void *owner, void *data)
{
    CompXWaylandWin *xw = owner;
    CompServer *s = xw->server;
    (void)data;
    bool was_mapped_win = (xw->mapped && xw->win != NULL);
    talloc_free(xw);
    if (was_mapped_win && !s->xwayland_shutting_down) {
        comp_window_relayout(s);
        comp_ipc_emit_workspaces(s);
        comp_ipc_emit_windows(s);
    }
}

static void
set_xwayland_default_cursor(CompServer *s)
{
    if (!s || !s->xwayland || !s->cursor_mgr)
        return;
    struct wlr_output *out = comp_server_primary_output(s);
    float scale = (out && out->scale > 0.0f) ? out->scale : 1.0f;
    if (fabsf(scale - s->xwayland_last_cursor_scale) < 1e-4f)
        return;

    wlr_xcursor_manager_load(s->cursor_mgr, scale);
    struct wlr_xcursor *xc = wlr_xcursor_manager_get_xcursor(s->cursor_mgr, "left_ptr", scale);
    if (!xc)
        xc = wlr_xcursor_manager_get_xcursor(s->cursor_mgr, "default", scale);
    if (!xc || xc->image_count == 0 || !xc->images[0])
        return;
    struct wlr_xcursor_image *img = xc->images[0];
    struct wlr_buffer *buf = wlr_xcursor_image_get_buffer(img);
    if (!buf)
        return;
    wlr_xwayland_set_cursor(s->xwayland, buf, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    s->xwayland_last_cursor_scale = scale;
}

static void
handle_xwayland_ready(void *owner, void *data)
{
    CompServer *s = owner;
    (void)data;
    if (!s->xwayland)
        return;
    s->xwayland_last_dpi = 0;
    s->xwayland_last_cursor_scale = 0.0f;
    wlr_xwayland_set_seat(s->xwayland, s->seat);
    set_xwayland_default_cursor(s);
    if (s->xwayland->display_name) {
        setenv("DISPLAY", s->xwayland->display_name, 1);
        wlr_log(WLR_INFO, "XWayland ready on DISPLAY=%s", s->xwayland->display_name);
    }
    comp_xwayland_update_workarea(s);
}

static void
handle_xwayland_new_surface(void *owner, void *data)
{
    CompServer *s = owner;
    struct wlr_xwayland_surface *xsurf = data;

    CompXWaylandWin *xw = talloc_zero(s, CompXWaylandWin);
    COMP_WARN_RETURN_VOID(xw != NULL);
    talloc_set_name_const(xw, "CompXWaylandWin");
    xw->server = s;
    xw->xsurf  = xsurf;
    wl_list_insert(&s->xwayland_wins, &xw->link);
    talloc_set_destructor(xw, xwayland_win_destructor);

    bool ok = comp_listen(xw, &xsurf->events.associate, handle_xsurf_associate) &&
              comp_listen(xw, &xsurf->events.dissociate, handle_xsurf_dissociate) &&
              comp_listen(xw, &xsurf->events.set_override_redirect, handle_xsurf_set_override_redirect) &&
              comp_listen(xw, &xsurf->events.request_configure, handle_xsurf_request_configure) &&
              comp_listen(xw, &xsurf->events.set_geometry, handle_xsurf_set_geometry) &&
              comp_listen(xw, &xsurf->events.request_activate, handle_xsurf_request_activate) &&
              comp_listen(xw, &xsurf->events.request_fullscreen, handle_xsurf_request_fullscreen) &&
              comp_listen(xw, &xsurf->events.request_maximize, handle_xsurf_request_maximize) &&
              comp_listen(xw, &xsurf->events.request_move, handle_xsurf_request_move) &&
              comp_listen(xw, &xsurf->events.request_resize, handle_xsurf_request_resize) &&
              comp_listen(xw, &xsurf->events.request_minimize, handle_xsurf_request_minimize) &&
              comp_listen(xw, &xsurf->events.request_close, handle_xsurf_request_close) &&
              comp_listen(xw, &xsurf->events.request_demands_attention, handle_xsurf_request_demands_attention) &&
              comp_listen(xw, &xsurf->events.set_parent, handle_xsurf_set_props) &&
              comp_listen(xw, &xsurf->events.set_size_hints, handle_xsurf_set_props) &&
              comp_listen(xw, &xsurf->events.set_window_type, handle_xsurf_set_props) &&
              comp_listen(xw, &xsurf->events.focus_in, handle_xsurf_focus_in) &&
              comp_listen(xw, &xsurf->events.grab_focus, handle_xsurf_focus_in) &&
              comp_listen(xw, &xsurf->events.set_title, handle_xsurf_set_metadata) &&
              comp_listen(xw, &xsurf->events.set_class, handle_xsurf_set_metadata) &&
              comp_listen(xw, &xsurf->events.destroy, handle_xsurf_destroy);
    if (!ok)
        talloc_free(xw);
}

void
comp_xwayland_init(CompServer *s)
{
    wl_list_init(&s->xwayland_wins);
    /* Spec §6.5.3: XWayland is disabled in --greeter-mode */
    if (s->opts.greeter_mode)
        return;
    const char *no_xw = getenv("KAJO_COMP_NO_XWAYLAND");
    if (no_xw && no_xw[0] != '\0' && no_xw[0] != '0')
        return;

    s->xwayland = wlr_xwayland_create(s->display, s->compositor, true);
    if (!s->xwayland) {
        wlr_log(WLR_INFO, "XWayland not available; continuing Wayland-only");
        return;
    }
    if (s->xwayland->display_name) {
        setenv("DISPLAY", s->xwayland->display_name, 1);
        wlr_log(WLR_INFO, "XWayland listening on DISPLAY=%s (lazy)", s->xwayland->display_name);
    }
    void *xw_ctx = talloc_named_const(s, 0, "CompXWayland listeners");
    s->xwayland->data = xw_ctx;
    if (xw_ctx) {
        comp_listen_ctx(xw_ctx, s, &s->xwayland->events.ready, handle_xwayland_ready);
        comp_listen_ctx(xw_ctx, s, &s->xwayland->events.new_surface, handle_xwayland_new_surface);
    }
}

void
comp_xwayland_finish(CompServer *s)
{
    if (s && s->xwayland) {
        s->xwayland_shutting_down = true;
        s->active_xsurf = NULL;
        s->xwayland_or_focus = NULL;
        talloc_free(s->xwayland->data);
        s->xwayland->data = NULL;
        wlr_xwayland_destroy(s->xwayland);
        s->xwayland = NULL;
        s->xwayland_last_dpi = 0;
        s->xwayland_last_cursor_scale = 0.0f;
        s->xwayland_shutting_down = false;
        unsetenv("DISPLAY");
    }
}
