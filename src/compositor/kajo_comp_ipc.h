/* kajo_comp_ipc.h — Client-side IPC helper for $XDG_RUNTIME_DIR/kajo-comp.sock (Phase 2d).
 *
 * Used by Kajo suite clients (`kajo`, `kajo-settings`, etc.) to send JSON requests,
 * execute compositor actions, and parse live subscription events from `kajo-comp`.
 */
#ifndef KAJO_COMP_IPC_H
#define KAJO_COMP_IPC_H

#include "compositor.h"

#include <gio/gio.h>
#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the resolved kajo-comp socket path (caller frees with g_free), or NULL. */
gchar   *kajo_comp_ipc_socket_path(void);

/* Returns TRUE if $KAJO_COMP_SOCKET (or $XDG_RUNTIME_DIR/kajo-comp.sock) exists. */
gboolean kajo_comp_ipc_available(void);

/* Sends a single newline-delimited JSON request and returns the raw response line
 * (caller frees with g_free), or NULL on socket error. */
gchar   *kajo_comp_ipc_send_request(const gchar *json_req);

/* Sends {"cmd":"action","name":<action_name>} asynchronously (or synchronously when short). */
gboolean kajo_comp_ipc_send_action(const gchar *action_name);

/* Convenience helpers matching niri_toggle_window_floating() / niri_reload_config(). */
gboolean kajo_comp_ipc_toggle_floating(void);
gboolean kajo_comp_ipc_reload_config(void);
gboolean kajo_comp_ipc_quit(void);

/* Query compositor lock state: {"cmd":"get-lock-state"} -> {"ok":{"locked":true/false}}. */
gboolean kajo_comp_ipc_get_lock_state(gboolean *out_locked);
void     kajo_comp_ipc_get_lock_state_async(GCancellable        *cancellable,
                                            GAsyncReadyCallback  callback,
                                            gpointer             user_data);
gboolean kajo_comp_ipc_get_lock_state_finish(GAsyncResult *res,
                                             gboolean     *out_locked,
                                             GError      **error);

/* HDR output brightness helpers for active HDR10 panels */
gboolean kajo_comp_ipc_get_primary_hdr_brightness(gboolean *out_hdr_active,
                                                  gdouble  *out_brightness);
gboolean kajo_comp_ipc_set_output_brightness(const gchar *output_name,
                                             gdouble      brightness);

/* Non-blocking cached/coalesced HDR brightness state fed by OutputsChanged events */
void     kajo_comp_ipc_update_cached_hdr_brightness(gboolean valid,
                                                    gboolean hdr_active,
                                                    gdouble  brightness);
gboolean kajo_comp_ipc_get_cached_hdr_brightness(gboolean *out_hdr_active,
                                                 gdouble  *out_brightness);
void     kajo_comp_ipc_set_output_brightness_async(const gchar *output_name,
                                                   gdouble      brightness);

#ifdef __cplusplus
}
#endif

#endif /* KAJO_COMP_IPC_H */
