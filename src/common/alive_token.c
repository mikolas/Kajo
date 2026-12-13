#include "alive_token.h"

struct _KajoAliveToken {
    gpointer owner;
};

KajoAliveToken *
kajo_alive_token_new(gpointer owner)
{
    KajoAliveToken *token = g_atomic_rc_box_new0(KajoAliveToken);
    g_atomic_pointer_set(&token->owner, owner);
    return token;
}

KajoAliveToken *
kajo_alive_token_ref(KajoAliveToken *token)
{
    if (!token)
        return NULL;
    return g_atomic_rc_box_acquire(token);
}

void
kajo_alive_token_unref(KajoAliveToken *token)
{
    if (!token)
        return;
    g_atomic_rc_box_release(token);
}

void
kajo_alive_token_invalidate(KajoAliveToken *token)
{
    if (!token)
        return;
    g_atomic_pointer_set(&token->owner, NULL);
}

gpointer
kajo_alive_token_get(KajoAliveToken *token)
{
    if (!token)
        return NULL;
    return g_atomic_pointer_get(&token->owner);
}
