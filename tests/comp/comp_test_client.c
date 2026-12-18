/* comp_test_client — minimal Wayland client used by the kajo-comp tests.
 *
 * Usage: comp-test-client globals IFACE...   exit 0 iff every IFACE is advertised
 *        comp-test-client churn N            N sequential connect/roundtrip/disconnect cycles
 *        comp-test-client windows N          map N xdg_toplevels (+ decoration + popup + fullscreen)
 * Exit status: 0 ok, 1 missing global / protocol error, 2 usage, 3 cannot connect.
 */
#include "ext-session-lock-v1-client-protocol.h"
#include "input-method-unstable-v2-client-protocol.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

typedef struct {
    char **want;
    int    n_want;
    int   *seen;
} GlobalsCheck;

static void
on_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version)
{
    (void)reg; (void)name; (void)version;
    GlobalsCheck *c = data;
    for (int i = 0; i < c->n_want; i++)
        if (strcmp(c->want[i], iface) == 0)
            c->seen[i] = 1;
}

static void
on_global_remove(void *data, struct wl_registry *reg, uint32_t name)
{
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener k_registry = { on_global, on_global_remove };

static int
check_globals(char **want, int n)
{
    struct wl_display *d = wl_display_connect(NULL);
    if (!d) {
        fprintf(stderr, "comp-test-client: cannot connect\n");
        return 3;
    }
    GlobalsCheck c = { want, n, calloc((size_t)n, sizeof(int)) };
    if (!c.seen) {
        wl_display_disconnect(d);
        return 1;
    }
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_registry, &c);
    int rc = wl_display_roundtrip(d) < 0 ? 1 : 0;
    for (int i = 0; i < n && rc == 0; i++) {
        if (!c.seen[i]) {
            fprintf(stderr, "comp-test-client: missing global %s\n", want[i]);
            rc = 1;
        }
    }
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    free(c.seen);
    return rc;
}

static int
churn(int n)
{
    for (int i = 0; i < n; i++) {
        struct wl_display *d = wl_display_connect(NULL);
        if (!d)
            return 3;
        struct wl_registry *reg = wl_display_get_registry(d);
        int rc = wl_display_roundtrip(d);
        wl_registry_destroy(reg);
        wl_display_disconnect(d);
        if (rc < 0)
            return 1;
    }
    return 0;
}

/* ── Phase 2b window & popup test ── */

typedef struct {
    struct wl_compositor                     *compositor;
    struct xdg_wm_base                       *wm_base;
    struct zxdg_decoration_manager_v1        *dec_mgr;
    struct wp_single_pixel_buffer_manager_v1 *spb_mgr;
    struct wp_viewporter                     *viewporter;
} WinEnv;

typedef struct {
    struct wl_surface                 *surface;
    struct xdg_surface                *xdg_surface;
    struct xdg_toplevel               *toplevel;
    struct zxdg_toplevel_decoration_v1 *dec;
    struct wp_viewport                *viewport;
    int32_t                            cfg_w;
    int32_t                            cfg_h;
    uint32_t                           dec_mode;
    bool                               configured;
    bool                               has_buffer;
} TestWin;

typedef struct {
    struct wl_surface  *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_popup   *popup;
    bool                configured;
} TestPopup;

static void
wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener k_wm_base_listener = { wm_base_ping };

static void
on_win_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    WinEnv *e = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        e->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        e->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 6 ? ver : 6);
        xdg_wm_base_add_listener(e->wm_base, &k_wm_base_listener, e);
    } else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0) {
        e->dec_mgr = wl_registry_bind(reg, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_single_pixel_buffer_manager_v1_interface.name) == 0) {
        e->spb_mgr = wl_registry_bind(reg, name, &wp_single_pixel_buffer_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        e->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    }
}

static const struct wl_registry_listener k_win_reg_listener = { on_win_global, on_global_remove };

static void
xdg_surf_configure(void *data, struct xdg_surface *xs, uint32_t serial)
{
    TestWin *w = data;
    xdg_surface_ack_configure(xs, serial);
    w->configured = true;
    if (w->has_buffer && w->viewport && w->cfg_w > 0 && w->cfg_h > 0) {
        wp_viewport_set_destination(w->viewport, w->cfg_w, w->cfg_h);
        wl_surface_damage_buffer(w->surface, 0, 0, 1, 1);
        wl_surface_commit(w->surface);
    }
}

static const struct xdg_surface_listener k_xdg_surf_listener = { xdg_surf_configure };

static void
toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t width, int32_t height,
                   struct wl_array *states)
{
    (void)tl; (void)states;
    TestWin *w = data;
    w->cfg_w = width;
    w->cfg_h = height;
}

static void
toplevel_close(void *data, struct xdg_toplevel *tl)
{
    (void)data; (void)tl;
}

static void
toplevel_configure_bounds(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h)
{
    (void)data; (void)tl; (void)w; (void)h;
}

static void
toplevel_wm_capabilities(void *data, struct xdg_toplevel *tl, struct wl_array *caps)
{
    (void)data; (void)tl; (void)caps;
}

static const struct xdg_toplevel_listener k_toplevel_listener = {
    toplevel_configure,
    toplevel_close,
    toplevel_configure_bounds,
    toplevel_wm_capabilities,
};

static void
dec_configure(void *data, struct zxdg_toplevel_decoration_v1 *dec, uint32_t mode)
{
    (void)dec;
    TestWin *w = data;
    w->dec_mode = mode;
}

static const struct zxdg_toplevel_decoration_v1_listener k_dec_listener = { dec_configure };

static void
popup_xdg_configure(void *data, struct xdg_surface *xs, uint32_t serial)
{
    TestPopup *p = data;
    xdg_surface_ack_configure(xs, serial);
    p->configured = true;
}

static const struct xdg_surface_listener k_popup_xdg_listener = { popup_xdg_configure };

static void
popup_configure(void *data, struct xdg_popup *popup, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)data; (void)popup; (void)x; (void)y; (void)w; (void)h;
}

static void
popup_done(void *data, struct xdg_popup *popup)
{
    (void)data; (void)popup;
}

static void
popup_repositioned(void *data, struct xdg_popup *popup, uint32_t token)
{
    (void)data; (void)popup; (void)token;
}

static const struct xdg_popup_listener k_popup_listener = {
    popup_configure,
    popup_done,
    popup_repositioned,
};

static int
test_windows(int n)
{
    if (n <= 0 || n > 64)
        return 2;

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    WinEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_win_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.wm_base ||
        !env.dec_mgr || !env.spb_mgr) {
        fprintf(stderr, "comp-test-client: missing window globals\n");
        wl_registry_destroy(reg);
        wl_display_disconnect(d);
        return 1;
    }

    TestWin *wins = calloc((size_t)n, sizeof(TestWin));
    if (!wins)
        return 1;

    /* Create N toplevels (window[n-1] is a child dialog of window[0] when n >= 2) */
    for (int i = 0; i < n; i++) {
        wins[i].surface = wl_compositor_create_surface(env.compositor);
        wins[i].xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, wins[i].surface);
        xdg_surface_add_listener(wins[i].xdg_surface, &k_xdg_surf_listener, &wins[i]);
        wins[i].toplevel = xdg_surface_get_toplevel(wins[i].xdg_surface);
        xdg_toplevel_add_listener(wins[i].toplevel, &k_toplevel_listener, &wins[i]);
        xdg_toplevel_set_app_id(wins[i].toplevel, "org.kajo.TestClient");
        xdg_toplevel_set_title(wins[i].toplevel, "Kajo Test Window");
        if (i == n - 1 && n >= 2)
            xdg_toplevel_set_parent(wins[i].toplevel, wins[0].toplevel);

        wins[i].dec = zxdg_decoration_manager_v1_get_toplevel_decoration(env.dec_mgr, wins[i].toplevel);
        zxdg_toplevel_decoration_v1_add_listener(wins[i].dec, &k_dec_listener, &wins[i]);
        zxdg_toplevel_decoration_v1_set_mode(wins[i].dec, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);

        wl_surface_commit(wins[i].surface);
    }

    /* Roundtrip for initial configure + server-side decoration mode */
    if (wl_display_roundtrip(d) < 0)
        return 1;

    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, 0x111111ffu, 0x111111ffu, 0x111111ffu, 0xffffffffu);

    for (int i = 0; i < n; i++) {
        if (!wins[i].configured ||
            wins[i].dec_mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE) {
            fprintf(stderr, "comp-test-client: window %d not initially configured (dec_mode=%u)\n",
                    i, wins[i].dec_mode);
            return 1;
        }
        wl_surface_attach(wins[i].surface, buf, 0, 0);
        wl_surface_damage_buffer(wins[i].surface, 0, 0, 1, 1);
        wl_surface_commit(wins[i].surface);
    }

    /* Roundtrip so compositor maps all windows, runs CompLayout + CompMotion, and sends size configures */
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    for (int i = 0; i < n; i++) {
        if (wins[i].cfg_w <= 0 || wins[i].cfg_h <= 0) {
            fprintf(stderr, "comp-test-client: window %d did not receive positive configure size (%dx%d)\n",
                    i, wins[i].cfg_w, wins[i].cfg_h);
            return 1;
        }
    }

    /* Exercise fullscreen + maximize + popup on wins[0] */
    xdg_toplevel_set_fullscreen(wins[0].toplevel, NULL);
    xdg_toplevel_set_maximized(wins[0].toplevel);

    struct xdg_positioner *pos = xdg_wm_base_create_positioner(env.wm_base);
    xdg_positioner_set_size(pos, 120, 80);
    xdg_positioner_set_anchor_rect(pos, 10, 10, 50, 20);
    xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_BOTTOM_LEFT);
    xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);

    TestPopup pop = {0};
    pop.surface = wl_compositor_create_surface(env.compositor);
    pop.xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, pop.surface);
    xdg_surface_add_listener(pop.xdg_surface, &k_popup_xdg_listener, &pop);
    pop.popup = xdg_surface_get_popup(pop.xdg_surface, wins[0].xdg_surface, pos);
    xdg_popup_add_listener(pop.popup, &k_popup_listener, &pop);
    xdg_positioner_destroy(pos);
    wl_surface_commit(pop.surface);

    if (wl_display_roundtrip(d) < 0 || !pop.configured) {
        fprintf(stderr, "comp-test-client: popup did not configure\n");
        return 1;
    }

    xdg_popup_destroy(pop.popup);
    xdg_surface_destroy(pop.xdg_surface);
    wl_surface_destroy(pop.surface);

    xdg_toplevel_unset_fullscreen(wins[0].toplevel);
    xdg_toplevel_unset_maximized(wins[0].toplevel);
    if (wl_display_roundtrip(d) < 0)
        return 1;

    for (int i = n - 1; i >= 0; i--) {
        zxdg_toplevel_decoration_v1_destroy(wins[i].dec);
        xdg_toplevel_destroy(wins[i].toplevel);
        xdg_surface_destroy(wins[i].xdg_surface);
        wl_surface_destroy(wins[i].surface);
    }
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    if (env.viewporter)
        wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    zxdg_decoration_manager_v1_destroy(env.dec_mgr);
    xdg_wm_base_destroy(env.wm_base);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    free(wins);
    return 0;
}

/* ── Phase 2c layer-shell & session-lock test ── */

typedef struct {
    struct wl_compositor                     *compositor;
    struct wl_output                         *output;
    struct xdg_wm_base                       *wm_base;
    struct zwlr_layer_shell_v1               *layer_shell;
    struct ext_session_lock_manager_v1       *lock_mgr;
    struct wp_single_pixel_buffer_manager_v1 *spb_mgr;
    struct wp_viewporter                     *viewporter;
} ShellEnv;

typedef struct {
    uint32_t width;
    uint32_t height;
    bool     configured;
} LayerState;

typedef struct {
    uint32_t width;
    uint32_t height;
    bool     locked;
    bool     finished;
    bool     surf_configured;
} LockState;

static void
on_shell_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    ShellEnv *e = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        e->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !e->output) {
        e->output = wl_registry_bind(reg, name, &wl_output_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        e->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 6 ? ver : 6);
        xdg_wm_base_add_listener(e->wm_base, &k_wm_base_listener, e);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        e->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, ext_session_lock_manager_v1_interface.name) == 0) {
        e->lock_mgr = wl_registry_bind(reg, name, &ext_session_lock_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_single_pixel_buffer_manager_v1_interface.name) == 0) {
        e->spb_mgr = wl_registry_bind(reg, name, &wp_single_pixel_buffer_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        e->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    }
}

static const struct wl_registry_listener k_shell_reg_listener = { on_shell_global, on_global_remove };

static void
layer_surf_configure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial,
                     uint32_t width, uint32_t height)
{
    LayerState *st = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    st->width = width;
    st->height = height;
    st->configured = true;
}

static void
layer_surf_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
    (void)data; (void)ls;
}

static const struct zwlr_layer_surface_v1_listener k_layer_surf_listener = {
    layer_surf_configure,
    layer_surf_closed,
};

static void
lock_locked(void *data, struct ext_session_lock_v1 *lock)
{
    (void)lock;
    LockState *st = data;
    st->locked = true;
}

static void
lock_finished(void *data, struct ext_session_lock_v1 *lock)
{
    (void)lock;
    LockState *st = data;
    st->finished = true;
}

static const struct ext_session_lock_v1_listener k_lock_listener = {
    lock_locked,
    lock_finished,
};

static void
lock_surf_configure(void *data, struct ext_session_lock_surface_v1 *ls, uint32_t serial,
                    uint32_t width, uint32_t height)
{
    LockState *st = data;
    ext_session_lock_surface_v1_ack_configure(ls, serial);
    st->width = width;
    st->height = height;
    st->surf_configured = true;
}

static const struct ext_session_lock_surface_v1_listener k_lock_surf_listener = {
    lock_surf_configure,
};

static int
test_shell(void)
{
    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    ShellEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_shell_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.output ||
        !env.wm_base || !env.layer_shell || !env.lock_mgr || !env.spb_mgr || !env.viewporter) {
        fprintf(stderr, "comp-test-client: missing shell globals\n");
        return 1;
    }

    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, 0x111111ffu, 0x111111ffu, 0x111111ffu, 0xffffffffu);

    /* 1. Map a tiled window and record its full-height configure */
    TestWin win = {0};
    win.surface = wl_compositor_create_surface(env.compositor);
    win.xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, win.surface);
    xdg_surface_add_listener(win.xdg_surface, &k_xdg_surf_listener, &win);
    win.toplevel = xdg_surface_get_toplevel(win.xdg_surface);
    xdg_toplevel_add_listener(win.toplevel, &k_toplevel_listener, &win);
    wl_surface_commit(win.surface);
    if (wl_display_roundtrip(d) < 0 || !win.configured)
        return 1;
    wl_surface_attach(win.surface, buf, 0, 0);
    wl_surface_damage_buffer(win.surface, 0, 0, 1, 1);
    wl_surface_commit(win.surface);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;
    int32_t base_h = win.cfg_h;
    if (base_h <= 0) {
        fprintf(stderr, "comp-test-client: invalid initial window height %d\n", base_h);
        return 1;
    }

    /* 2. Map a top panel layer surface with exclusive_zone = 36 */
    LayerState lst = {0};
    struct wl_surface *lsurf_wl = wl_compositor_create_surface(env.compositor);
    struct zwlr_layer_surface_v1 *lsurf = zwlr_layer_shell_v1_get_layer_surface(
        env.layer_shell, lsurf_wl, env.output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "kajo-panel");
    zwlr_layer_surface_v1_add_listener(lsurf, &k_layer_surf_listener, &lst);
    zwlr_layer_surface_v1_set_size(lsurf, 0, 36);
    zwlr_layer_surface_v1_set_anchor(lsurf,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(lsurf, 36);
    wl_surface_commit(lsurf_wl);
    if (wl_display_roundtrip(d) < 0 || !lst.configured || lst.height != 36) {
        fprintf(stderr, "comp-test-client: layer surface failed initial configure (h=%u)\n", lst.height);
        return 1;
    }
    wl_surface_attach(lsurf_wl, buf, 0, 0);
    wl_surface_damage_buffer(lsurf_wl, 0, 0, 1, 1);
    wl_surface_commit(lsurf_wl);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    if (win.cfg_h != base_h - 36) {
        fprintf(stderr, "comp-test-client: exclusive_zone=36 did not shrink window height (%d -> %d)\n",
                base_h, win.cfg_h);
        return 1;
    }

    /* 3. Lock session via ext-session-lock-v1, attach lock surface buffer, then unlock */
    LockState lock_st = {0};
    struct ext_session_lock_v1 *lock = ext_session_lock_manager_v1_lock(env.lock_mgr);
    ext_session_lock_v1_add_listener(lock, &k_lock_listener, &lock_st);
    struct wl_surface *lock_wl = wl_compositor_create_surface(env.compositor);
    struct ext_session_lock_surface_v1 *lock_surf =
        ext_session_lock_v1_get_lock_surface(lock, lock_wl, env.output);
    ext_session_lock_surface_v1_add_listener(lock_surf, &k_lock_surf_listener, &lock_st);
    for (int i = 0; i < 25 && (!lock_st.locked || !lock_st.surf_configured); i++) {
        if (i > 0) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 2000000L };
            nanosleep(&ts, NULL);
        }
        if (wl_display_roundtrip(d) < 0)
            return 1;
    }
    if (!lock_st.locked || !lock_st.surf_configured ||
        lock_st.width == 0 || lock_st.height == 0) {
        fprintf(stderr, "comp-test-client: session lock failed (locked=%d surf_cfg=%d %ux%u)\n",
                lock_st.locked, lock_st.surf_configured, lock_st.width, lock_st.height);
        return 1;
    }
    struct wp_viewport *lock_vp = wp_viewporter_get_viewport(env.viewporter, lock_wl);
    wp_viewport_set_destination(lock_vp, (int32_t)lock_st.width, (int32_t)lock_st.height);
    wl_surface_attach(lock_wl, buf, 0, 0);
    wl_surface_damage_buffer(lock_wl, 0, 0, 1, 1);
    wl_surface_commit(lock_wl);
    if (wl_display_roundtrip(d) < 0)
        return 1;

    /* Verify screen-capture globals are hidden from clients while locked */
    {
        char *cap_ifaces[] = { "zwlr_screencopy_manager_v1" };
        int seen = 0;
        GlobalsCheck gc = { cap_ifaces, 1, &seen };
        struct wl_display *d2 = wl_display_connect(NULL);
        if (!d2)
            return 1;
        struct wl_registry *r2 = wl_display_get_registry(d2);
        wl_registry_add_listener(r2, &k_registry, &gc);
        int rrc = wl_display_roundtrip(d2);
        wl_registry_destroy(r2);
        wl_display_disconnect(d2);
        if (rrc < 0 || seen != 0) {
            fprintf(stderr, "comp-test-client: zwlr_screencopy_manager_v1 leaked while locked\n");
            return 1;
        }
    }

    wp_viewport_destroy(lock_vp);
    ext_session_lock_surface_v1_destroy(lock_surf);
    wl_surface_destroy(lock_wl);
    ext_session_lock_v1_unlock_and_destroy(lock);
    if (wl_display_roundtrip(d) < 0)
        return 1;

    zwlr_layer_surface_v1_destroy(lsurf);
    wl_surface_destroy(lsurf_wl);
    xdg_toplevel_destroy(win.toplevel);
    xdg_surface_destroy(win.xdg_surface);
    wl_surface_destroy(win.surface);
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    ext_session_lock_manager_v1_destroy(env.lock_mgr);
    zwlr_layer_shell_v1_destroy(env.layer_shell);
    xdg_wm_base_destroy(env.wm_base);
    wl_output_destroy(env.output);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

static int
test_hold_windows(int n, const char *ready_file)
{
    if (n <= 0 || n > 16 || !ready_file)
        return 2;

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    WinEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_win_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.wm_base ||
        !env.dec_mgr || !env.spb_mgr || !env.viewporter) {
        return 1;
    }

    TestWin *wins = calloc((size_t)n, sizeof(TestWin));
    if (!wins)
        return 1;

    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, 0x224488ffu, 0x3366ccffu, 0x4488ffffu, 0xffffffffu);

    for (int i = 0; i < n; i++) {
        char title[64];
        snprintf(title, sizeof(title), "Kajo Test Window %d", i + 1);
        wins[i].surface = wl_compositor_create_surface(env.compositor);
        wins[i].viewport = wp_viewporter_get_viewport(env.viewporter, wins[i].surface);
        wins[i].xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, wins[i].surface);
        xdg_surface_add_listener(wins[i].xdg_surface, &k_xdg_surf_listener, &wins[i]);
        wins[i].toplevel = xdg_surface_get_toplevel(wins[i].xdg_surface);
        xdg_toplevel_add_listener(wins[i].toplevel, &k_toplevel_listener, &wins[i]);
        xdg_toplevel_set_app_id(wins[i].toplevel, "org.kajo.TestClient");
        xdg_toplevel_set_title(wins[i].toplevel, title);
        wins[i].dec = zxdg_decoration_manager_v1_get_toplevel_decoration(env.dec_mgr, wins[i].toplevel);
        zxdg_toplevel_decoration_v1_add_listener(wins[i].dec, &k_dec_listener, &wins[i]);
        wl_surface_commit(wins[i].surface);
    }

    if (wl_display_roundtrip(d) < 0)
        return 1;

    for (int i = 0; i < n; i++) {
        int32_t w = wins[i].cfg_w > 0 ? wins[i].cfg_w : 400;
        int32_t h = wins[i].cfg_h > 0 ? wins[i].cfg_h : 300;
        wp_viewport_set_destination(wins[i].viewport, w, h);
        wl_surface_attach(wins[i].surface, buf, 0, 0);
        wl_surface_damage_buffer(wins[i].surface, 0, 0, 1, 1);
        wl_surface_commit(wins[i].surface);
    }

    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    for (int i = 0; i < n; i++) {
        if (wins[i].cfg_w > 0 && wins[i].cfg_h > 0) {
            wp_viewport_set_destination(wins[i].viewport, wins[i].cfg_w, wins[i].cfg_h);
            wl_surface_commit(wins[i].surface);
        }
    }
    if (wl_display_roundtrip(d) < 0)
        return 1;

    FILE *fp = fopen(ready_file, "w");
    if (fp) {
        fputs("ready\n", fp);
        fclose(fp);
    }

    while (access(ready_file, F_OK) == 0) {
        if (wl_display_dispatch_pending(d) < 0 || wl_display_flush(d) < 0)
            break;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
        nanosleep(&ts, NULL);
    }

    for (int i = n - 1; i >= 0; i--) {
        wp_viewport_destroy(wins[i].viewport);
        zxdg_toplevel_decoration_v1_destroy(wins[i].dec);
        xdg_toplevel_destroy(wins[i].toplevel);
        xdg_surface_destroy(wins[i].xdg_surface);
        wl_surface_destroy(wins[i].surface);
    }
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    zxdg_decoration_manager_v1_destroy(env.dec_mgr);
    xdg_wm_base_destroy(env.wm_base);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    free(wins);
    return 0;
}

typedef struct {
    struct wl_compositor                     *compositor;
    struct wl_seat                           *seat;
    struct xdg_wm_base                       *wm_base;
    struct wp_single_pixel_buffer_manager_v1 *spb_mgr;
    struct wp_viewporter                     *viewporter;
    struct zwp_virtual_keyboard_manager_v1   *vkbd_mgr;
    struct zwp_input_method_manager_v2       *im_mgr;
} RogueEnv;

static void
on_rogue_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    RogueEnv *e = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        e->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        e->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        e->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 6 ? ver : 6);
        xdg_wm_base_add_listener(e->wm_base, &k_wm_base_listener, e);
    } else if (strcmp(iface, wp_single_pixel_buffer_manager_v1_interface.name) == 0) {
        e->spb_mgr = wl_registry_bind(reg, name, &wp_single_pixel_buffer_manager_v1_interface, 1);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        e->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        e->vkbd_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    } else if (strcmp(iface, zwp_input_method_manager_v2_interface.name) == 0) {
        e->im_mgr = wl_registry_bind(reg, name, &zwp_input_method_manager_v2_interface, 1);
    }
}

static const struct wl_registry_listener k_rogue_reg_listener = { on_rogue_global, on_global_remove };

static int
test_rogue(const char *ready_file)
{
    if (!ready_file)
        return 2;

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    RogueEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_rogue_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.seat || !env.wm_base ||
        !env.spb_mgr || !env.viewporter || !env.vkbd_mgr || !env.im_mgr) {
        return 1;
    }

    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, 0x112233ffu, 0x445566ffu, 0x778899ffu, 0xffffffffu);

    /* 1. Rapid rogue surface churn: 25 toplevels created and immediately destroyed mid-flight */
    for (int i = 0; i < 25; i++) {
        struct wl_surface *s = wl_compositor_create_surface(env.compositor);
        struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(env.wm_base, s);
        struct xdg_toplevel *top = xdg_surface_get_toplevel(xs);
        xdg_toplevel_set_app_id(top, "org.kajo.RogueChurn");
        xdg_toplevel_set_title(top, "Transient");
        if (i % 2 == 0)
            wl_surface_commit(s);
        xdg_toplevel_destroy(top);
        xdg_surface_destroy(xs);
        wl_surface_destroy(s);
    }
    if (wl_display_roundtrip(d) < 0)
        return 1;

    /* 2. Virtual keyboard + input-method v2 exercise */
    struct zwp_virtual_keyboard_v1 *vkbd =
        zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(env.vkbd_mgr, env.seat);
    struct zwp_input_method_v2 *im =
        zwp_input_method_manager_v2_get_input_method(env.im_mgr, env.seat);

    struct xkb_context *xctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *kmap = xctx ? xkb_keymap_new_from_names(xctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    char *kmap_str = kmap ? xkb_keymap_get_as_string(kmap, XKB_KEYMAP_FORMAT_TEXT_V1) : NULL;
    if (kmap_str) {
        size_t klen = strlen(kmap_str) + 1;
        char tmpl[] = "/tmp/kajo-vkbd-XXXXXX";
        int kfd = mkstemp(tmpl);
        if (kfd >= 0) {
            unlink(tmpl);
            if (write(kfd, kmap_str, klen) == (ssize_t)klen) {
                zwp_virtual_keyboard_v1_keymap(vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, kfd, (uint32_t)klen);
                zwp_virtual_keyboard_v1_modifiers(vkbd, 0, 0, 0, 0);
                zwp_virtual_keyboard_v1_key(vkbd, 10, 30 /* KEY_A */, WL_KEYBOARD_KEY_STATE_PRESSED);
                zwp_virtual_keyboard_v1_key(vkbd, 20, 30 /* KEY_A */, WL_KEYBOARD_KEY_STATE_RELEASED);
            }
            close(kfd);
        }
        free(kmap_str);
    }
    if (kmap) xkb_keymap_unref(kmap);
    if (xctx) xkb_context_unref(xctx);

    zwp_input_method_v2_commit_string(im, "hei");
    zwp_input_method_v2_commit(im, 1);

    /* 3. Map two persistent windows:
     *    - win[0]: app_id="firefox", starts title="Browser" (tiled), then mutates to "Picture-in-Picture"
     *    - win[1]: app_id="org.kajo.Oversized", sets a 8192-byte title with UTF-8 'ä' (0xC3 0xA4) at 511..512 */
    TestWin wins[2] = {0};
    for (int i = 0; i < 2; i++) {
        wins[i].surface = wl_compositor_create_surface(env.compositor);
        wins[i].viewport = wp_viewporter_get_viewport(env.viewporter, wins[i].surface);
        wins[i].xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, wins[i].surface);
        xdg_surface_add_listener(wins[i].xdg_surface, &k_xdg_surf_listener, &wins[i]);
        wins[i].toplevel = xdg_surface_get_toplevel(wins[i].xdg_surface);
        xdg_toplevel_add_listener(wins[i].toplevel, &k_toplevel_listener, &wins[i]);
        if (i == 0) {
            xdg_toplevel_set_app_id(wins[i].toplevel, "firefox");
            xdg_toplevel_set_title(wins[i].toplevel, "Browser");
        } else {
            xdg_toplevel_set_app_id(wins[i].toplevel, "org.kajo.Oversized");
            xdg_toplevel_set_title(wins[i].toplevel, "Short");
        }
        wl_surface_commit(wins[i].surface);
    }
    if (wl_display_roundtrip(d) < 0)
        return 1;

    for (int i = 0; i < 2; i++) {
        wp_viewport_set_destination(wins[i].viewport, 400, 300);
        wl_surface_attach(wins[i].surface, buf, 0, 0);
        wl_surface_damage_buffer(wins[i].surface, 0, 0, 1, 1);
        wl_surface_commit(wins[i].surface);
    }
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    /* Mutate win[0] title to trigger dynamic floating rule, and win[1] to 2048-byte string */
    xdg_toplevel_set_title(wins[0].toplevel, "Picture-in-Picture");
    xdg_toplevel_move(wins[0].toplevel, env.seat, 1u);
    xdg_toplevel_resize(wins[0].toplevel, env.seat, 1u, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT);
    char *huge = malloc(2049);
    if (!huge)
        return 1;
    memset(huge, 'X', 2048);
    /* Place 2-byte UTF-8 'ä' (0xC3 0xA4) straddling index 511..512 */
    huge[511] = (char)0xC3;
    huge[512] = (char)0xA4;
    huge[2048] = '\0';
    xdg_toplevel_set_title(wins[1].toplevel, huge);
    free(huge);

    if (wl_display_roundtrip(d) < 0)
        return 1;

    FILE *fp = fopen(ready_file, "w");
    if (fp) {
        fputs("ready\n", fp);
        fclose(fp);
    }

    while (access(ready_file, F_OK) == 0) {
        if (wl_display_dispatch_pending(d) < 0 || wl_display_flush(d) < 0)
            break;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
        nanosleep(&ts, NULL);
    }

    for (int i = 1; i >= 0; i--) {
        wp_viewport_destroy(wins[i].viewport);
        xdg_toplevel_destroy(wins[i].toplevel);
        xdg_surface_destroy(wins[i].xdg_surface);
        wl_surface_destroy(wins[i].surface);
    }
    zwp_input_method_v2_destroy(im);
    zwp_virtual_keyboard_v1_destroy(vkbd);
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    zwp_input_method_manager_v2_destroy(env.im_mgr);
    zwp_virtual_keyboard_manager_v1_destroy(env.vkbd_mgr);
    wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    xdg_wm_base_destroy(env.wm_base);
    wl_seat_destroy(env.seat);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

static uint32_t
scale_u8_u32(uint8_t v)
{
    return (uint32_t)v * 0x01010101u;
}

static bool
parse_rgba_hex(const char *s, uint32_t *r, uint32_t *g, uint32_t *b, uint32_t *a)
{
    unsigned int ur = 0, ug = 0, ub = 0, ua = 0;
    if (!s || strlen(s) != 8 || sscanf(s, "%02x%02x%02x%02x", &ur, &ug, &ub, &ua) != 4)
        return false;
    *r = scale_u8_u32((uint8_t)ur);
    *g = scale_u8_u32((uint8_t)ug);
    *b = scale_u8_u32((uint8_t)ub);
    *a = scale_u8_u32((uint8_t)ua);
    return true;
}

static void
wait_ready_loop(struct wl_display *d, const char *ready_file)
{
    FILE *fp = fopen(ready_file, "w");
    if (fp) {
        fputs("ready\n", fp);
        fclose(fp);
    }
    int fd = wl_display_get_fd(d);
    while (access(ready_file, F_OK) == 0) {
        while (wl_display_prepare_read(d) != 0) {
            if (wl_display_dispatch_pending(d) < 0)
                return;
        }
        wl_display_flush(d);
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int prc = poll(&pfd, 1, 10);
        if (prc > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            if (wl_display_read_events(d) < 0)
                return;
            if (wl_display_dispatch_pending(d) < 0)
                return;
        } else {
            wl_display_cancel_read(d);
            if (prc < 0)
                return;
        }
    }
}

static int
test_fx_layer(const char *layer_name, const char *ns, int w, int h,
              int margin_top, int margin_left, const char *rgba_hex, const char *ready_file)
{
    uint32_t r = 0, g = 0, b = 0, a = 0;
    if (!parse_rgba_hex(rgba_hex, &r, &g, &b, &a) || !ready_file)
        return 2;

    enum zwlr_layer_shell_v1_layer layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
    bool full_bg = false;
    if (strcmp(layer_name, "background") == 0) {
        layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
        full_bg = true;
    } else if (strcmp(layer_name, "bottom") == 0) {
        layer = ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
    } else if (strcmp(layer_name, "top") == 0) {
        layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
    } else if (strcmp(layer_name, "overlay") == 0) {
        layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
    } else {
        return 2;
    }

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    ShellEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_shell_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.layer_shell ||
        !env.spb_mgr || !env.viewporter) {
        return 1;
    }

    struct wl_surface *surf = wl_compositor_create_surface(env.compositor);
    struct wp_viewport *vp = wp_viewporter_get_viewport(env.viewporter, surf);
    struct zwlr_layer_surface_v1 *ls = zwlr_layer_shell_v1_get_layer_surface(
        env.layer_shell, surf, env.output, layer, ns);
    LayerState st = {0};
    zwlr_layer_surface_v1_add_listener(ls, &k_layer_surf_listener, &st);
    if (full_bg) {
        zwlr_layer_surface_v1_set_size(ls, 0, 0);
        zwlr_layer_surface_v1_set_anchor(ls,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(ls, -1);
    } else {
        zwlr_layer_surface_v1_set_size(ls, (uint32_t)w, (uint32_t)h);
        zwlr_layer_surface_v1_set_anchor(ls,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
        zwlr_layer_surface_v1_set_margin(ls, margin_top, 0, 0, margin_left);
        zwlr_layer_surface_v1_set_exclusive_zone(ls, 0);
    }
    wl_surface_commit(surf);
    if (wl_display_roundtrip(d) < 0 || !st.configured)
        return 1;

    uint32_t dw = st.width > 0 ? st.width : (uint32_t)w;
    uint32_t dh = st.height > 0 ? st.height : (uint32_t)h;
    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, r, g, b, a);
    wp_viewport_set_destination(vp, (int32_t)dw, (int32_t)dh);
    wl_surface_attach(surf, buf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, 1, 1);
    wl_surface_commit(surf);
    if (wl_display_roundtrip(d) < 0)
        return 1;

    wait_ready_loop(d, ready_file);

    wp_viewport_destroy(vp);
    zwlr_layer_surface_v1_destroy(ls);
    wl_surface_destroy(surf);
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);
    if (env.output)
        wl_output_destroy(env.output);
    wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    if (env.lock_mgr)
        ext_session_lock_manager_v1_destroy(env.lock_mgr);
    if (env.wm_base)
        xdg_wm_base_destroy(env.wm_base);
    zwlr_layer_shell_v1_destroy(env.layer_shell);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

static int
test_fx_win(const char *app_id, int w, int h, const char *rgba_hex, const char *ready_file,
            int pop_x, int pop_y, int pop_w, int pop_h)
{
    uint32_t r = 0, g = 0, b = 0, a = 0;
    if (!parse_rgba_hex(rgba_hex, &r, &g, &b, &a) || w <= 0 || h <= 0 || !ready_file)
        return 2;

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    WinEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_win_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.wm_base ||
        !env.spb_mgr || !env.viewporter) {
        return 1;
    }

    TestWin win = {0};
    win.surface = wl_compositor_create_surface(env.compositor);
    win.viewport = wp_viewporter_get_viewport(env.viewporter, win.surface);
    win.xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, win.surface);
    xdg_surface_add_listener(win.xdg_surface, &k_xdg_surf_listener, &win);
    win.toplevel = xdg_surface_get_toplevel(win.xdg_surface);
    xdg_toplevel_add_listener(win.toplevel, &k_toplevel_listener, &win);
    xdg_toplevel_set_app_id(win.toplevel, app_id);
    xdg_toplevel_set_title(win.toplevel, app_id);
    if (env.dec_mgr) {
        win.dec = zxdg_decoration_manager_v1_get_toplevel_decoration(env.dec_mgr, win.toplevel);
        zxdg_toplevel_decoration_v1_add_listener(win.dec, &k_dec_listener, &win);
    }
    wl_surface_commit(win.surface);
    if (wl_display_roundtrip(d) < 0)
        return 1;

    int32_t dw = win.cfg_w > 0 ? win.cfg_w : w;
    int32_t dh = win.cfg_h > 0 ? win.cfg_h : h;
    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.spb_mgr, r, g, b, a);
    wp_viewport_set_destination(win.viewport, dw, dh);
    wl_surface_attach(win.surface, buf, 0, 0);
    wl_surface_damage_buffer(win.surface, 0, 0, 1, 1);
    wl_surface_commit(win.surface);
    win.has_buffer = true;
    if (wl_display_roundtrip(d) < 0)
        return 1;

    TestPopup pop = {0};
    struct wp_viewport *pop_vp = NULL;
    struct wl_buffer *pbuf = NULL;
    if (pop_w > 0 && pop_h > 0) {
        struct xdg_positioner *pos = xdg_wm_base_create_positioner(env.wm_base);
        xdg_positioner_set_size(pos, pop_w, pop_h);
        xdg_positioner_set_anchor_rect(pos, 0, 0, 1, 1);
        xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_LEFT);
        xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
        xdg_positioner_set_offset(pos, pop_x, pop_y);
        pop.surface = wl_compositor_create_surface(env.compositor);
        pop_vp = wp_viewporter_get_viewport(env.viewporter, pop.surface);
        pop.xdg_surface = xdg_wm_base_get_xdg_surface(env.wm_base, pop.surface);
        xdg_surface_add_listener(pop.xdg_surface, &k_popup_xdg_listener, &pop);
        pop.popup = xdg_surface_get_popup(pop.xdg_surface, win.xdg_surface, pos);
        xdg_popup_add_listener(pop.popup, &k_popup_listener, &pop);
        xdg_positioner_destroy(pos);
        wl_surface_commit(pop.surface);
        if (wl_display_roundtrip(d) < 0 || !pop.configured)
            return 1;
        pbuf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
            env.spb_mgr, scale_u8_u32(0x10), scale_u8_u32(0x60), scale_u8_u32(0x20), scale_u8_u32(0xff));
        wp_viewport_set_destination(pop_vp, pop_w, pop_h);
        wl_surface_attach(pop.surface, pbuf, 0, 0);
        wl_surface_damage_buffer(pop.surface, 0, 0, 1, 1);
        wl_surface_commit(pop.surface);
        if (wl_display_roundtrip(d) < 0)
            return 1;
    }

    wait_ready_loop(d, ready_file);

    if (pop.popup) {
        wp_viewport_destroy(pop_vp);
        xdg_popup_destroy(pop.popup);
        xdg_surface_destroy(pop.xdg_surface);
        wl_surface_destroy(pop.surface);
        if (pbuf)
            wl_buffer_destroy(pbuf);
    }
    wp_viewport_destroy(win.viewport);
    if (win.dec)
        zxdg_toplevel_decoration_v1_destroy(win.dec);
    xdg_toplevel_destroy(win.toplevel);
    xdg_surface_destroy(win.xdg_surface);
    wl_surface_destroy(win.surface);
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    if (env.dec_mgr)
        zxdg_decoration_manager_v1_destroy(env.dec_mgr);
    xdg_wm_base_destroy(env.wm_base);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

typedef struct {
    struct wl_seat                         *seat;
    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
} VkbdEnv;

static void
on_vkbd_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    (void)ver;
    VkbdEnv *e = data;
    if (strcmp(iface, wl_seat_interface.name) == 0) {
        e->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        e->vkbd_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}

static const struct wl_registry_listener k_vkbd_reg_listener = { on_vkbd_global, on_global_remove };

static uint32_t
vkbd_mods_from_spec(struct xkb_keymap *kmap, const char *mods_spec)
{
    if (!kmap || !mods_spec || strcmp(mods_spec, "none") == 0)
        return 0;
    uint32_t mask = 0;
    const char *p = mods_spec;
    while (*p) {
        const char *sep = strpbrk(p, "+,");
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        const char *xkb_name = NULL;
        if (len == 5 && strncmp(p, "shift", 5) == 0)
            xkb_name = XKB_MOD_NAME_SHIFT;
        else if (len == 4 && strncmp(p, "ctrl", 4) == 0)
            xkb_name = XKB_MOD_NAME_CTRL;
        else if (len == 3 && strncmp(p, "alt", 3) == 0)
            xkb_name = XKB_MOD_NAME_ALT;
        else if ((len == 3 && strncmp(p, "mod", 3) == 0) ||
                 (len == 5 && strncmp(p, "super", 5) == 0) ||
                 (len == 4 && strncmp(p, "logo", 4) == 0))
            xkb_name = XKB_MOD_NAME_LOGO;
        if (xkb_name) {
            xkb_mod_index_t idx = xkb_keymap_mod_get_index(kmap, xkb_name);
            if (idx != XKB_MOD_INVALID && idx < 32)
                mask |= (1u << idx);
        }
        if (!sep)
            break;
        p = sep + 1;
    }
    return mask;
}

static int
test_vkbd_hold(const char *mods_spec, int keycode, int hold_ms)
{
    if (!mods_spec || keycode <= 0 || hold_ms < 0)
        return 2;

    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    VkbdEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_vkbd_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.seat || !env.vkbd_mgr) {
        if (env.vkbd_mgr)
            zwp_virtual_keyboard_manager_v1_destroy(env.vkbd_mgr);
        if (env.seat)
            wl_seat_destroy(env.seat);
        wl_registry_destroy(reg);
        wl_display_disconnect(d);
        return 1;
    }

    int rc = 1;
    struct zwp_virtual_keyboard_v1 *vkbd =
        zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(env.vkbd_mgr, env.seat);
    struct xkb_context *xctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *kmap =
        xctx ? xkb_keymap_new_from_names(xctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    char *kmap_str = kmap ? xkb_keymap_get_as_string(kmap, XKB_KEYMAP_FORMAT_TEXT_V1) : NULL;
    if (vkbd && kmap && kmap_str) {
        size_t klen = strlen(kmap_str) + 1;
        char tmpl[] = "/tmp/kajo-vkbd-XXXXXX";
        int kfd = mkstemp(tmpl);
        if (kfd >= 0) {
            unlink(tmpl);
            if (write(kfd, kmap_str, klen) == (ssize_t)klen) {
                zwp_virtual_keyboard_v1_keymap(vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                               kfd, (uint32_t)klen);
                uint32_t depressed = vkbd_mods_from_spec(kmap, mods_spec);
                zwp_virtual_keyboard_v1_modifiers(vkbd, depressed, 0, 0, 0);
                if (wl_display_roundtrip(d) >= 0) {
                    zwp_virtual_keyboard_v1_key(vkbd, 10, (uint32_t)keycode,
                                                WL_KEYBOARD_KEY_STATE_PRESSED);
                    if (wl_display_roundtrip(d) >= 0) {
                        int remaining = hold_ms;
                        bool ok = true;
                        while (remaining > 0) {
                            int slice = remaining > 10 ? 10 : remaining;
                            struct timespec ts = {
                                .tv_sec = slice / 1000,
                                .tv_nsec = (long)(slice % 1000) * 1000000L,
                            };
                            nanosleep(&ts, NULL);
                            remaining -= slice;
                            if (wl_display_dispatch_pending(d) < 0 || wl_display_flush(d) < 0) {
                                ok = false;
                                break;
                            }
                        }
                        if (ok) {
                            zwp_virtual_keyboard_v1_key(vkbd, 10u + (uint32_t)hold_ms,
                                                        (uint32_t)keycode,
                                                        WL_KEYBOARD_KEY_STATE_RELEASED);
                            zwp_virtual_keyboard_v1_modifiers(vkbd, 0, 0, 0, 0);
                            if (wl_display_roundtrip(d) >= 0)
                                rc = 0;
                        }
                    }
                }
            }
            close(kfd);
        }
    }

    free(kmap_str);
    if (kmap)
        xkb_keymap_unref(kmap);
    if (xctx)
        xkb_context_unref(xctx);
    if (vkbd)
        zwp_virtual_keyboard_v1_destroy(vkbd);
    wl_display_roundtrip(d);
    zwp_virtual_keyboard_manager_v1_destroy(env.vkbd_mgr);
    wl_seat_destroy(env.seat);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return rc;
}

static int
test_lock_hold(const char *ready_file, const char *unlock_file)
{
    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    ShellEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_shell_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || !env.compositor || !env.lock_mgr || !env.spb_mgr) {
        fprintf(stderr, "comp-test-client: lock-hold missing globals\n");
        return 1;
    }

    LockState lock_st = {0};
    struct ext_session_lock_v1 *lock = ext_session_lock_manager_v1_lock(env.lock_mgr);
    ext_session_lock_v1_add_listener(lock, &k_lock_listener, &lock_st);

    struct wl_surface *lock_wl = NULL;
    struct ext_session_lock_surface_v1 *lock_surf = NULL;
    struct wp_viewport *lock_vp = NULL;
    struct wl_buffer *buf = NULL;
    if (env.output) {
        lock_wl = wl_compositor_create_surface(env.compositor);
        lock_surf = ext_session_lock_v1_get_lock_surface(lock, lock_wl, env.output);
        ext_session_lock_surface_v1_add_listener(lock_surf, &k_lock_surf_listener, &lock_st);
    }

    for (int i = 0; i < 100 && !lock_st.locked; i++) {
        if (i > 0) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
            nanosleep(&ts, NULL);
        }
        if (wl_display_roundtrip(d) < 0)
            return 1;
    }
    if (!lock_st.locked || lock_st.finished) {
        fprintf(stderr, "comp-test-client: lock-hold did not receive locked event (locked=%d finished=%d)\n",
                lock_st.locked, lock_st.finished);
        return 1;
    }

    if (lock_wl && lock_st.surf_configured && env.viewporter) {
        buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
            env.spb_mgr, 0x111111ffu, 0x111111ffu, 0x111111ffu, 0xffffffffu);
        lock_vp = wp_viewporter_get_viewport(env.viewporter, lock_wl);
        wp_viewport_set_destination(lock_vp, (int32_t)lock_st.width, (int32_t)lock_st.height);
        wl_surface_attach(lock_wl, buf, 0, 0);
        wl_surface_damage_buffer(lock_wl, 0, 0, 1, 1);
        wl_surface_commit(lock_wl);
        wl_display_roundtrip(d);
    }

    FILE *f = fopen(ready_file, "w");
    if (f) {
        fputs("locked\n", f);
        fclose(f);
    }

    for (int i = 0; i < 400; i++) {
        if (access(unlock_file, F_OK) == 0)
            break;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000L };
        nanosleep(&ts, NULL);
        if (wl_display_dispatch_pending(d) < 0 || wl_display_flush(d) < 0)
            break;
    }

    if (lock_vp)
        wp_viewport_destroy(lock_vp);
    if (lock_surf)
        ext_session_lock_surface_v1_destroy(lock_surf);
    if (lock_wl)
        wl_surface_destroy(lock_wl);
    if (buf)
        wl_buffer_destroy(buf);
    ext_session_lock_v1_unlock_and_destroy(lock);
    wl_display_roundtrip(d);

    if (env.viewporter) wp_viewporter_destroy(env.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.spb_mgr);
    ext_session_lock_manager_v1_destroy(env.lock_mgr);
    if (env.layer_shell) zwlr_layer_shell_v1_destroy(env.layer_shell);
    if (env.wm_base) xdg_wm_base_destroy(env.wm_base);
    if (env.output) wl_output_destroy(env.output);
    wl_compositor_destroy(env.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return 0;
}

typedef struct {
    ShellEnv            shell;
    struct wl_seat     *seat;
    struct wl_keyboard *kbd;
    struct wl_surface  *focused;
} ExclFocusEnv;

static void
excl_kbd_keymap(void *data, struct wl_keyboard *kbd, uint32_t fmt, int32_t fd, uint32_t size)
{
    (void)data; (void)kbd; (void)fmt; (void)size;
    close(fd);
}

static void
excl_kbd_enter(void *data, struct wl_keyboard *kbd, uint32_t serial,
               struct wl_surface *surface, struct wl_array *keys)
{
    (void)kbd; (void)serial; (void)keys;
    ExclFocusEnv *e = data;
    e->focused = surface;
}

static void
excl_kbd_leave(void *data, struct wl_keyboard *kbd, uint32_t serial, struct wl_surface *surface)
{
    (void)kbd; (void)serial;
    ExclFocusEnv *e = data;
    if (e->focused == surface)
        e->focused = NULL;
}

static void
excl_kbd_key(void *data, struct wl_keyboard *kbd, uint32_t serial,
             uint32_t time, uint32_t key, uint32_t state)
{
    (void)data; (void)kbd; (void)serial; (void)time; (void)key; (void)state;
}

static void
excl_kbd_modifiers(void *data, struct wl_keyboard *kbd, uint32_t serial,
                   uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
    (void)data; (void)kbd; (void)serial; (void)dep; (void)lat; (void)lck; (void)grp;
}

static void
excl_kbd_repeat(void *data, struct wl_keyboard *kbd, int32_t rate, int32_t delay)
{
    (void)data; (void)kbd; (void)rate; (void)delay;
}

static const struct wl_keyboard_listener k_excl_kbd_listener = {
    excl_kbd_keymap,
    excl_kbd_enter,
    excl_kbd_leave,
    excl_kbd_key,
    excl_kbd_modifiers,
    excl_kbd_repeat,
};

static void
excl_seat_caps(void *data, struct wl_seat *seat, uint32_t caps)
{
    ExclFocusEnv *e = data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !e->kbd) {
        e->kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(e->kbd, &k_excl_kbd_listener, e);
    }
}

static void
excl_seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener k_excl_seat_listener = {
    excl_seat_caps,
    excl_seat_name,
};

static void
on_excl_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    ExclFocusEnv *e = data;
    on_shell_global(&e->shell, reg, name, iface, ver);
    if (strcmp(iface, wl_seat_interface.name) == 0 && !e->seat) {
        e->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 7 ? ver : 7);
        wl_seat_add_listener(e->seat, &k_excl_seat_listener, e);
    }
}

static const struct wl_registry_listener k_excl_reg_listener = { on_excl_global, on_global_remove };

static int
test_layer_excl_destroy(void)
{
    struct wl_display *d = wl_display_connect(NULL);
    if (!d)
        return 3;

    ExclFocusEnv env = {0};
    struct wl_registry *reg = wl_display_get_registry(d);
    wl_registry_add_listener(reg, &k_excl_reg_listener, &env);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0 ||
        !env.shell.compositor || !env.shell.wm_base || !env.shell.layer_shell ||
        !env.shell.spb_mgr || !env.seat) {
        fprintf(stderr, "comp-test-client: layer-excl-destroy missing globals\n");
        return 1;
    }

    struct wl_buffer *buf = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(
        env.shell.spb_mgr, 0x223344ffu, 0x223344ffu, 0x223344ffu, 0xffffffffu);

    TestWin win = {0};
    win.surface = wl_compositor_create_surface(env.shell.compositor);
    win.xdg_surface = xdg_wm_base_get_xdg_surface(env.shell.wm_base, win.surface);
    xdg_surface_add_listener(win.xdg_surface, &k_xdg_surf_listener, &win);
    win.toplevel = xdg_surface_get_toplevel(win.xdg_surface);
    xdg_toplevel_add_listener(win.toplevel, &k_toplevel_listener, &win);
    wl_surface_commit(win.surface);
    if (wl_display_roundtrip(d) < 0 || !win.configured)
        return 1;
    wl_surface_attach(win.surface, buf, 0, 0);
    wl_surface_damage_buffer(win.surface, 0, 0, 1, 1);
    wl_surface_commit(win.surface);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    if (env.kbd && env.focused != win.surface) {
        fprintf(stderr, "comp-test-client: window did not receive initial keyboard focus\n");
        return 1;
    }

    LayerState lst = {0};
    struct wl_surface *lsurf_wl = wl_compositor_create_surface(env.shell.compositor);
    struct zwlr_layer_surface_v1 *lsurf = zwlr_layer_shell_v1_get_layer_surface(
        env.shell.layer_shell, lsurf_wl, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "kajo-launcher");
    zwlr_layer_surface_v1_add_listener(lsurf, &k_layer_surf_listener, &lst);
    zwlr_layer_surface_v1_set_size(lsurf, 200, 100);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        lsurf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    wl_surface_commit(lsurf_wl);
    if (wl_display_roundtrip(d) < 0 || !lst.configured)
        return 1;
    wl_surface_attach(lsurf_wl, buf, 0, 0);
    wl_surface_damage_buffer(lsurf_wl, 0, 0, 1, 1);
    wl_surface_commit(lsurf_wl);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    if (env.kbd && env.focused != lsurf_wl) {
        fprintf(stderr, "comp-test-client: exclusive layer surface did not acquire keyboard focus\n");
        return 1;
    }

    /* Destroy exclusive layer surface directly without unmapping first (#18 P1-12) */
    zwlr_layer_surface_v1_destroy(lsurf);
    wl_surface_destroy(lsurf_wl);
    if (wl_display_roundtrip(d) < 0 || wl_display_roundtrip(d) < 0)
        return 1;

    int rc = 0;
    if (env.kbd && env.focused != win.surface) {
        fprintf(stderr, "comp-test-client: keyboard focus was not restored after exclusive layer destroy\n");
        rc = 1;
    }

    xdg_toplevel_destroy(win.toplevel);
    xdg_surface_destroy(win.xdg_surface);
    wl_surface_destroy(win.surface);
    wl_buffer_destroy(buf);
    wl_display_roundtrip(d);

    if (env.kbd) wl_keyboard_destroy(env.kbd);
    wl_seat_destroy(env.seat);
    if (env.shell.viewporter) wp_viewporter_destroy(env.shell.viewporter);
    wp_single_pixel_buffer_manager_v1_destroy(env.shell.spb_mgr);
    if (env.shell.lock_mgr) ext_session_lock_manager_v1_destroy(env.shell.lock_mgr);
    zwlr_layer_shell_v1_destroy(env.shell.layer_shell);
    xdg_wm_base_destroy(env.shell.wm_base);
    if (env.shell.output) wl_output_destroy(env.shell.output);
    wl_compositor_destroy(env.shell.compositor);
    wl_registry_destroy(reg);
    wl_display_disconnect(d);
    return rc;
}

int
main(int argc, char *argv[])
{
    if (argc >= 3 && strcmp(argv[1], "globals") == 0)
        return check_globals(&argv[2], argc - 2);
    if (argc == 3 && strcmp(argv[1], "churn") == 0)
        return churn(atoi(argv[2]));
    if (argc == 3 && strcmp(argv[1], "windows") == 0)
        return test_windows(atoi(argv[2]));
    if (argc == 4 && strcmp(argv[1], "hold") == 0)
        return test_hold_windows(atoi(argv[2]), argv[3]);
    if (argc == 10 && strcmp(argv[1], "fx-layer") == 0) {
        return test_fx_layer(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]),
                             atoi(argv[6]), atoi(argv[7]), argv[8], argv[9]);
    }
    if ((argc == 7 || argc == 11) && strcmp(argv[1], "fx-win") == 0) {
        int px = argc == 11 ? atoi(argv[7]) : 0;
        int py = argc == 11 ? atoi(argv[8]) : 0;
        int pw = argc == 11 ? atoi(argv[9]) : 0;
        int ph = argc == 11 ? atoi(argv[10]) : 0;
        return test_fx_win(argv[2], atoi(argv[3]), atoi(argv[4]), argv[5], argv[6],
                           px, py, pw, ph);
    }
    if (argc == 3 && strcmp(argv[1], "rogue") == 0)
        return test_rogue(argv[2]);
    if (argc == 5 && strcmp(argv[1], "vkbd-hold") == 0)
        return test_vkbd_hold(argv[2], atoi(argv[3]), atoi(argv[4]));
    if (argc == 4 && strcmp(argv[1], "lock-hold") == 0)
        return test_lock_hold(argv[2], argv[3]);
    if (argc == 2 && strcmp(argv[1], "layer-excl-destroy") == 0)
        return test_layer_excl_destroy();
    if (argc == 2 && strcmp(argv[1], "shell") == 0)
        return test_shell();
    fprintf(stderr, "usage: %s globals IFACE... | churn N | windows N | hold N FILE | fx-layer ... | fx-win ... | rogue FILE | vkbd-hold MODS KEYCODE HOLD_MS | lock-hold READY UNLOCK | layer-excl-destroy | shell\n", argv[0]);
    return 2;
}
