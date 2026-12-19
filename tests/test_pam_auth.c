#include "../src/lock/pam_auth.h"
#include <glib.h>
#include <security/pam_appl.h>
#include <string.h>

static gint g_mock_start_ret = PAM_SUCCESS;
static gint g_mock_auth_ret = PAM_SUCCESS;
static gint g_mock_acct_ret = PAM_SUCCESS;
static gint g_mock_start_calls = 0;
static gint g_mock_acct_calls = 0;
static int  g_mock_pam_handle_sentinel = 0;

static void
reset_mock_pam(int auth_ret, int acct_ret)
{
    g_atomic_int_set(&g_mock_start_ret, PAM_SUCCESS);
    g_atomic_int_set(&g_mock_auth_ret, auth_ret);
    g_atomic_int_set(&g_mock_acct_ret, acct_ret);
    g_atomic_int_set(&g_mock_start_calls, 0);
    g_atomic_int_set(&g_mock_acct_calls, 0);
}

int
pam_start(const char            *service_name,
          const char            *user,
          const struct pam_conv *pam_conversation,
          pam_handle_t         **pamh)
{
    g_atomic_int_inc(&g_mock_start_calls);
    int ret = g_atomic_int_get(&g_mock_start_ret);
    *pamh = (ret == PAM_SUCCESS) ? (pam_handle_t *)&g_mock_pam_handle_sentinel : NULL;
    return ret;
}

int
pam_authenticate(pam_handle_t *pamh, int flags)
{
    return g_atomic_int_get(&g_mock_auth_ret);
}

int
pam_acct_mgmt(pam_handle_t *pamh, int flags)
{
    g_atomic_int_inc(&g_mock_acct_calls);
    return g_atomic_int_get(&g_mock_acct_ret);
}

int
pam_end(pam_handle_t *pamh, int pam_status)
{
    return PAM_SUCCESS;
}

typedef struct {
    GMainLoop *loop;
    gboolean   finished;
    gboolean   success;
    GError    *error;
} PamTestResult;

static void
on_pam_test_ready(GObject      *source_object G_GNUC_UNUSED,
                  GAsyncResult *res,
                  gpointer      user_data)
{
    PamTestResult *r = user_data;
    r->success = shell_pam_authenticate_finish(res, &r->error);
    r->finished = TRUE;
    g_main_loop_quit(r->loop);
}

static void
test_pam_empty_password_rejected(void)
{
    PamTestResult r = { 0 };
    r.loop = g_main_loop_new(NULL, FALSE);

    shell_pam_authenticate_async("", NULL, on_pam_test_ready, &r);
    g_main_loop_run(r.loop);

    g_assert_true(r.finished);
    g_assert_false(r.success);
    g_assert_error(r.error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);

    g_clear_error(&r.error);
    g_main_loop_unref(r.loop);
}

static void
test_pam_null_password_rejected(void)
{
    PamTestResult r = { 0 };
    r.loop = g_main_loop_new(NULL, FALSE);

    shell_pam_authenticate_async(NULL, NULL, on_pam_test_ready, &r);
    g_main_loop_run(r.loop);

    g_assert_true(r.finished);
    g_assert_false(r.success);
    g_assert_error(r.error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);

    g_clear_error(&r.error);
    g_main_loop_unref(r.loop);
}

static void
test_pam_cancelled_request(void)
{
    PamTestResult r = { 0 };
    r.loop = g_main_loop_new(NULL, FALSE);
    GCancellable *cancellable = g_cancellable_new();
    g_cancellable_cancel(cancellable);

    shell_pam_authenticate_async("test-password", cancellable, on_pam_test_ready, &r);
    g_main_loop_run(r.loop);

    g_assert_true(r.finished);
    g_assert_false(r.success);
    g_assert_error(r.error, G_IO_ERROR, G_IO_ERROR_CANCELLED);

    g_clear_error(&r.error);
    g_object_unref(cancellable);
    g_main_loop_unref(r.loop);
}

static void
run_mock_pam_auth(int auth_ret, int acct_ret, PamTestResult *r)
{
    memset(r, 0, sizeof(*r));
    r->loop = g_main_loop_new(NULL, FALSE);
    reset_mock_pam(auth_ret, acct_ret);

    shell_pam_authenticate_user_async("testuser", "correct-password-marker", NULL, on_pam_test_ready, r);
    g_main_loop_run(r->loop);

    g_assert_true(r->finished);
    g_main_loop_unref(r->loop);
    r->loop = NULL;
}

static void
test_pam_acct_mgmt_denials_rejected(void)
{
    static const int denial_codes[] = {
        PAM_ACCT_EXPIRED,
        PAM_PERM_DENIED,
        PAM_AUTH_ERR,
        PAM_MAXTRIES,
        PAM_CRED_INSUFFICIENT,
        PAM_USER_UNKNOWN,
        PAM_SYSTEM_ERR,
        PAM_SERVICE_ERR,
    };

    for (gsize i = 0; i < G_N_ELEMENTS(denial_codes); i++) {
        PamTestResult r;
        run_mock_pam_auth(PAM_SUCCESS, denial_codes[i], &r);

        g_assert_false(r.success);
        g_assert_error(r.error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
        g_assert_cmpint(g_atomic_int_get(&g_mock_start_calls), ==, 1);
        g_assert_cmpint(g_atomic_int_get(&g_mock_acct_calls), ==, 1);

        if (denial_codes[i] == PAM_MAXTRIES) {
            g_assert_nonnull(strstr(r.error->message, "Too many failed attempts"));
        } else {
            g_assert_cmpstr(r.error->message, ==, "Account access denied");
        }

        g_clear_error(&r.error);
    }
}

static void
test_pam_acct_mgmt_allowed_codes(void)
{
    static const int allowed_codes[] = {
        PAM_SUCCESS,
        PAM_IGNORE,
        PAM_NEW_AUTHTOK_REQD,
    };

    for (gsize i = 0; i < G_N_ELEMENTS(allowed_codes); i++) {
        PamTestResult r;
        run_mock_pam_auth(PAM_SUCCESS, allowed_codes[i], &r);

        g_assert_true(r.success);
        g_assert_no_error(r.error);
        g_assert_cmpint(g_atomic_int_get(&g_mock_start_calls), ==, 1);
        g_assert_cmpint(g_atomic_int_get(&g_mock_acct_calls), ==, 1);

        g_clear_error(&r.error);
    }
}

static void
test_pam_auth_failure_skips_acct_mgmt(void)
{
    PamTestResult r;
    run_mock_pam_auth(PAM_AUTH_ERR, PAM_SUCCESS, &r);

    g_assert_false(r.success);
    g_assert_error(r.error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_assert_cmpstr(r.error->message, ==, "Authentication failed — try again");
    g_assert_cmpint(g_atomic_int_get(&g_mock_start_calls), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&g_mock_acct_calls), ==, 0);

    g_clear_error(&r.error);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/pam/empty-password-rejected", test_pam_empty_password_rejected);
    g_test_add_func("/pam/null-password-rejected", test_pam_null_password_rejected);
    g_test_add_func("/pam/cancelled-request", test_pam_cancelled_request);
    g_test_add_func("/pam/acct-mgmt-denials-rejected", test_pam_acct_mgmt_denials_rejected);
    g_test_add_func("/pam/acct-mgmt-allowed-codes", test_pam_acct_mgmt_allowed_codes);
    g_test_add_func("/pam/auth-failure-skips-acct-mgmt", test_pam_auth_failure_skips_acct_mgmt);

    return g_test_run();
}
