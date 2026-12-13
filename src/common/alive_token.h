#ifndef KAJO_ALIVE_TOKEN_H
#define KAJO_ALIVE_TOKEN_H

#include <glib.h>

G_BEGIN_DECLS

/* Ref-counted liveness token for plain-struct owners of async operations.
 *
 * Plain structs (non-GObject) cannot use GWeakRef. When an owner starts an
 * async operation (GTask, GIO, GDBus), it passes kajo_alive_token_ref(owner->alive)
 * as user_data instead of a raw pointer to itself. On teardown, the owner calls
 * kajo_alive_token_invalidate(owner->alive) before freeing its own memory.
 *
 * Callbacks take ownership of their token ref (e.g. via g_autoptr(KajoAliveToken))
 * and look up the owner with kajo_alive_token_get(). Once invalidated, lookup
 * returns NULL even if the async operation completed with a non-cancelled result
 * or error after g_cancellable_cancel(). */
typedef struct _KajoAliveToken KajoAliveToken;

KajoAliveToken *kajo_alive_token_new(gpointer owner);
KajoAliveToken *kajo_alive_token_ref(KajoAliveToken *token);
void            kajo_alive_token_unref(KajoAliveToken *token);
void            kajo_alive_token_invalidate(KajoAliveToken *token);
gpointer        kajo_alive_token_get(KajoAliveToken *token);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoAliveToken, kajo_alive_token_unref)

G_END_DECLS

#endif /* KAJO_ALIVE_TOKEN_H */
