/* comp_scene_snapshot.c — Shared offscreen wlroots scene-tree snapshot renderer. */
#include "comp_scene_snapshot.h"

#include <math.h>
#include <stdint.h>
#include <wlr/render/color.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/util/transform.h>

static float
transfer_function_luminance_multiplier_to_srgb(enum wlr_color_transfer_function tf)
{
    /* Matches wlroots color_transfer_function_get_default_luminance() against sRGB (ref=80, max=80) */
    float src_max = 80.0f;
    float src_ref = 80.0f;
    switch (tf) {
    case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
        src_max = 10000.0f;
        src_ref = 203.0f;
        break;
    case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
        src_max = 100.0f;
        src_ref = 100.0f;
        break;
    case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
    case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
    case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
        break;
    }
    return (80.0f / src_ref) * (src_max / 80.0f);
}

bool
comp_scene_clip_box_to_pass(int x, int y, int w, int h,
                            int pass_w, int pass_h,
                            struct wlr_box *out_box)
{
    if (w <= 0 || h <= 0 || pass_w <= 0 || pass_h <= 0)
        return false;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > pass_w) ? pass_w : (x + w);
    int y1 = (y + h > pass_h) ? pass_h : (y + h);
    if (x1 <= x0 || y1 <= y0)
        return false;
    out_box->x      = x0;
    out_box->y      = y0;
    out_box->width  = x1 - x0;
    out_box->height = y1 - y0;
    return true;
}

void
comp_scene_render_node_recursive(const CompSceneSnapshotOpts *opts,
                                 struct wlr_render_pass *pass,
                                 struct wlr_scene_node *node,
                                 int parent_lx, int parent_ly)
{
    if (!opts || !pass || !node)
        return;

    if (!node->enabled) {
        if (!opts->ignore_disabled_subsurfaces || node->type == WLR_SCENE_NODE_RECT)
            return;
    }

    int lx = parent_lx + node->x;
    int ly = parent_ly + node->y;

    if (node->type == WLR_SCENE_NODE_TREE) {
        struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
        struct wlr_scene_node *child;
        wl_list_for_each(child, &tree->children, link) {
            comp_scene_render_node_recursive(opts, pass, child, lx, ly);
        }
        return;
    }

    if (opts->skip_node && opts->skip_node(node, opts->user_data))
        return;

    const int origin_lx = opts->origin_lx;
    const int origin_ly = opts->origin_ly;
    const double scale  = opts->scale;
    const int pass_w    = opts->pass_w;
    const int pass_h    = opts->pass_h;

    if (node->type == WLR_SCENE_NODE_RECT) {
        struct wlr_scene_rect *rect = wlr_scene_rect_from_node(node);
        if (rect->width <= 0 || rect->height <= 0 || rect->color[3] <= 0.0f)
            return;
        int rx = (int)lround((double)(lx - origin_lx) * scale);
        int ry = (int)lround((double)(ly - origin_ly) * scale);
        int rw = (int)lround((double)(lx - origin_lx + rect->width) * scale) - rx;
        int rh = (int)lround((double)(ly - origin_ly + rect->height) * scale) - ry;
        struct wlr_box cbox;
        if (!comp_scene_clip_box_to_pass(rx, ry, rw, rh, pass_w, pass_h, &cbox))
            return;
        wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
            .box = cbox,
            .color = {
                .r = rect->color[0],
                .g = rect->color[1],
                .b = rect->color[2],
                .a = rect->color[3],
            },
            .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
        });
        return;
    }

    if (node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *sbuf = wlr_scene_buffer_from_node(node);
        if (!sbuf->buffer || sbuf->opacity <= 0.0f)
            return;
        int log_w = sbuf->dst_width > 0 ? sbuf->dst_width : sbuf->buffer->width;
        int log_h = sbuf->dst_height > 0 ? sbuf->dst_height : sbuf->buffer->height;
        if (log_w <= 0 || log_h <= 0)
            return;
        int bx = (int)lround((double)(lx - origin_lx) * scale);
        int by = (int)lround((double)(ly - origin_ly) * scale);
        int bw = (int)lround((double)(lx - origin_lx + log_w) * scale) - bx;
        int bh = (int)lround((double)(ly - origin_ly + log_h) * scale) - by;
        struct wlr_box cbox;
        if (!comp_scene_clip_box_to_pass(bx, by, bw, bh, pass_w, pass_h, &cbox))
            return;

        if (opts->render_custom_buffer) {
            struct wlr_box dst_box = { .x = bx, .y = by, .width = bw, .height = bh };
            if (opts->render_custom_buffer(pass, node, &dst_box, &cbox,
                                           origin_lx, origin_ly, scale,
                                           pass_w, pass_h, opts->user_data))
                return;
        }

        struct wlr_client_buffer *cbuf = wlr_client_buffer_get(sbuf->buffer);
        struct wlr_single_pixel_buffer_v1 *spb =
            wlr_single_pixel_buffer_v1_try_from_buffer(
                (cbuf && cbuf->source) ? cbuf->source : sbuf->buffer);
        if (spb) {
            float op = sbuf->opacity;
            float a = ((float)spb->a / (float)UINT32_MAX) * op;
            wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
                .box = cbox,
                .color = {
                    .r = ((float)spb->r / (float)UINT32_MAX) * op,
                    .g = ((float)spb->g / (float)UINT32_MAX) * op,
                    .b = ((float)spb->b / (float)UINT32_MAX) * op,
                    .a = a,
                },
                .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
            });
            return;
        }

        struct wlr_texture *tex = (cbuf && cbuf->texture)
                                      ? cbuf->texture
                                      : wlr_texture_from_buffer(opts->renderer, sbuf->buffer);
        if (!tex)
            return;

        struct wlr_fbox src_box = sbuf->src_box;
        if (cbox.x != bx || cbox.y != by || cbox.width != bw || cbox.height != bh) {
            if (wlr_fbox_empty(&src_box)) {
                int tw = (int)tex->width;
                int th = (int)tex->height;
                wlr_output_transform_coords(sbuf->transform, &tw, &th);
                src_box = (struct wlr_fbox){
                    .x      = 0.0,
                    .y      = 0.0,
                    .width  = (double)(tw > 0 ? tw : sbuf->buffer->width),
                    .height = (double)(th > 0 ? th : sbuf->buffer->height),
                };
            }
            double sx_scale = src_box.width / (double)bw;
            double sy_scale = src_box.height / (double)bh;
            src_box.x      += (double)(cbox.x - bx) * sx_scale;
            src_box.y      += (double)(cbox.y - by) * sy_scale;
            src_box.width   = (double)cbox.width * sx_scale;
            src_box.height  = (double)cbox.height * sy_scale;
        }

        struct wlr_color_primaries primaries_val;
        const struct wlr_color_primaries *primaries = NULL;
        if (sbuf->primaries != 0) {
            wlr_color_primaries_from_named(&primaries_val, sbuf->primaries);
            primaries = &primaries_val;
        }
        float lum_mult = 1.0f;
        const float *lum_ptr = NULL;
        if (opts->apply_srgb_luminance_mult) {
            lum_mult = transfer_function_luminance_multiplier_to_srgb(sbuf->transfer_function);
            lum_ptr  = &lum_mult;
        }
        float alpha = sbuf->opacity;
        wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
            .texture              = tex,
            .src_box              = src_box,
            .dst_box              = cbox,
            .transform            = wlr_output_transform_invert(sbuf->transform),
            .alpha                = &alpha,
            .filter_mode          = sbuf->filter_mode,
            .blend_mode           = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
            .transfer_function    = sbuf->transfer_function,
            .primaries            = primaries,
            .color_encoding       = sbuf->color_encoding,
            .color_range          = sbuf->color_range,
            .luminance_multiplier = lum_ptr,
        });
        if (!cbuf || !cbuf->texture)
            wlr_texture_destroy(tex);
    }
}
