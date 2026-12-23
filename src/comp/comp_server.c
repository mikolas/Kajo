/* comp_server.c — server lifecycle, scene hierarchy and protocol globals (Phase 2a + 2b). */
#include "comp_server.h"

#include "comp_log.h"
#include "core/comp_schema_keys.h"
#include "fx/comp_fx.h"

#include <errno.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <talloc.h>
#include <time.h>
#include <unistd.h>
#include <wlr/backend.h>
#include <wlr/backend/session.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>

double
comp_now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

CompWinId
comp_win_alloc_id(CompServer *s, struct CompWindow *w)
{
    COMP_WARN_RETURN(s && w, 0);
    if (!s->win_slots) {
        s->win_slots_cap = 64;
        s->win_slots = talloc_zero_array(s, struct CompWindow *, (unsigned)s->win_slots_cap);
        s->win_gens  = talloc_zero_array(s, uint32_t, (unsigned)s->win_slots_cap);
        COMP_WARN_RETURN(s->win_slots && s->win_gens, 0);
    }
    size_t slot = 0;
    for (size_t i = 1; i < s->win_slots_cap; i++) {
        if (!s->win_slots[i]) {
            slot = i;
            break;
        }
    }
    if (slot == 0) {
        size_t old_cap = s->win_slots_cap;
        size_t new_cap = old_cap * 2;
        COMP_WARN_RETURN(new_cap <= 4096, 0);
        struct CompWindow **ns = talloc_realloc(s, s->win_slots, struct CompWindow *, (unsigned)new_cap);
        COMP_WARN_RETURN(ns != NULL, 0);
        s->win_slots = ns;
        memset(ns + old_cap, 0, (new_cap - old_cap) * sizeof(*ns));
        uint32_t *ng = talloc_realloc(s, s->win_gens, uint32_t, (unsigned)new_cap);
        COMP_WARN_RETURN(ng != NULL, 0);
        memset(ng + old_cap, 0, (new_cap - old_cap) * sizeof(*ng));
        s->win_gens      = ng;
        s->win_slots_cap = new_cap;
        slot             = old_cap;
    }
    uint32_t gen = ++s->win_gens[slot];
    if (gen == 0)
        gen = ++s->win_gens[slot];
    s->win_slots[slot] = w;
    return ((uint64_t)gen << 32) | (uint32_t)slot;
}

void
comp_win_free_id(CompServer *s, CompWinId id)
{
    if (!s || id == 0 || !s->win_slots)
        return;
    uint32_t slot = (uint32_t)(id & 0xffffffffu);
    uint32_t gen  = (uint32_t)(id >> 32);
    if (slot > 0 && slot < s->win_slots_cap && s->win_gens[slot] == gen)
        s->win_slots[slot] = NULL;
}

struct CompWindow *
comp_win_from_id(const CompServer *s, CompWinId id)
{
    if (!s || id == 0 || !s->win_slots)
        return NULL;
    uint32_t slot = (uint32_t)(id & 0xffffffffu);
    uint32_t gen  = (uint32_t)(id >> 32);
    if (slot == 0 || slot >= s->win_slots_cap || s->win_gens[slot] != gen)
        return NULL;
    return s->win_slots[slot];
}

static int
handle_terminate_signal(int sig, void *data)
{
    CompServer *s = data;
    wlr_log(WLR_INFO, "signal %d: shutting down", sig);
    comp_server_terminate(s, 0);
    return 0;
}

void
comp_server_terminate(CompServer *s, int exit_status)
{
    s->exit_status = exit_status;
    wl_display_terminate(s->display);
}

bool
comp_sd_notify(const char *state)
{
    if (!state || !*state)
        return false;
    const char *sock_path = getenv("NOTIFY_SOCKET");
    if (!sock_path || !*sock_path)
        return false;
    if (sock_path[0] != '/' && sock_path[0] != '@')
        return false;

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    size_t path_len = strlen(sock_path);
    if (path_len >= sizeof(addr.sun_path)) {
        close(fd);
        return false;
    }
    memcpy(addr.sun_path, sock_path, path_len);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len + 1);
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';
        addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + path_len);
    }

    ssize_t wr = sendto(fd, state, strlen(state), MSG_NOSIGNAL | MSG_DONTWAIT,
                        (const struct sockaddr *)&addr, addr_len);
    close(fd);
    return wr == (ssize_t)strlen(state);
}

static int
watchdog_interval_ms(void)
{
    const char *env_ms = getenv("KAJO_WATCHDOG_MS");
    if (env_ms && *env_ms) {
        int v = atoi(env_ms);
        if (v >= 10 && v <= 60000)
            return v;
    }
    const char *wd_usec = getenv("WATCHDOG_USEC");
    if (wd_usec && *wd_usec) {
        long long us = atoll(wd_usec);
        if (us >= 300000) {
            int ms = (int)(us / 3000);
            if (ms >= 100 && ms <= 60000)
                return ms;
        }
    }
    return 3000; /* Default 3s heartbeat for WatchdogSec=10 (spec §6.4) */
}

static int
handle_watchdog_timer(void *data)
{
    CompServer *s = data;
    if (!s)
        return 0;
    comp_sd_notify("WATCHDOG=1");
    if (s->watchdog_timer)
        wl_event_source_timer_update(s->watchdog_timer, watchdog_interval_ms());
    return 0;
}

static struct wlr_renderer *
create_server_renderer(const CompServer *s)
{
    /* Spec §1.1 & §6.5.3: force the Vulkan renderer in normal/session mode unless
     * WLR_RENDERER is explicitly set (e.g. headless CI) or --greeter-mode is active. */
    bool forced_vk = false;
    if (!s->opts.greeter_mode && !getenv("WLR_RENDERER")) {
        setenv("WLR_RENDERER", "vulkan", 1);
        forced_vk = true;
    }
    struct wlr_renderer *r = wlr_renderer_autocreate(s->backend);
    if (forced_vk)
        unsetenv("WLR_RENDERER");
    return r;
}

static void handle_renderer_lost(void *owner, void *data);

static bool
attach_renderer_lost_listener(CompServer *s)
{
    talloc_free(s->renderer_lost_ctx);
    s->renderer_lost_ctx = NULL;
    if (!s->renderer)
        return false;
    s->renderer_lost_ctx = talloc_named_const(s, 0, "CompServer renderer_lost_ctx");
    if (!s->renderer_lost_ctx)
        return false;
    return comp_listen_ctx(s->renderer_lost_ctx, s, &s->renderer->events.lost, handle_renderer_lost);
}

bool
comp_server_recover_gpu(CompServer *s)
{
    COMP_WARN_RETURN(s && s->backend, false);
    if (s->gpu_recovery_idle) {
        wl_event_source_remove(s->gpu_recovery_idle);
        s->gpu_recovery_idle = NULL;
    }
    wlr_log(WLR_ERROR, "GPU renderer lost (VK_ERROR_DEVICE_LOST); recreating renderer, allocator, and output swapchains");

    struct wlr_renderer *new_renderer = create_server_renderer(s);
    if (!new_renderer) {
        wlr_log(WLR_ERROR, "GPU recovery failed: could not recreate renderer");
        return false;
    }
    struct wlr_allocator *new_allocator = wlr_allocator_autocreate(s->backend, new_renderer);
    if (!new_allocator) {
        wlr_log(WLR_ERROR, "GPU recovery failed: could not recreate allocator");
        wlr_renderer_destroy(new_renderer);
        return false;
    }

    /* Detach old renderer lost listener before destroying the old renderer */
    talloc_free(s->renderer_lost_ctx);
    s->renderer_lost_ctx = NULL;

    struct wlr_allocator *old_allocator = s->allocator;
    struct wlr_renderer  *old_renderer  = s->renderer;
    s->renderer  = new_renderer;
    s->allocator = new_allocator;
    s->gpu_recovery_count++;

    if (s->compositor)
        wlr_compositor_set_renderer(s->compositor, new_renderer);

    CompOutput *o;
    wl_list_for_each(o, &s->outputs, link) {
        if (o->wlr_output)
            wlr_output_init_render(o->wlr_output, new_allocator, new_renderer);
    }

    /* Destroy any per-window capture sources and FX shaders bound to old_renderer
     * before freeing old_allocator/old_renderer; FX shaders are recreated against new_renderer. */
    comp_window_destroy_capture_sources(s);
    comp_fx_renderer_lost(s);

    if (old_allocator)
        wlr_allocator_destroy(old_allocator);
    if (old_renderer)
        wlr_renderer_destroy(old_renderer);

    attach_renderer_lost_listener(s);
    comp_output_apply_config(s);
    comp_server_schedule_frames(s);
    wlr_log(WLR_INFO, "GPU renderer recovery succeeded (recovery #%u)", s->gpu_recovery_count);
    return true;
}

static void
handle_gpu_recovery_idle(void *data)
{
    CompServer *s = data;
    if (!s)
        return;
    s->gpu_recovery_idle = NULL;
    comp_server_recover_gpu(s);
}

static void
handle_renderer_lost(void *owner, void *data)
{
    CompServer *s = owner;
    (void)data;
    if (!s || !s->loop || s->gpu_recovery_idle)
        return;
    s->gpu_recovery_idle = wl_event_loop_add_idle(s->loop, handle_gpu_recovery_idle, s);
}

static void
handle_session_active(void *owner, void *data)
{
    CompServer *s = owner;
    (void)data;
    if (!s || !s->session)
        return;
    bool active = s->session->active;
    if (!active) {
        comp_input_disarm_all_repeats(s);
        comp_input_cancel_all_touches(s);
        comp_window_end_grab(s);
        if (s->drag_active)
            comp_drag_end(s, (uint32_t)(comp_now_sec() * 1000.0), true);
        comp_switcher_cancel(s);
        comp_screenshot_cancel(s);
        comp_lock_idle_on_session_active(s, false);
    } else {
        comp_lock_idle_on_session_active(s, true);
        comp_output_update_vrr(s);
        comp_output_update_hdr_auto(s);
        comp_server_schedule_frames(s);
    }
}

static int
server_destructor(CompServer *s)
{
    /* Teardown order: clients first (their surfaces reference our scene), then
     * the scene, then the objects the scene and outputs render with. Child
     * talloc contexts (outputs, windows, input devices) are freed after this
     * function returns; by then their wlroots objects are gone and their
     * destroy handlers have already freed them, so nothing is left to unlink. */
    comp_ipc_finish(s);
    comp_xwayland_finish(s);
    talloc_free(s->switcher);
    s->switcher = NULL;
    talloc_free(s->overview);
    s->overview = NULL;
    talloc_free(s->screenshot);
    s->screenshot = NULL;
    if (s->display)
        wl_display_destroy_clients(s->display);
    /* Unlink every listener on backend/cursor/seat/xdg_shell signals before those
     * objects go: wlroots asserts that listener lists are empty on destroy. */
    talloc_free(s->listeners);
    s->listeners = NULL;
    talloc_free(s->renderer_lost_ctx);
    s->renderer_lost_ctx = NULL;
    if (s->watchdog_timer) {
        comp_sd_notify("STOPPING=1");
        wl_event_source_remove(s->watchdog_timer);
        s->watchdog_timer = NULL;
    }
    if (s->greeter_dpms_timer) {
        wl_event_source_remove(s->greeter_dpms_timer);
        s->greeter_dpms_timer = NULL;
    }
    if (s->gpu_recovery_idle) {
        wl_event_source_remove(s->gpu_recovery_idle);
        s->gpu_recovery_idle = NULL;
    }
    comp_fx_transition_cancel_all(s);
    if (s->scene) {
        wlr_scene_node_destroy(&s->scene->tree.node);
        s->scene = NULL;
    }
    if (s->cursor_mgr)
        wlr_xcursor_manager_destroy(s->cursor_mgr);
    if (s->cursor)
        wlr_cursor_destroy(s->cursor);
    for (size_t i = 0; i < sizeof(s->signal_sources) / sizeof(s->signal_sources[0]); i++) {
        if (s->signal_sources[i])
            wl_event_source_remove(s->signal_sources[i]);
    }
    if (s->backend)
        wlr_backend_destroy(s->backend);       /* emits output/input destroy signals */
    if (s->display)
        wl_display_destroy(s->display);         /* destroys globals, compositor textures, seat, layout */
    comp_fx_finish(s);
    if (s->allocator)
        wlr_allocator_destroy(s->allocator);
    if (s->renderer)
        wlr_renderer_destroy(s->renderer);
    comp_binds_free(s->binds);
    comp_rules_free(s->rules);
    comp_chooser_state_finish(&s->chooser_state);
    comp_config_free(s->config);
    comp_motion_free(s->motion);
    comp_layout_free(s->layout);
    return 0;
}

static bool
create_globals(CompServer *s)
{
    if (!wlr_renderer_init_wl_shm(s->renderer, s->display))
        return false;
    if (wlr_renderer_get_drm_fd(s->renderer) >= 0 &&
        wlr_renderer_get_texture_formats(s->renderer, WLR_BUFFER_CAP_DMABUF) != NULL) {
        struct wlr_linux_dmabuf_v1 *dmabuf =
            wlr_linux_dmabuf_v1_create_with_renderer(s->display, 5, s->renderer);
        if (!dmabuf)
            return false;
        wlr_scene_set_linux_dmabuf_v1(s->scene, dmabuf);
    }
    s->compositor = wlr_compositor_create(s->display, 6, s->renderer);
    return s->compositor &&
           wlr_subcompositor_create(s->display) &&
           wlr_data_device_manager_create(s->display) &&
           wlr_primary_selection_v1_device_manager_create(s->display) &&
           wlr_viewporter_create(s->display) &&
           wlr_single_pixel_buffer_manager_v1_create(s->display) &&
           wlr_fractional_scale_manager_v1_create(s->display, 1) &&
           wlr_presentation_create(s->display, s->backend, 2);
}

static bool
create_scene_layers(CompServer *s)
{
    s->tree_background = wlr_scene_tree_create(&s->scene->tree);
    s->tree_bottom     = wlr_scene_tree_create(&s->scene->tree);
    s->tree_tiled      = wlr_scene_tree_create(&s->scene->tree);
    s->tree_floating   = wlr_scene_tree_create(&s->scene->tree);
    s->tree_top         = wlr_scene_tree_create(&s->scene->tree);
    s->tree_fullscreen  = wlr_scene_tree_create(&s->scene->tree);
    s->tree_xwayland_or = wlr_scene_tree_create(&s->scene->tree);
    s->tree_overlay     = wlr_scene_tree_create(&s->scene->tree);
    s->tree_lock        = wlr_scene_tree_create(&s->scene->tree);
    return s->tree_background && s->tree_bottom && s->tree_tiled &&
           s->tree_floating && s->tree_top && s->tree_fullscreen &&
           s->tree_xwayland_or && s->tree_overlay && s->tree_lock;
}

CompServer *
comp_server_create(const CompServerOptions *opts)
{
    CompServer *s = talloc_zero(NULL, CompServer);
    if (!s)
        return NULL;
    talloc_set_name_const(s, "CompServer");
    talloc_set_destructor(s, server_destructor);
    s->opts = *opts;
    if (!s->opts.mod_mask)
        s->opts.mod_mask = COMP_MOD_SUPER;
    const char *host_wl = getenv("WAYLAND_DISPLAY");
    s->nested_at_startup = (host_wl != NULL && *host_wl != '\0');
    wl_list_init(&s->outputs);
    wl_list_init(&s->keyboards);
    wl_list_init(&s->input_devs);
    wl_list_init(&s->windows);
    comp_touch_tracker_init(&s->touch_tracker, 300.0, 188.0);
    comp_chooser_state_init(&s->chooser_state, s->opts.greeter_mode ? "" : NULL);
    if (!s->opts.greeter_mode)
        (void)comp_chooser_state_load(&s->chooser_state);
    s->listeners = talloc_named_const(s, 0, "CompServer listeners");
    if (!s->listeners)
        goto fail;

    CompLayoutConfig lcfg;
    comp_layout_config_defaults(&lcfg);
    s->layout = comp_layout_new(&lcfg);
    CompMotionConfig mcfg;
    comp_motion_config_defaults(&mcfg);
    s->motion = comp_motion_new(&mcfg);
    if (!s->layout || !s->motion)
        goto fail;

    s->display = wl_display_create();
    if (!s->display)
        goto fail;
    s->loop = wl_display_get_event_loop(s->display);

    s->backend = wlr_backend_autocreate(s->loop, &s->session);
    if (!s->backend) {
        wlr_log(WLR_ERROR, "could not create a backend");
        goto fail;
    }
    if (s->session)
        comp_listen_ctx(s->listeners, s, &s->session->events.active, handle_session_active);
    s->renderer = create_server_renderer(s);
    if (!s->renderer) {
        wlr_log(WLR_ERROR, "could not create a renderer");
        goto fail;
    }
    attach_renderer_lost_listener(s);
    s->allocator = wlr_allocator_autocreate(s->backend, s->renderer);
    if (!s->allocator) {
        wlr_log(WLR_ERROR, "could not create an allocator");
        goto fail;
    }
    s->scene = wlr_scene_create();
    s->output_layout = wlr_output_layout_create(s->display);
    if (!s->scene || !s->output_layout || !create_scene_layers(s))
        goto fail;
    /* comp_xwayland_sync_stacking() authoritatively manages X11 stacking
     * (including hidden/unfocused windows); disable wlroots's per-frame
     * scene restacking so scroll animations do not emit spurious X11
     * ConfigureNotify events. */
    s->scene->restack_xwayland_surfaces = false;
    s->scene_layout = wlr_scene_attach_output_layout(s->scene, s->output_layout);
    if (!s->scene_layout)
        goto fail;
    if (!create_globals(s)) {
        wlr_log(WLR_ERROR, "could not create protocol globals");
        goto fail;
    }
    if (!comp_fx_init(s))
        goto fail;

    s->seat = wlr_seat_create(s->display, "seat0");
    s->cursor = wlr_cursor_create();
    s->cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
    if (!s->seat || !s->cursor || !s->cursor_mgr)
        goto fail;
    wlr_cursor_attach_output_layout(s->cursor, s->output_layout);

    comp_output_init(s);
    comp_window_init(s);
    comp_layer_init(s);
    comp_lock_idle_init(s);
    comp_protocols_init(s);
    comp_xwayland_init(s);
    comp_input_init(s);
    comp_spawn_init(s);
    comp_switcher_init(s);
    comp_overview_init(s);
    comp_screenshot_init(s);
    comp_ipc_init(s);
    if (!comp_server_reload_config(s) && s->opts.greeter_mode &&
        s->opts.config_path && *s->opts.config_path) {
        goto fail;
    }

    s->signal_sources[0] = wl_event_loop_add_signal(s->loop, SIGINT, handle_terminate_signal, s);
    s->signal_sources[1] = wl_event_loop_add_signal(s->loop, SIGTERM, handle_terminate_signal, s);
    if (!s->signal_sources[0] || !s->signal_sources[1])
        wlr_log(WLR_ERROR, "cannot watch SIGINT/SIGTERM");
    return s;

fail:
    talloc_free(s);
    return NULL;
}

bool
comp_server_start(CompServer *s)
{
    s->socket = wl_display_add_socket_auto(s->display);
    if (!s->socket) {
        wlr_log(WLR_ERROR, "could not add a Wayland socket");
        return false;
    }
    if (!wlr_backend_start(s->backend)) {
        wlr_log(WLR_ERROR, "could not start the backend");
        return false;
    }
    setenv("WAYLAND_DISPLAY", s->socket, 1);
    if (!s->opts.greeter_mode) {
        setenv("XDG_CURRENT_DESKTOP", "kajo", 1);
        setenv("XDG_SESSION_DESKTOP", "kajo", 1);
        setenv("XDG_SESSION_TYPE", "wayland", 1);
    }
    wlr_log(WLR_INFO, "kajo-comp running on WAYLAND_DISPLAY=%s", s->socket);

    if (s->opts.session_mode && !s->opts.greeter_mode) {
        if (!getenv("KAJO_COMP_NO_DBUS_ENV")) {
            const char *const dbus_argv[] = {
                "dbus-update-activation-environment", "--systemd",
                "WAYLAND_DISPLAY", "DISPLAY", "KAJO_COMP_SOCKET",
                "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE",
                NULL,
            };
            int pid = comp_spawn(s, dbus_argv);
            /* When launched directly (not via kajo-comp.service), bring up
             * graphical-session.target once dbus-update-activation-environment
             * exits cleanly so Requisite=graphical-session.target user units
             * (portals, session daemons) can activate. */
            if (pid > 0 && !getenv("NOTIFY_SOCKET"))
                s->dbus_env_pid = pid;
        }
        comp_sd_notify("READY=1");
        s->watchdog_timer = wl_event_loop_add_timer(s->loop, handle_watchdog_timer, s);
        if (s->watchdog_timer)
            wl_event_source_timer_update(s->watchdog_timer, watchdog_interval_ms());
    }
    if (s->opts.startup_argv && s->opts.startup_argv[0]) {
        s->startup_pid = comp_spawn(s, s->opts.startup_argv);
        if (s->startup_pid < 0) {
            wlr_log(WLR_ERROR, "could not start '%s'", s->opts.startup_argv[0]);
            s->startup_pid = 0;
            if (s->opts.exit_with_startup)
                return false;
        }
    } else if (s->opts.session_mode && !s->opts.greeter_mode && s->config) {
        for (size_t i = 0; i < s->config->n_autostart; i++) {
            char *const *argv = s->config->autostart[i];
            if (argv && argv[0])
                comp_spawn(s, (const char *const *)argv);
        }
    }
    return true;
}

void
comp_server_run(CompServer *s)
{
    wl_display_run(s->display);
}

void
comp_server_destroy(CompServer *s)
{
    talloc_free(s);
}

char *
comp_server_resolve_config_dir(void *talloc_ctx, const CompServerOptions *opts)
{
    if (opts && opts->config_path && *opts->config_path) {
        struct stat st;
        if (stat(opts->config_path, &st) == 0 && S_ISDIR(st.st_mode))
            return talloc_strdup(talloc_ctx, opts->config_path);
        char *tmp = strdup(opts->config_path);
        if (!tmp)
            return NULL;
        char *dir = dirname(tmp);
        char *res = talloc_strdup(talloc_ctx, dir);
        free(tmp);
        return res;
    }
    const char *env_cfg = getenv("KAJO_CONFIG_DIR");
    if (env_cfg && *env_cfg)
        return talloc_strdup(talloc_ctx, env_cfg);
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg)
        return talloc_asprintf(talloc_ctx, "%s/kajo", xdg);
    const char *home = getenv("HOME");
    if (home && *home)
        return talloc_asprintf(talloc_ctx, "%s/.config/kajo", home);
    return talloc_strdup(talloc_ctx, "/etc/kajo");
}

static bool
defaults_dir_has_comp_toml(const char *dir)
{
    if (!dir || !*dir)
        return false;
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, COMP_CFG_FILE_COMP);
    if (n <= 0 || (size_t)n >= sizeof(path))
        return false;
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static char *
resolve_defaults_dir(void *talloc_ctx)
{
    const char *env = getenv("KAJO_DEFAULTS_DIR");
    if (!env || !*env)
        env = getenv("KAJO_COMP_DEFAULTS_DIR");
    if (env && *env)
        return talloc_strdup(talloc_ctx, env);

    const char *xdg_data = getenv("XDG_DATA_HOME");
    if (xdg_data && *xdg_data) {
        char *cand = talloc_asprintf(talloc_ctx, "%s/kajo/defaults", xdg_data);
        if (defaults_dir_has_comp_toml(cand))
            return cand;
        talloc_free(cand);
    } else {
        const char *home = getenv("HOME");
        if (home && *home) {
            char *cand = talloc_asprintf(talloc_ctx, "%s/.local/share/kajo/defaults", home);
            if (defaults_dir_has_comp_toml(cand))
                return cand;
            talloc_free(cand);
        }
    }

    const char *xdg_dirs = getenv("XDG_DATA_DIRS");
    if (!xdg_dirs || !*xdg_dirs)
        xdg_dirs = "/usr/local/share:/usr/share";
    char *dirs_dup = strdup(xdg_dirs);
    if (dirs_dup) {
        char *saveptr = NULL;
        for (char *tok = strtok_r(dirs_dup, ":", &saveptr); tok; tok = strtok_r(NULL, ":", &saveptr)) {
            if (!*tok)
                continue;
            char *cand = talloc_asprintf(talloc_ctx, "%s/kajo/defaults", tok);
            if (defaults_dir_has_comp_toml(cand)) {
                free(dirs_dup);
                return cand;
            }
            talloc_free(cand);
        }
        free(dirs_dup);
    }
    return NULL;
}

bool
comp_server_reload_config(CompServer *s)
{
    if (!s)
        return false;

    CompDiagList diag = {0};
    CompConfig *cfg = NULL;

    if (s->opts.greeter_mode) {
        cfg = comp_config_load_greeter(s->opts.config_path, s->opts.mod_mask, &diag);
    } else {
        void *tmp = talloc_new(s);
        char *defaults_dir = resolve_defaults_dir(tmp);
        char *dir = comp_server_resolve_config_dir(tmp, &s->opts);

        if (s->opts.config_path && *s->opts.config_path) {
            struct stat st;
            bool is_dir = (stat(s->opts.config_path, &st) == 0 && S_ISDIR(st.st_mode));
            if (is_dir)
                cfg = comp_config_load_dir(s->opts.config_path, defaults_dir, NULL, s->opts.mod_mask, &diag);
            else
                cfg = comp_config_load_dir(dir, defaults_dir, s->opts.config_path, s->opts.mod_mask, &diag);
        } else {
            cfg = comp_config_load_dir(dir, defaults_dir, NULL, s->opts.mod_mask, &diag);
        }
        talloc_free(tmp);
    }

    for (size_t i = 0; i < diag.n; i++)
        wlr_log(WLR_ERROR, "config: %s", diag.msgs[i] ? diag.msgs[i] : "<unknown>");
    comp_diag_clear(&diag);

    if (!cfg) {
        wlr_log(WLR_ERROR, "configuration reload failed; retaining active configuration");
        return false;
    }

    if (!s->opts.greeter_mode) {
        for (size_t i = 0; i < cfg->n_env; i++) {
            if (cfg->env[i].key && cfg->env[i].value)
                setenv(cfg->env[i].key, cfg->env[i].value, 1);
        }
    }

    if (s->layout)
        comp_layout_set_config(s->layout, &cfg->layout);
    if (s->motion)
        comp_motion_set_config(s->motion, &cfg->motion);

    if (!s->opts.greeter_mode) {
        comp_binds_free(s->binds);
        s->binds = cfg->binds;
        cfg->binds = NULL;

        comp_rules_free(s->rules);
        s->rules = cfg->rules;
        cfg->rules = NULL;
    }

    comp_output_invalidate_changed_rules(s, s->config, cfg);
    comp_config_free(s->config);
    s->config = cfg;
    comp_fx_config_apply(s, s->config);

    if (!cfg->xwayland_enabled && s->xwayland) {
        comp_xwayland_finish(s);
        comp_overview_on_layout_changed(s);
    } else if (cfg->xwayland_enabled && !s->xwayland) {
        comp_xwayland_init(s);
        if (s->xwayland && s->socket && s->opts.session_mode && !s->opts.greeter_mode &&
            !getenv("KAJO_COMP_NO_DBUS_ENV")) {
            const char *const dbus_argv[] = {
                "dbus-update-activation-environment", "--systemd", "DISPLAY", NULL,
            };
            comp_spawn(s, dbus_argv);
        }
    }
    comp_xwayland_update_workarea(s);

    comp_input_apply_config(s);
    comp_output_apply_config(s);
    comp_window_reapply_rules(s);
    comp_layer_arrange(s);
    comp_window_relayout(s);
    comp_ipc_ensure_socket(s);
    return true;
}
