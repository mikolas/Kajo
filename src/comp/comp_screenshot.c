/* comp_screenshot.c — Screenshot capture orchestration, GPU scene/output copy,
 * mode selection (`screenshot`, `screenshot-window`, `screenshot-screen`), and input.
 */
#include "comp_screenshot_private.h"

#include "comp_log.h"
#include "comp_scene_snapshot.h"
#include "fx/comp_fx.h"

#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <talloc.h>
#include <unistd.h>
#include <wlr/render/allocator.h>
#include <wlr/render/color.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/transform.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* ── Scene subtree offscreen rendering & pixel readback ── */

static bool
screenshot_render_custom_buffer(struct wlr_render_pass *pass,
                                struct wlr_scene_node *node,
                                const struct wlr_box *dst_box,
                                const struct wlr_box *clip_box,
                                int origin_lx, int origin_ly,
                                double scale,
                                int pass_w, int pass_h,
                                void *user_data)
{
    CompServer *s = user_data;
    return comp_fx_screenshot_render_node(s, pass, node, dst_box, clip_box,
                                          origin_lx, origin_ly, scale, pass_w, pass_h);
}

static void
render_node_recursive(CompServer *s, struct wlr_render_pass *pass,
                      struct wlr_scene_node *node, int parent_lx, int parent_ly,
                      int origin_lx, int origin_ly, double scale,
                      int pass_w, int pass_h)
{
    CompSceneSnapshotOpts opts = {
        .renderer                  = s->renderer,
        .origin_lx                 = origin_lx,
        .origin_ly                 = origin_ly,
        .scale                     = scale,
        .pass_w                    = pass_w,
        .pass_h                    = pass_h,
        .ignore_disabled_subsurfaces = false,
        .apply_srgb_luminance_mult = true,
        .skip_node                 = NULL,
        .render_custom_buffer      = screenshot_render_custom_buffer,
        .user_data                 = s,
    };
    comp_scene_render_node_recursive(&opts, pass, node, parent_lx, parent_ly);
}

static const struct wlr_drm_format_set *
renderer_get_render_formats(struct wlr_renderer *r)
{
    if (!r || !r->WLR_PRIVATE.impl || !r->WLR_PRIVATE.impl->get_render_formats)
        return NULL;
    return r->WLR_PRIVATE.impl->get_render_formats(r);
}

static bool
scene_subtree_has_hdr(const struct wlr_scene_node *node)
{
    if (!node || !node->enabled)
        return false;
    if (node->type == WLR_SCENE_NODE_TREE) {
        struct wlr_scene_tree *tree = wlr_scene_tree_from_node((struct wlr_scene_node *)node);
        struct wlr_scene_node *child;
        wl_list_for_each(child, &tree->children, link) {
            if (scene_subtree_has_hdr(child))
                return true;
        }
        return false;
    }
    if (node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *sbuf = wlr_scene_buffer_from_node((struct wlr_scene_node *)node);
        if (!sbuf->buffer || sbuf->opacity <= 0.0f)
            return false;
        return sbuf->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ ||
               sbuf->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
    }
    return false;
}

static struct wlr_buffer *
allocate_offscreen_format_buffer(CompServer *s, int width, int height,
                                 const uint32_t *try_fmts, size_t n_fmts)
{
    if (!s || !s->allocator || !s->renderer || width <= 0 || height <= 0)
        return NULL;

    const struct wlr_drm_format_set *render_fmts =
        renderer_get_render_formats(s->renderer);
    const struct wlr_drm_format_set *tex_fmts =
        wlr_renderer_get_texture_formats(s->renderer, s->allocator->buffer_caps);
    if (render_fmts) {
        struct wlr_drm_format_set usable = {0};
        const struct wlr_drm_format_set *pick_set = render_fmts;
        if (tex_fmts && wlr_drm_format_set_intersect(&usable, render_fmts, tex_fmts))
            pick_set = &usable;

        for (size_t i = 0; i < n_fmts; i++) {
            if (tex_fmts && !wlr_drm_format_set_get(tex_fmts, try_fmts[i]))
                continue;
            const struct wlr_drm_format *fmt = wlr_drm_format_set_get(pick_set, try_fmts[i]);
            if (fmt) {
                struct wlr_buffer *b = wlr_allocator_create_buffer(s->allocator, width, height, fmt);
                if (b) {
                    wlr_drm_format_set_finish(&usable);
                    return b;
                }
            }
        }
        wlr_drm_format_set_finish(&usable);
    }
    return NULL;
}

static struct wlr_buffer *
allocate_offscreen_buffer(CompServer *s, int width, int height)
{
    static const uint32_t k_try_fmts[] = {
        DRM_FORMAT_ARGB8888,
        DRM_FORMAT_ABGR8888,
        DRM_FORMAT_XRGB8888,
        DRM_FORMAT_XBGR8888,
    };
    struct wlr_buffer *b = allocate_offscreen_format_buffer(
        s, width, height, k_try_fmts, sizeof(k_try_fmts) / sizeof(k_try_fmts[0]));
    if (b)
        return b;

    struct wlr_output *out = comp_server_primary_output(s);
    if (out && out->swapchain) {
        return wlr_allocator_create_buffer(s->allocator, width, height, &out->swapchain->format);
    }
    return NULL;
}

static uint8_t *
try_render_hdr_subtree_to_argb8888(CompServer *s, struct wlr_scene_node *root_node,
                                   int parent_lx, int parent_ly,
                                   int origin_lx, int origin_ly,
                                   int phys_w, int phys_h, double scale, bool opaque_bg)
{
    static const uint32_t k_hdr_fmts[] = { DRM_FORMAT_ABGR16161616F };
    struct wlr_buffer *hdr_buf = allocate_offscreen_format_buffer(s, phys_w, phys_h, k_hdr_fmts, 1);
    if (!hdr_buf)
        return NULL;

    struct wlr_render_pass *pass = comp_fx_screenshot_begin_hdr_pass(s, hdr_buf);
    if (!pass) {
        wlr_buffer_drop(hdr_buf);
        return NULL;
    }

    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
        .box        = { .x = 0, .y = 0, .width = phys_w, .height = phys_h },
        .color      = { .r = 0.0f, .g = 0.0f, .b = 0.0f, .a = opaque_bg ? 1.0f : 0.0f },
        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
    });
    render_node_recursive(s, pass, root_node, parent_lx, parent_ly,
                          origin_lx, origin_ly, scale, phys_w, phys_h);
    if (!wlr_render_pass_submit(pass)) {
        wlr_buffer_drop(hdr_buf);
        return NULL;
    }

    size_t fp16_stride = (size_t)phys_w * 8u;
    uint16_t *fp16_pixels = malloc(fp16_stride * (size_t)phys_h);
    uint8_t *argb_pixels = malloc((size_t)phys_w * 4u * (size_t)phys_h);
    bool read_ok = false;
    if (fp16_pixels && argb_pixels) {
        struct wlr_texture *tex = wlr_texture_from_buffer(s->renderer, hdr_buf);
        if (tex) {
            read_ok = wlr_texture_read_pixels(tex, &(struct wlr_texture_read_pixels_options){
                .data   = fp16_pixels,
                .format = DRM_FORMAT_ABGR16161616F,
                .stride = (uint32_t)fp16_stride,
            });
            wlr_texture_destroy(tex);
        }
    }
    wlr_buffer_drop(hdr_buf);

    if (!read_ok) {
        free(fp16_pixels);
        free(argb_pixels);
        return NULL;
    }

    comp_fx_tonemap_fp16_to_argb8888(fp16_pixels, argb_pixels, phys_w, phys_h);
    free(fp16_pixels);
    return argb_pixels;
}

static void
convert_pixels_to_argb8888(uint8_t *pixels, int width, int height, uint32_t fmt)
{
    uint32_t *p32 = (uint32_t *)(void *)pixels;
    size_t total = (size_t)width * (size_t)height;
    switch (fmt) {
    case DRM_FORMAT_ARGB8888:
        break;
    case DRM_FORMAT_XRGB8888:
        for (size_t i = 0; i < total; i++)
            p32[i] |= 0xff000000u;
        break;
    case DRM_FORMAT_ABGR8888:
        for (size_t i = 0; i < total; i++) {
            uint32_t v = p32[i];
            p32[i] = (v & 0xff00ff00u) | ((v & 0x00ff0000u) >> 16) | ((v & 0x000000ffu) << 16);
        }
        break;
    case DRM_FORMAT_XBGR8888:
        for (size_t i = 0; i < total; i++) {
            uint32_t v = p32[i];
            p32[i] = 0xff000000u | (v & 0x0000ff00u) | ((v & 0x00ff0000u) >> 16) | ((v & 0x000000ffu) << 16);
        }
        break;
    default:
        break;
    }
}

static bool
is_supported_read_format(uint32_t fmt)
{
    return fmt == DRM_FORMAT_ARGB8888 ||
           fmt == DRM_FORMAT_ABGR8888 ||
           fmt == DRM_FORMAT_XRGB8888 ||
           fmt == DRM_FORMAT_XBGR8888;
}

static uint8_t *
render_subtree_to_argb8888(CompServer *s, struct wlr_scene_node *root_node,
                           int parent_lx, int parent_ly,
                           int origin_lx, int origin_ly,
                           int logical_w, int logical_h,
                           double scale, bool opaque_bg,
                           int *out_phys_w, int *out_phys_h)
{
    if (!s || !root_node || logical_w <= 0 || logical_h <= 0)
        return NULL;
    if (!(scale > 0.0) || !isfinite(scale))
        scale = 1.0;

    int phys_w = (int)lround((double)logical_w * scale);
    int phys_h = (int)lround((double)logical_h * scale);
    if (phys_w < 1) phys_w = 1;
    if (phys_h < 1) phys_h = 1;

    if (scene_subtree_has_hdr(root_node)) {
        uint8_t *hdr_argb = try_render_hdr_subtree_to_argb8888(
            s, root_node, parent_lx, parent_ly, origin_lx, origin_ly,
            phys_w, phys_h, scale, opaque_bg);
        if (hdr_argb) {
            if (out_phys_w) *out_phys_w = phys_w;
            if (out_phys_h) *out_phys_h = phys_h;
            return hdr_argb;
        }
    }

    struct wlr_buffer *gpu_buf = allocate_offscreen_buffer(s, phys_w, phys_h);
    if (!gpu_buf)
        return NULL;

    struct wlr_render_pass *pass = comp_fx_screenshot_begin_pass(s, gpu_buf);
    if (!pass) {
        wlr_buffer_drop(gpu_buf);
        return NULL;
    }

    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
        .box        = { .x = 0, .y = 0, .width = phys_w, .height = phys_h },
        .color      = { .r = 0.0f, .g = 0.0f, .b = 0.0f, .a = opaque_bg ? 1.0f : 0.0f },
        .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
    });

    render_node_recursive(s, pass, root_node, parent_lx, parent_ly,
                          origin_lx, origin_ly, scale, phys_w, phys_h);

    if (!wlr_render_pass_submit(pass)) {
        wlr_buffer_drop(gpu_buf);
        return NULL;
    }

    size_t stride = (size_t)phys_w * 4u;
    uint8_t *pixels = malloc(stride * (size_t)phys_h);
    if (!pixels) {
        wlr_buffer_drop(gpu_buf);
        return NULL;
    }

    bool read_ok = false;
    struct wlr_texture *tex = wlr_texture_from_buffer(s->renderer, gpu_buf);
    if (tex) {
        uint32_t pref_fmt = wlr_texture_preferred_read_format(tex);
        if (is_supported_read_format(pref_fmt)) {
            read_ok = wlr_texture_read_pixels(tex, &(struct wlr_texture_read_pixels_options){
                .data   = pixels,
                .format = pref_fmt,
                .stride = (uint32_t)stride,
            });
            if (read_ok)
                convert_pixels_to_argb8888(pixels, phys_w, phys_h, pref_fmt);
        }

        if (!read_ok) {
            static const uint32_t k_fallback_fmts[] = {
                DRM_FORMAT_ARGB8888,
                DRM_FORMAT_ABGR8888,
                DRM_FORMAT_XRGB8888,
                DRM_FORMAT_XBGR8888,
            };
            for (size_t i = 0; i < sizeof(k_fallback_fmts) / sizeof(k_fallback_fmts[0]); i++) {
                uint32_t ffmt = k_fallback_fmts[i];
                if (ffmt == pref_fmt)
                    continue;
                read_ok = wlr_texture_read_pixels(tex, &(struct wlr_texture_read_pixels_options){
                    .data   = pixels,
                    .format = ffmt,
                    .stride = (uint32_t)stride,
                });
                if (read_ok) {
                    wlr_log(WLR_ERROR,
                            "screenshot texture readback used fallback format 0x%08x (preferred=0x%08x)",
                            ffmt, pref_fmt);
                    convert_pixels_to_argb8888(pixels, phys_w, phys_h, ffmt);
                    break;
                }
            }
        }
        wlr_texture_destroy(tex);
    }
    wlr_buffer_drop(gpu_buf);

    if (!read_ok) {
        free(pixels);
        return NULL;
    }

    if (out_phys_w) *out_phys_w = phys_w;
    if (out_phys_h) *out_phys_h = phys_h;
    return pixels;
}

static uint8_t *
capture_primary_output_pixels(CompServer *s, struct wlr_box *out_logical_box,
                              double *out_scale, int *out_phys_w, int *out_phys_h)
{
    struct wlr_output *out = comp_server_primary_output(s);
    if (!out || !s->scene)
        return NULL;

    struct wlr_box obox = {0};
    comp_server_output_box(s, out, &obox);
    double scale = out->scale > 0.0f ? (double)out->scale : 1.0;

    bool overlay_was_enabled = s->tree_overlay ? s->tree_overlay->node.enabled : false;
    if (s->tree_overlay)
        wlr_scene_node_set_enabled(&s->tree_overlay->node, false);

    uint8_t *pixels = render_subtree_to_argb8888(
        s, &s->scene->tree.node, 0, 0, obox.x, obox.y,
        obox.width, obox.height, scale, true, out_phys_w, out_phys_h);

    if (s->tree_overlay)
        wlr_scene_node_set_enabled(&s->tree_overlay->node, overlay_was_enabled);

    if (out_logical_box) *out_logical_box = obox;
    if (out_scale)       *out_scale       = scale;
    return pixels;
}

/* ── Lifecycle, Capture Modes & Input ── */

static int
screenshot_destructor(CompScreenshot *ss)
{
    if (ss->notify_ev) {
        wl_event_source_remove(ss->notify_ev);
        ss->notify_ev = NULL;
    }
    comp_screenshot_cleanup_pipe_writers(ss);
    if (ss->server && ss->server->scene)
        comp_screenshot_close_overlay(ss);
    else
        free(ss->frozen_pixels);

    pthread_mutex_lock(&ss->res_lock);
    ss->shutting_down = true;
    while (ss->pending_workers > 0)
        pthread_cond_wait(&ss->workers_done, &ss->res_lock);
    ScreenshotJobResult *cur = ss->res_head;
    ss->res_head = NULL;
    ss->res_tail = NULL;
    pthread_mutex_unlock(&ss->res_lock);
    if (ss->notify_fd >= 0) {
        close(ss->notify_fd);
        ss->notify_fd = -1;
    }
    while (cur) {
        ScreenshotJobResult *next = cur->next;
        free(cur->path);
        free(cur->png_bytes);
        free(cur);
        cur = next;
    }
    pthread_cond_destroy(&ss->workers_done);
    pthread_mutex_destroy(&ss->res_lock);
    return 0;
}

void
comp_screenshot_init(CompServer *s)
{
    if (!s || s->screenshot)
        return;

    CompScreenshot *ss = talloc_zero(s, CompScreenshot);
    COMP_WARN_RETURN_VOID(ss != NULL);
    talloc_set_name_const(ss, "CompScreenshot");
    ss->server    = s;
    ss->notify_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wl_list_init(&ss->pipe_writers);
    pthread_mutex_init(&ss->res_lock, NULL);
    pthread_cond_init(&ss->workers_done, NULL);
    talloc_set_destructor(ss, screenshot_destructor);

    if (ss->notify_fd >= 0 && s->loop) {
        ss->notify_ev = wl_event_loop_add_fd(
            s->loop, ss->notify_fd, WL_EVENT_READABLE, comp_screenshot_handle_worker_notify_fd, ss);
    }
    s->screenshot = ss;
}

bool
comp_screenshot_is_active(const CompServer *s)
{
    return s && s->screenshot && s->screenshot->active;
}

void
comp_screenshot_cancel(CompServer *s)
{
    if (!s || !s->screenshot || !s->screenshot->active)
        return;
    comp_screenshot_close_overlay(s->screenshot);
}

void
comp_screenshot_clamp_selection(CompScreenshot *ss)
{
    int max_w = ss->out_box.width;
    int max_h = ss->out_box.height;
    if (max_w < 1) max_w = 1;
    if (max_h < 1) max_h = 1;

    if (ss->sel_w < 1) ss->sel_w = 1;
    if (ss->sel_h < 1) ss->sel_h = 1;
    if (ss->sel_w > max_w) ss->sel_w = max_w;
    if (ss->sel_h > max_h) ss->sel_h = max_h;

    if (ss->sel_x < 0) ss->sel_x = 0;
    if (ss->sel_y < 0) ss->sel_y = 0;
    if (ss->sel_x + ss->sel_w > max_w)
        ss->sel_x = max_w - ss->sel_w;
    if (ss->sel_y + ss->sel_h > max_h)
        ss->sel_y = max_h - ss->sel_h;
}

void
comp_screenshot_confirm(CompServer *s)
{
    if (!s || !s->screenshot || !s->screenshot->active)
        return;
    CompScreenshot *ss = s->screenshot;

    comp_screenshot_clamp_selection(ss);
    int px = (int)lround((double)ss->sel_x * ss->scale);
    int py = (int)lround((double)ss->sel_y * ss->scale);
    int pw = (int)lround((double)ss->sel_w * ss->scale);
    int ph = (int)lround((double)ss->sel_h * ss->scale);

    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    if (px + pw > ss->phys_w) pw = ss->phys_w - px;
    if (py + ph > ss->phys_h) ph = ss->phys_h - py;

    uint8_t *cropped = NULL;
    if (ss->frozen_pixels && pw > 0 && ph > 0) {
        cropped = malloc((size_t)pw * (size_t)ph * 4u);
        if (cropped) {
            for (int row = 0; row < ph; row++) {
                const uint8_t *src_row =
                    ss->frozen_pixels + ((size_t)(py + row) * (size_t)ss->phys_w + (size_t)px) * 4u;
                uint8_t *dst_row = cropped + (size_t)row * (size_t)pw * 4u;
                memcpy(dst_row, src_row, (size_t)pw * 4u);
            }
        }
    }

    comp_screenshot_close_overlay(ss);
    if (cropped)
        comp_screenshot_dispatch_worker(s, cropped, pw, ph);
}

bool
comp_screenshot_interactive(CompServer *s)
{
    if (!s || s->locked)
        return false;
    if (!s->screenshot)
        comp_screenshot_init(s);
    CompScreenshot *ss = s->screenshot;
    if (!ss)
        return false;

    if (comp_switcher_is_active(s))
        comp_switcher_cancel(s);
    comp_overview_close_immediate(s);
    comp_window_end_grab(s);
    comp_protocols_check_pointer_constraint(s, NULL);
    if (s->seat)
        wlr_seat_pointer_clear_focus(s->seat);
    if (ss->active)
        comp_screenshot_close_overlay(ss);

    struct wlr_box obox = {0};
    double scale = 1.0;
    int phys_w = 0, phys_h = 0;
    uint8_t *pixels = capture_primary_output_pixels(s, &obox, &scale, &phys_w, &phys_h);
    if (!pixels || phys_w <= 0 || phys_h <= 0) {
        free(pixels);
        return false;
    }

    if (!comp_screenshot_setup_overlay(ss, &obox, pixels, phys_w, phys_h, scale)) {
        free(pixels);
        return false;
    }
    return true;
}

bool
comp_screenshot_screen(CompServer *s)
{
    if (!s || s->locked)
        return false;
    if (!s->screenshot)
        comp_screenshot_init(s);

    int phys_w = 0, phys_h = 0;
    uint8_t *pixels = capture_primary_output_pixels(s, NULL, NULL, &phys_w, &phys_h);
    if (!pixels)
        return false;

    comp_screenshot_dispatch_worker(s, pixels, phys_w, phys_h);
    return true;
}

bool
comp_screenshot_window(CompServer *s)
{
    if (!s || s->locked || !s->layout)
        return false;
    if (!s->screenshot)
        comp_screenshot_init(s);

    CompWinId fid = comp_layout_focused_window(s->layout);
    struct CompWindow *win = comp_win_from_id(s, fid);
    if (!win)
        return false;

    bool include_border = s->config ? s->config->screenshot_border : true;
    struct wlr_scene_node *root_node = NULL;
    struct wlr_box lbox = {0};
    if (!comp_window_get_capture_box(win, include_border, &root_node, &lbox))
        return false;

    struct wlr_output *out = comp_server_primary_output(s);
    double scale = (out && out->scale > 0.0f) ? (double)out->scale : 1.0;

    int phys_w = 0, phys_h = 0;
    uint8_t *pixels = render_subtree_to_argb8888(
        s, root_node, -root_node->x, -root_node->y,
        lbox.x, lbox.y, lbox.width, lbox.height,
        scale, false, &phys_w, &phys_h);
    if (!pixels)
        return false;

    comp_screenshot_dispatch_worker(s, pixels, phys_w, phys_h);
    return true;
}

static ScreenshotDragMode
hit_test_selection(const CompScreenshot *ss, double rx, double ry)
{
    int sx = ss->sel_x, sy = ss->sel_y, sw = ss->sel_w, sh = ss->sel_h;
    int mx = sx + sw / 2, my = sy + sh / 2;
    const int hx[8] = { sx, mx, sx + sw, sx, sx + sw, sx, mx, sx + sw };
    const int hy[8] = { sy, sy, sy,      my, my,      sy + sh, sy + sh, sy + sh };
    const ScreenshotDragMode modes[8] = {
        DRAG_HANDLE_TL, DRAG_HANDLE_TM, DRAG_HANDLE_TR,
        DRAG_HANDLE_ML,                 DRAG_HANDLE_MR,
        DRAG_HANDLE_BL, DRAG_HANDLE_BM, DRAG_HANDLE_BR,
    };
    for (int i = 0; i < 8; i++) {
        if (fabs(rx - (double)hx[i]) <= 6.0 && fabs(ry - (double)hy[i]) <= 6.0)
            return modes[i];
    }
    if (rx >= (double)sx && rx <= (double)(sx + sw) &&
        ry >= (double)sy && ry <= (double)(sy + sh)) {
        return DRAG_MOVE;
    }
    return DRAG_NEW;
}

bool
comp_screenshot_handle_button(CompServer *s, uint32_t button, bool pressed,
                              double lx, double ly)
{
    if (!s || !s->screenshot || !s->screenshot->active)
        return false;
    CompScreenshot *ss = s->screenshot;

    if (button == BTN_RIGHT && pressed) {
        comp_screenshot_cancel(s);
        return true;
    }
    if (button != BTN_LEFT)
        return true;

    if (!pressed) {
        ss->drag_mode = DRAG_NONE;
        return true;
    }

    double rx = lx - (double)ss->out_box.x;
    double ry = ly - (double)ss->out_box.y;
    ss->drag_mode     = hit_test_selection(ss, rx, ry);
    ss->drag_start_lx = rx;
    ss->drag_start_ly = ry;
    ss->drag_orig_x   = ss->sel_x;
    ss->drag_orig_y   = ss->sel_y;
    ss->drag_orig_w   = ss->sel_w;
    ss->drag_orig_h   = ss->sel_h;

    if (ss->drag_mode == DRAG_NEW) {
        ss->sel_x = (int)lround(rx);
        ss->sel_y = (int)lround(ry);
        ss->sel_w = 1;
        ss->sel_h = 1;
        comp_screenshot_update_selection_scene(ss);
    }
    return true;
}

bool
comp_screenshot_handle_motion(CompServer *s, double lx, double ly)
{
    if (!s || !s->screenshot || !s->screenshot->active)
        return false;
    CompScreenshot *ss = s->screenshot;
    if (s->cursor && s->cursor_mgr)
        wlr_cursor_set_xcursor(s->cursor, s->cursor_mgr, "crosshair");

    if (ss->drag_mode == DRAG_NONE)
        return true;

    double rx = lx - (double)ss->out_box.x;
    double ry = ly - (double)ss->out_box.y;
    int dx = (int)lround(rx - ss->drag_start_lx);
    int dy = (int)lround(ry - ss->drag_start_ly);

    int x1 = ss->drag_orig_x;
    int y1 = ss->drag_orig_y;
    int x2 = ss->drag_orig_x + ss->drag_orig_w;
    int y2 = ss->drag_orig_y + ss->drag_orig_h;

    switch (ss->drag_mode) {
    case DRAG_NEW: {
        int sx = (int)lround(ss->drag_start_lx);
        int sy = (int)lround(ss->drag_start_ly);
        int ex = (int)lround(rx);
        int ey = (int)lround(ry);
        ss->sel_x = sx < ex ? sx : ex;
        ss->sel_y = sy < ey ? sy : ey;
        ss->sel_w = abs(ex - sx);
        ss->sel_h = abs(ey - sy);
        break;
    }
    case DRAG_MOVE:
        ss->sel_x = ss->drag_orig_x + dx;
        ss->sel_y = ss->drag_orig_y + dy;
        break;
    case DRAG_HANDLE_TL:
        x1 += dx; y1 += dy;
        break;
    case DRAG_HANDLE_TM:
        y1 += dy;
        break;
    case DRAG_HANDLE_TR:
        x2 += dx; y1 += dy;
        break;
    case DRAG_HANDLE_ML:
        x1 += dx;
        break;
    case DRAG_HANDLE_MR:
        x2 += dx;
        break;
    case DRAG_HANDLE_BL:
        x1 += dx; y2 += dy;
        break;
    case DRAG_HANDLE_BM:
        y2 += dy;
        break;
    case DRAG_HANDLE_BR:
        x2 += dx; y2 += dy;
        break;
    case DRAG_NONE:
        break;
    }

    if (ss->drag_mode >= DRAG_HANDLE_TL) {
        ss->sel_x = x1 < x2 ? x1 : x2;
        ss->sel_y = y1 < y2 ? y1 : y2;
        ss->sel_w = abs(x2 - x1);
        ss->sel_h = abs(y2 - y1);
    }

    comp_screenshot_update_selection_scene(ss);
    return true;
}

bool
comp_screenshot_handle_key(CompServer *s, uint32_t mods, uint32_t keysym)
{
    if (!s || !s->screenshot || !s->screenshot->active)
        return false;
    CompScreenshot *ss = s->screenshot;
    int step = (mods & COMP_MOD_SHIFT) ? 10 : 1;

    switch (keysym) {
    case XKB_KEY_Escape:
        comp_screenshot_cancel(s);
        return true;

    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
    case XKB_KEY_space:
        comp_screenshot_confirm(s);
        return true;

    case XKB_KEY_Left:
        ss->sel_x -= step;
        comp_screenshot_update_selection_scene(ss);
        return true;

    case XKB_KEY_Right:
        ss->sel_x += step;
        comp_screenshot_update_selection_scene(ss);
        return true;

    case XKB_KEY_Up:
        ss->sel_y -= step;
        comp_screenshot_update_selection_scene(ss);
        return true;

    case XKB_KEY_Down:
        ss->sel_y += step;
        comp_screenshot_update_selection_scene(ss);
        return true;

    default:
        return true;
    }
}
