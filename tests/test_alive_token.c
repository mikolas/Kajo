#include "../src/common/alive_token.h"
#include "../src/dbus_helpers.h"

#include <gio/gio.h>
#include <glib.h>

/* ─── 1. Basic lifecycle and NULL safety ─── */

static void
test_token_basic_lifecycle(void)
{
    int dummy = 42;

    g_assert_null(kajo_alive_token_ref(NULL));
    g_assert_null(kajo_alive_token_get(NULL));
    kajo_alive_token_invalidate(NULL);
    kajo_alive_token_unref(NULL);

    KajoAliveToken *tok = kajo_alive_token_new(&dummy);
    g_assert_nonnull(tok);
    g_assert_true(kajo_alive_token_get(tok) == &dummy);

    KajoAliveToken *ref2 = kajo_alive_token_ref(tok);
    g_assert_true(ref2 == tok);
    g_assert_true(kajo_alive_token_get(ref2) == &dummy);

    kajo_alive_token_invalidate(tok);
    g_assert_null(kajo_alive_token_get(tok));
    g_assert_null(kajo_alive_token_get(ref2));

    kajo_alive_token_unref(tok);
    g_assert_null(kajo_alive_token_get(ref2));
    kajo_alive_token_unref(ref2);
}

/* ─── 2. Queued GTask success completion after cancel + owner free ─── */

typedef struct {
    int magic;
    KajoAliveToken *alive;
    GCancellable *cancel;
} PlainOwner;

typedef struct {
    int *freed_counter;
} HeapResult;

static void
heap_result_free(gpointer data)
{
    HeapResult *r = data;
    if (!r)
        return;
    if (r->freed_counter)
        (*r->freed_counter)++;
    g_free(r);
}

typedef struct {
    gboolean callback_ran;
    gboolean saw_alive_owner;
} RaceProbe;

static RaceProbe g_probe;

static void
on_queued_success_ready(GObject *source G_GNUC_UNUSED,
                        GAsyncResult *res,
                        gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) error = NULL;
    HeapResult *result = g_task_propagate_pointer(G_TASK(res), &error);

    g_probe.callback_ran = TRUE;

    PlainOwner *owner = kajo_alive_token_get(tok);
    if (!owner) {
        /* Owner was freed after task completed: release owned heap result safely. */
        heap_result_free(result);
        return;
    }

    g_probe.saw_alive_owner = TRUE;
    g_assert_cmpint(owner->magic, ==, 0x5A5A);
    heap_result_free(result);
}

static void
test_queued_success_after_cancel_and_free(void)
{
    g_probe = (RaceProbe){ 0 };
    int freed_count = 0;

    PlainOwner *owner = g_new0(PlainOwner, 1);
    owner->magic = 0x5A5A;
    owner->alive = kajo_alive_token_new(owner);
    owner->cancel = g_cancellable_new();

    g_autoptr(GTask) task = g_task_new(
        NULL, owner->cancel, on_queued_success_ready, kajo_alive_token_ref(owner->alive));
    /* Deliver the already-completed result even after g_cancellable_cancel(),
     * matching GDBus/GIO callbacks whose result was queued before cancel. */
    g_task_set_check_cancellable(task, FALSE);

    /* Simulate a worker finishing and queueing its main-loop completion BEFORE
     * teardown cancels the GCancellable and frees the owner. */
    HeapResult *res_payload = g_new0(HeapResult, 1);
    res_payload->freed_counter = &freed_count;
    g_task_return_pointer(task, res_payload, heap_result_free);

    /* Teardown runs before the main loop dispatches the queued completion. */
    kajo_alive_token_invalidate(owner->alive);
    g_clear_pointer(&owner->alive, kajo_alive_token_unref);
    g_cancellable_cancel(owner->cancel);
    g_clear_object(&owner->cancel);
    g_free(owner);

    while (!g_probe.callback_ran)
        g_main_context_iteration(NULL, TRUE);

    g_assert_true(g_probe.callback_ran);
    g_assert_false(g_probe.saw_alive_owner);
    g_assert_cmpint(freed_count, ==, 1);
}

/* ─── 3. Queued non-cancelled error after cancel + owner free ─── */

static void
on_queued_error_ready(GObject *source G_GNUC_UNUSED,
                      GAsyncResult *res,
                      gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_autoptr(GError) error = NULL;
    gpointer val = g_task_propagate_pointer(G_TASK(res), &error);

    g_probe.callback_ran = TRUE;
    g_assert_null(val);
    /* Verify the error is NOT G_IO_ERROR_CANCELLED: a cancellable-only check
     * would have dereferenced the freed owner here. */
    g_assert_nonnull(error);
    g_assert_false(g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED));

    PlainOwner *owner = kajo_alive_token_get(tok);
    if (!owner)
        return;

    g_probe.saw_alive_owner = TRUE;
    g_assert_cmpint(owner->magic, ==, 0x5A5A);
}

static void
test_queued_non_cancelled_error_after_cancel_and_free(void)
{
    g_probe = (RaceProbe){ 0 };

    PlainOwner *owner = g_new0(PlainOwner, 1);
    owner->magic = 0x5A5A;
    owner->alive = kajo_alive_token_new(owner);
    owner->cancel = g_cancellable_new();

    g_autoptr(GTask) task = g_task_new(
        NULL, owner->cancel, on_queued_error_ready, kajo_alive_token_ref(owner->alive));
    /* Do not override a completed non-cancelled error when cancelled afterwards. */
    g_task_set_check_cancellable(task, FALSE);
    g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "simulated backend failure");

    kajo_alive_token_invalidate(owner->alive);
    g_clear_pointer(&owner->alive, kajo_alive_token_unref);
    g_cancellable_cancel(owner->cancel);
    g_clear_object(&owner->cancel);
    g_free(owner);

    while (!g_probe.callback_ran)
        g_main_context_iteration(NULL, TRUE);

    g_assert_true(g_probe.callback_ran);
    g_assert_false(g_probe.saw_alive_owner);
}

/* ─── 4. Generation-guarded tile recycle (stale completion dropped) ─── */

typedef struct {
    KajoAliveToken *alive;
    guint64 gen;
    int applied_value;
} TileOwner;

typedef struct {
    KajoAliveToken *alive;
    guint64 gen;
    int value;
} TileReqCtx;

static void
on_tile_thumb_ready(GObject *source G_GNUC_UNUSED,
                    GAsyncResult *res,
                    gpointer user_data)
{
    TileReqCtx *ctx = user_data;
    g_autoptr(KajoAliveToken) tok = ctx->alive;
    guint64 gen = ctx->gen;
    int value = ctx->value;
    g_free(ctx);

    g_autoptr(GError) error = NULL;
    HeapResult *payload = g_task_propagate_pointer(G_TASK(res), &error);

    g_probe.callback_ran = TRUE;

    TileOwner *tile = kajo_alive_token_get(tok);
    if (!tile || tile->gen != gen || !payload ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        heap_result_free(payload);
        return;
    }

    g_probe.saw_alive_owner = TRUE;
    tile->applied_value = value;
    heap_result_free(payload);
}

static void
test_tile_generation_drops_stale_completion(void)
{
    g_probe = (RaceProbe){ 0 };
    int freed_count = 0;

    TileOwner *tile = g_new0(TileOwner, 1);
    tile->alive = kajo_alive_token_new(tile);
    tile->gen = 1;
    tile->applied_value = 999;

    g_autoptr(GCancellable) old_cancel = g_cancellable_new();
    TileReqCtx *ctx = g_new0(TileReqCtx, 1);
    ctx->alive = kajo_alive_token_ref(tile->alive);
    ctx->gen = tile->gen;
    ctx->value = 111;

    g_autoptr(GTask) task = g_task_new(NULL, old_cancel, on_tile_thumb_ready, ctx);
    g_task_set_check_cancellable(task, FALSE);
    HeapResult *payload = g_new0(HeapResult, 1);
    payload->freed_counter = &freed_count;
    g_task_return_pointer(task, payload, heap_result_free);

    /* Tile is rebound to a new item before the queued gen-1 completion runs. */
    tile->gen++;
    g_cancellable_cancel(old_cancel);

    while (!g_probe.callback_ran)
        g_main_context_iteration(NULL, TRUE);

    g_assert_true(g_probe.callback_ran);
    g_assert_false(g_probe.saw_alive_owner);
    g_assert_cmpint(tile->applied_value, ==, 999);
    g_assert_cmpint(freed_count, ==, 1);

    kajo_alive_token_invalidate(tile->alive);
    g_clear_pointer(&tile->alive, kajo_alive_token_unref);
    g_free(tile);
}

/* ─── 5. GWeakRef guard on GObject after unref before main-loop dispatch ─── */

static void
on_weak_ref_enum_ready(GObject *source G_GNUC_UNUSED,
                       GAsyncResult *res,
                       gpointer user_data)
{
    GWeakRef *wr = user_data;
    g_autoptr(GObject) self = g_weak_ref_get(wr);
    g_weak_ref_clear(wr);
    g_free(wr);

    g_autoptr(GError) error = NULL;
    GPtrArray *items = g_task_propagate_pointer(G_TASK(res), &error);

    g_probe.callback_ran = TRUE;
    if (!self) {
        if (items)
            g_ptr_array_unref(items);
        return;
    }

    g_probe.saw_alive_owner = TRUE;
    if (items)
        g_ptr_array_unref(items);
}

static void
test_weak_ref_completion_after_object_unref(void)
{
    g_probe = (RaceProbe){ 0 };
    int freed_count = 0;

    GObject *obj = g_object_new(G_TYPE_OBJECT, NULL);
    g_autoptr(GCancellable) cancel = g_cancellable_new();

    GWeakRef *wr = g_new0(GWeakRef, 1);
    g_weak_ref_init(wr, obj);

    g_autoptr(GTask) task = g_task_new(NULL, cancel, on_weak_ref_enum_ready, wr);
    g_task_set_check_cancellable(task, FALSE);
    GPtrArray *items = g_ptr_array_new_with_free_func(heap_result_free);
    HeapResult *entry = g_new0(HeapResult, 1);
    entry->freed_counter = &freed_count;
    g_ptr_array_add(items, entry);
    g_task_return_pointer(task, items, (GDestroyNotify)g_ptr_array_unref);

    /* Cancel and drop the last strong reference before spinning the main loop. */
    g_cancellable_cancel(cancel);
    g_object_unref(obj);

    while (!g_probe.callback_ran)
        g_main_context_iteration(NULL, TRUE);

    g_assert_true(g_probe.callback_ran);
    g_assert_false(g_probe.saw_alive_owner);
    g_assert_cmpint(freed_count, ==, 1);
}

/* ─── 6. shell_dbus_bluez_device_action_async accepts GCancellable & returns valid GTask ─── */

static gboolean g_bluez_saw_valid_cancelled_result = FALSE;

static void
on_bluez_action_done(GObject *source G_GNUC_UNUSED,
                     GAsyncResult *res,
                     gpointer user_data)
{
    g_autoptr(KajoAliveToken) tok = user_data;
    g_probe.callback_ran = TRUE;
    if (kajo_alive_token_get(tok) != NULL)
        g_probe.saw_alive_owner = TRUE;
    g_autoptr(GError) err = NULL;
    gboolean ok = (res != NULL) ? shell_dbus_bluez_device_action_finish(res, &err) : FALSE;
    if (!ok && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_bluez_saw_valid_cancelled_result = TRUE;
}

static void
test_bluez_action_async_cancellable(void)
{
    g_probe = (RaceProbe){ 0 };
    g_bluez_saw_valid_cancelled_result = FALSE;
    int owner = 1;
    KajoAliveToken *tok = kajo_alive_token_new(&owner);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);

    /* Pre-cancelled cancellable must complete with a valid GTask returning G_IO_ERROR_CANCELLED. */
    shell_dbus_bluez_device_action_async(
        "/org/bluez/hci0/dev_00_11_22_33_44_55",
        "Connect",
        cancel,
        on_bluez_action_done,
        kajo_alive_token_ref(tok));

    while (!g_probe.callback_ran)
        g_main_context_iteration(NULL, TRUE);

    g_assert_true(g_probe.callback_ran);
    g_assert_true(g_probe.saw_alive_owner);
    g_assert_true(g_bluez_saw_valid_cancelled_result);

    kajo_alive_token_invalidate(tok);
    kajo_alive_token_unref(tok);
}

static void
on_nm_connect_cancelled_done(const char *error_message, gpointer user_data)
{
    gchar **out_err = user_data;
    *out_err = g_strdup(error_message);
}

static void
test_nm_connect_ap_cancellable(void)
{
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    g_autofree gchar *err_msg = NULL;

    shell_dbus_nm_connect_ap_cancellable_async(
        "/org/freedesktop/NetworkManager/AccessPoint/1",
        "TestSSID",
        SHELL_AP_SEC_PSK,
        "supersecretpassword",
        cancel,
        on_nm_connect_cancelled_done,
        &err_msg);

    g_assert_cmpstr(err_msg, ==, "Cancelled");
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/common/alive-token/basic-lifecycle", test_token_basic_lifecycle);
    g_test_add_func("/common/alive-token/queued-success-after-cancel-and-free",
                    test_queued_success_after_cancel_and_free);
    g_test_add_func("/common/alive-token/queued-error-after-cancel-and-free",
                    test_queued_non_cancelled_error_after_cancel_and_free);
    g_test_add_func("/common/alive-token/tile-generation-drops-stale",
                    test_tile_generation_drops_stale_completion);
    g_test_add_func("/common/alive-token/weak-ref-after-unref",
                    test_weak_ref_completion_after_object_unref);
    g_test_add_func("/common/alive-token/bluez-action-cancellable",
                    test_bluez_action_async_cancellable);
    g_test_add_func("/common/alive-token/nm-connect-ap-cancellable",
                    test_nm_connect_ap_cancellable);
    return g_test_run();
}
