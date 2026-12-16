/* comp_scene_snapshot.h — Shared offscreen wlroots scene-tree snapshot renderer.
 * Used by both screenshot capture (comp_screenshot.c) and FX window transitions
 * (fx/fx_transition.c) so rect, single-pixel-buffer, texture, src_box clipping,
 * transform, and color-space handling have a single source of truth.
 */
#ifndef COMP_SCENE_SNAPSHOT_H
#define COMP_SCENE_SNAPSHOT_H

#include <stdbool.h>
#include <wlr/util/box.h>

struct wlr_renderer;
struct wlr_render_pass;
struct wlr_scene_node;

typedef bool (*CompSceneSnapshotSkipFn)(struct wlr_scene_node *node,
                                        void *user_data);

typedef bool (*CompSceneSnapshotCustomBufferFn)(struct wlr_render_pass *pass,
                                                struct wlr_scene_node *node,
                                                const struct wlr_box *dst_box,
                                                const struct wlr_box *clip_box,
                                                int origin_lx, int origin_ly,
                                                double scale,
                                                int pass_w, int pass_h,
                                                void *user_data);

typedef struct {
    struct wlr_renderer            *renderer;
    int                             origin_lx;
    int                             origin_ly;
    double                          scale;
    int                             pass_w;
    int                             pass_h;
    bool                            ignore_disabled_subsurfaces;
    bool                            apply_srgb_luminance_mult;
    CompSceneSnapshotSkipFn         skip_node;
    CompSceneSnapshotCustomBufferFn render_custom_buffer;
    void                           *user_data;
} CompSceneSnapshotOpts;

bool comp_scene_clip_box_to_pass(int x, int y, int w, int h,
                                 int pass_w, int pass_h,
                                 struct wlr_box *out_box);

void comp_scene_render_node_recursive(const CompSceneSnapshotOpts *opts,
                                      struct wlr_render_pass *pass,
                                      struct wlr_scene_node *node,
                                      int parent_lx, int parent_ly);

#endif /* COMP_SCENE_SNAPSHOT_H */
