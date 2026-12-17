/* comp_surface_mirror.c — see comp_surface_mirror.h. */
#include "comp_surface_mirror.h"

#include "comp_listen.h"
#include "comp_log.h"

#include <math.h>
#include <talloc.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_scene.h>

struct CompSurfaceMirror {
    struct wlr_surface      *surface;
    struct wlr_scene_buffer *thumb_buf;
    CompRect                 slot;
    float                    opacity;
    CompListener            *commit_listener;
    CompListener            *destroy_listener;
};

static float
mirror_clampf(float v, float lo, float hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

void
comp_surface_mirror_update(CompSurfaceMirror *m)
{
    if (!m || !m->thumb_buf || !m->surface)
        return;

    struct wlr_buffer *buf = m->surface->buffer ? &m->surface->buffer->base : NULL;
    wlr_scene_buffer_set_buffer(m->thumb_buf, buf);
    wlr_scene_buffer_set_opacity(m->thumb_buf, mirror_clampf(m->opacity, 0.0f, 1.0f));
    if (!buf || buf->width <= 0 || buf->height <= 0)
        return;

    double sw = (double)m->surface->current.width;
    double sh = (double)m->surface->current.height;
    if (sw <= 0.0 || sh <= 0.0) {
        sw = (double)buf->width;
        sh = (double)buf->height;
    }

    double slot_w = m->slot.w >= 1.0 ? m->slot.w : 1.0;
    double slot_h = m->slot.h >= 1.0 ? m->slot.h : 1.0;
    double scale  = fmin(slot_w / sw, slot_h / sh);
    int dw = (int)lround(sw * scale);
    int dh = (int)lround(sh * scale);
    if (dw < 1)
        dw = 1;
    if (dh < 1)
        dh = 1;
    if (dw > (int)slot_w)
        dw = (int)slot_w;
    if (dh > (int)slot_h)
        dh = (int)slot_h;

    int tx = (int)lround(m->slot.x) + ((int)lround(slot_w) - dw) / 2;
    int ty = (int)lround(m->slot.y) + ((int)lround(slot_h) - dh) / 2;

    wlr_scene_node_set_position(&m->thumb_buf->node, tx, ty);
    wlr_scene_buffer_set_dest_size(m->thumb_buf, dw, dh);
    wlr_scene_buffer_set_transform(m->thumb_buf, m->surface->current.transform);
    wlr_scene_buffer_set_filter_mode(m->thumb_buf, WLR_SCALE_FILTER_BILINEAR);
}

void
comp_surface_mirror_set_geometry(CompSurfaceMirror *m, CompRect slot, float opacity)
{
    if (!m)
        return;
    m->slot    = slot;
    m->opacity = opacity;
    comp_surface_mirror_update(m);
}

struct wlr_scene_buffer *
comp_surface_mirror_scene_buffer(const CompSurfaceMirror *m)
{
    return m ? m->thumb_buf : NULL;
}

static void
handle_surface_commit(void *owner, void *data)
{
    (void)data;
    comp_surface_mirror_update((CompSurfaceMirror *)owner);
}

static void
handle_surface_destroy(void *owner, void *data)
{
    CompSurfaceMirror *m = owner;
    (void)data;
    if (!m)
        return;

    comp_unlisten(m->commit_listener);
    m->commit_listener = NULL;
    comp_unlisten(m->destroy_listener);
    m->destroy_listener = NULL;
    m->surface = NULL;

    if (m->thumb_buf)
        wlr_scene_buffer_set_buffer(m->thumb_buf, NULL);
}

CompSurfaceMirror *
comp_surface_mirror_create(void                    *talloc_ctx,
                           struct wlr_surface      *surface,
                           struct wlr_scene_buffer *thumb_buf,
                           CompRect                 slot,
                           float                    opacity)
{
    if (!talloc_ctx || !surface || !thumb_buf)
        return NULL;

    CompSurfaceMirror *m = talloc_zero(talloc_ctx, CompSurfaceMirror);
    if (!m) {
        wlr_log(WLR_ERROR, "comp_surface_mirror_create: out of memory");
        return NULL;
    }

    m->surface   = surface;
    m->thumb_buf = thumb_buf;
    m->slot      = slot;
    m->opacity   = opacity;

    m->commit_listener  = comp_listen(m, &surface->events.commit, handle_surface_commit);
    m->destroy_listener = comp_listen(m, &surface->events.destroy, handle_surface_destroy);
    if (!m->commit_listener || !m->destroy_listener) {
        talloc_free(m);
        return NULL;
    }

    comp_surface_mirror_update(m);
    return m;
}
