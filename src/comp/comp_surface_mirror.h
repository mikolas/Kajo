/* comp_surface_mirror.h — self-detaching live wlr_surface -> wlr_scene_buffer mirror.
 *
 * Binds a client wlr_surface to a caller-owned wlr_scene_buffer under a caller's
 * talloc context. Listens to both surface->events.commit (live buffer/geometry
 * refresh) and surface->events.destroy (unlinks both listeners, clears the
 * surface pointer, and detaches the scene buffer so subsequent frame ticks and
 * talloc teardown are safe no-ops).
 */
#ifndef KAJO_COMP_SURFACE_MIRROR_H
#define KAJO_COMP_SURFACE_MIRROR_H

#include "core/comp_layout.h"

struct wlr_scene_buffer;
struct wlr_surface;

typedef struct CompSurfaceMirror CompSurfaceMirror;

/* Create a live mirror owned by `talloc_ctx`. `thumb_buf` remains owned by the
 * caller's scene tree. Returns NULL on invalid arguments or allocation failure. */
CompSurfaceMirror *comp_surface_mirror_create(void                    *talloc_ctx,
                                              struct wlr_surface      *surface,
                                              struct wlr_scene_buffer *thumb_buf,
                                              CompRect                 slot,
                                              float                    opacity);

/* Refresh buffer, aspect-preserving scale, transform, filter, and opacity.
 * Safe no-op if the mirrored surface has already been destroyed. */
void comp_surface_mirror_update(CompSurfaceMirror *mirror);

/* Update target slot rectangle and opacity, then refresh the mirror.
 * Safe no-op if the mirrored surface has already been destroyed. */
void comp_surface_mirror_set_geometry(CompSurfaceMirror *mirror, CompRect slot, float opacity);

/* Return the bound wlr_scene_buffer (or NULL if mirror is NULL). */
struct wlr_scene_buffer *comp_surface_mirror_scene_buffer(const CompSurfaceMirror *mirror);

#endif /* KAJO_COMP_SURFACE_MIRROR_H */
