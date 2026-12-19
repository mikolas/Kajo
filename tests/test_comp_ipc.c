/* test_comp_ipc.c — unit tests for compositor IPC private runtime directory,
 * lstat symlink rejection, and fallback socket lifecycle. */
#include "../src/comp/comp_server.h"
#include "../src/comp/core/comp_schema_keys.h"

#include <errno.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <talloc.h>
#include <unistd.h>
#include <wayland-server-core.h>

static CompServer *
make_test_server(void)
{
    CompServer *s = talloc_zero(NULL, CompServer);
    g_assert_nonnull(s);
    s->loop = wl_event_loop_create();
    g_assert_nonnull(s->loop);
    wl_list_init(&s->outputs);
    wl_list_init(&s->keyboards);
    wl_list_init(&s->input_devs);
    wl_list_init(&s->windows);
    wl_list_init(&s->layer_surfaces);
    wl_list_init(&s->xwayland_wins);
    return s;
}

static void
free_test_server(CompServer *s)
{
    if (!s)
        return;
    comp_ipc_finish(s);
    struct wl_event_loop *loop = s->loop;
    s->loop = NULL;
    talloc_free(s);
    if (loop)
        wl_event_loop_destroy(loop);
}

static void
format_fallback_dir(char *buf, size_t cap)
{
    int n = snprintf(buf, cap, "/tmp/kajo-runtime-%u", (unsigned)getuid());
    g_assert_cmpint(n, >, 0);
    g_assert_cmpuint((size_t)n, <, cap);
}

static void
cleanup_fallback_dir(void)
{
    char dir[128];
    format_fallback_dir(dir, sizeof(dir));

    struct stat st;
    if (lstat(dir, &st) < 0)
        return;

    if (S_ISDIR(st.st_mode)) {
        char sock[256];
        snprintf(sock, sizeof(sock), "%s/%s", dir, COMP_IPC_SOCK_NAME);
        (void)unlink(sock);
        snprintf(sock, sizeof(sock), "%s/kajo-comp-%d.sock", dir, (int)getpid());
        (void)unlink(sock);
        (void)chmod(dir, 0700);
        (void)rmdir(dir);
    } else {
        (void)unlink(dir);
    }
}

static void
test_fallback_clean(void)
{
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);

    CompServer *s = make_test_server();
    bool ok = comp_ipc_init(s);
    g_assert_true(ok);

    char expected_dir[128];
    char expected_sock[256];
    format_fallback_dir(expected_dir, sizeof(expected_dir));
    snprintf(expected_sock, sizeof(expected_sock), "%s/%s", expected_dir, COMP_IPC_SOCK_NAME);

    const char *actual = comp_ipc_socket_path(s);
    g_assert_nonnull(actual);
    g_assert_cmpstr(actual, ==, expected_sock);

    struct stat dir_st;
    g_assert_cmpint(lstat(expected_dir, &dir_st), ==, 0);
    g_assert_true(S_ISDIR(dir_st.st_mode));
    g_assert_cmpuint((unsigned)dir_st.st_uid, ==, (unsigned)getuid());
    g_assert_cmpuint((unsigned)(dir_st.st_mode & 07777), ==, 0700u);

    struct stat sock_st;
    g_assert_cmpint(lstat(expected_sock, &sock_st), ==, 0);
    g_assert_true(S_ISSOCK(sock_st.st_mode));
    g_assert_cmpuint((unsigned)(sock_st.st_mode & 07777), ==, 0600u);

    free_test_server(s);
    g_assert_cmpint(lstat(expected_sock, &sock_st), ==, -1);
    g_assert_cmpint(errno, ==, ENOENT);
    cleanup_fallback_dir();
}

static void
test_fallback_ignores_tmp_dangling_symlink(void)
{
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);

    char legacy_sock[128];
    snprintf(legacy_sock, sizeof(legacy_sock), "/tmp/kajo-comp-%u.sock", (unsigned)getuid());
    (void)unlink(legacy_sock);
    g_assert_cmpint(symlink("/tmp/nonexistent_target", legacy_sock), ==, 0);

    CompServer *s = make_test_server();
    bool ok = comp_ipc_init(s);
    g_assert_true(ok);

    const char *actual = comp_ipc_socket_path(s);
    g_assert_nonnull(actual);
    g_assert_cmpstr(actual, !=, legacy_sock);

    char expected_dir[128];
    char expected_sock[256];
    format_fallback_dir(expected_dir, sizeof(expected_dir));
    snprintf(expected_sock, sizeof(expected_sock), "%s/%s", expected_dir, COMP_IPC_SOCK_NAME);
    g_assert_cmpstr(actual, ==, expected_sock);

    struct stat legacy_st;
    g_assert_cmpint(lstat(legacy_sock, &legacy_st), ==, 0);
    g_assert_true(S_ISLNK(legacy_st.st_mode));

    free_test_server(s);
    (void)unlink(legacy_sock);
    cleanup_fallback_dir();
}

static void
test_rejects_dangling_symlink_at_target(void)
{
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);

    char dir[128];
    char sock[256];
    format_fallback_dir(dir, sizeof(dir));
    g_assert_cmpint(mkdir(dir, 0700), ==, 0);
    g_assert_cmpint(chmod(dir, 0700), ==, 0);
    snprintf(sock, sizeof(sock), "%s/%s", dir, COMP_IPC_SOCK_NAME);
    g_assert_cmpint(symlink("/tmp/nonexistent_target", sock), ==, 0);

    CompServer *s = make_test_server();
    bool ok = comp_ipc_init(s);
    g_assert_false(ok);
    g_assert_null(comp_ipc_socket_path(s));

    struct stat st;
    g_assert_cmpint(lstat(sock, &st), ==, 0);
    g_assert_true(S_ISLNK(st.st_mode));

    free_test_server(s);
    cleanup_fallback_dir();
}

static void
test_rejects_symlink_to_listening_socket(void)
{
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);

    g_autofree gchar *victim_dir = g_dir_make_tmp("kajo-ipc-victim-XXXXXX", NULL);
    g_assert_nonnull(victim_dir);
    g_autofree gchar *victim_sock = g_build_filename(victim_dir, "victim.sock", NULL);

    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    g_assert_cmpint(lfd, >=, 0);
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    g_assert_cmpuint(strlen(victim_sock), <, sizeof(addr.sun_path));
    strncpy(addr.sun_path, victim_sock, sizeof(addr.sun_path) - 1);
    g_assert_cmpint(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)), ==, 0);
    g_assert_cmpint(listen(lfd, 4), ==, 0);

    char dir[128];
    char sock[256];
    format_fallback_dir(dir, sizeof(dir));
    g_assert_cmpint(mkdir(dir, 0700), ==, 0);
    g_assert_cmpint(chmod(dir, 0700), ==, 0);
    snprintf(sock, sizeof(sock), "%s/%s", dir, COMP_IPC_SOCK_NAME);
    g_assert_cmpint(symlink(victim_sock, sock), ==, 0);

    CompServer *s = make_test_server();
    bool ok = comp_ipc_init(s);
    g_assert_false(ok);
    g_assert_null(comp_ipc_socket_path(s));

    /* Verify bind_ipc_socket never probed the symlink target with connect(). */
    int accepted = accept(lfd, NULL, NULL);
    int accept_err = errno;
    if (accepted >= 0)
        close(accepted);
    g_assert_cmpint(accepted, ==, -1);
    g_assert_true(accept_err == EAGAIN || accept_err == EWOULDBLOCK);

    struct stat st;
    g_assert_cmpint(lstat(sock, &st), ==, 0);
    g_assert_true(S_ISLNK(st.st_mode));

    free_test_server(s);
    close(lfd);
    (void)unlink(victim_sock);
    (void)rmdir(victim_dir);
    cleanup_fallback_dir();
}

static void
test_rejects_unsafe_fallback_dir(void)
{
    char dir[128];
    char verify_buf[128];
    format_fallback_dir(dir, sizeof(dir));

    /* 1. Permissive mode 0777 directory must be rejected. */
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);
    g_assert_cmpint(mkdir(dir, 0777), ==, 0);
    g_assert_cmpint(chmod(dir, 0777), ==, 0);

    CompServer *s = make_test_server();
    g_assert_false(comp_ipc_init(s));
    g_assert_null(comp_ipc_socket_path(s));
    g_assert_false(comp_ipc_fallback_runtime_dir(verify_buf, sizeof(verify_buf), false));
    g_assert_cmpint(errno, ==, EACCES);
    free_test_server(s);
    cleanup_fallback_dir();

    /* 2. Symlink at fallback dir path must be rejected even if target is 0700. */
    g_autofree gchar *real_dir = g_dir_make_tmp("kajo-ipc-real-XXXXXX", NULL);
    g_assert_nonnull(real_dir);
    g_assert_cmpint(chmod(real_dir, 0700), ==, 0);
    g_assert_cmpint(symlink(real_dir, dir), ==, 0);

    s = make_test_server();
    g_assert_false(comp_ipc_init(s));
    g_assert_null(comp_ipc_socket_path(s));
    g_assert_false(comp_ipc_fallback_runtime_dir(verify_buf, sizeof(verify_buf), false));
    g_assert_cmpint(errno, ==, ELOOP);
    free_test_server(s);
    cleanup_fallback_dir();
    (void)rmdir(real_dir);
}

static void
test_fallback_nested_socket(void)
{
    cleanup_fallback_dir();
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv(COMP_IPC_ENV_SOCKET);

    CompServer *s = make_test_server();
    s->nested_at_startup = true;
    g_assert_true(comp_ipc_init(s));

    char expected_dir[128];
    char expected_sock[256];
    format_fallback_dir(expected_dir, sizeof(expected_dir));
    snprintf(expected_sock, sizeof(expected_sock), "%s/kajo-comp-%d.sock",
             expected_dir, (int)getpid());
    g_assert_cmpstr(comp_ipc_socket_path(s), ==, expected_sock);

    free_test_server(s);
    cleanup_fallback_dir();
}

static void
test_xdg_runtime_dir_unchanged(void)
{
    g_autofree gchar *xdg_dir = g_dir_make_tmp("kajo-ipc-xdg-XXXXXX", NULL);
    g_assert_nonnull(xdg_dir);
    g_assert_cmpint(setenv("XDG_RUNTIME_DIR", xdg_dir, 1), ==, 0);
    unsetenv(COMP_IPC_ENV_SOCKET);

    CompServer *s = make_test_server();
    g_assert_true(comp_ipc_init(s));

    g_autofree gchar *expected_sock = g_build_filename(xdg_dir, COMP_IPC_SOCK_NAME, NULL);
    g_assert_cmpstr(comp_ipc_socket_path(s), ==, expected_sock);

    free_test_server(s);
    (void)rmdir(xdg_dir);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/comp_ipc/fallback_clean", test_fallback_clean);
    g_test_add_func("/comp_ipc/fallback_ignores_tmp_dangling_symlink",
                    test_fallback_ignores_tmp_dangling_symlink);
    g_test_add_func("/comp_ipc/rejects_dangling_symlink_at_target",
                    test_rejects_dangling_symlink_at_target);
    g_test_add_func("/comp_ipc/rejects_symlink_to_listening_socket",
                    test_rejects_symlink_to_listening_socket);
    g_test_add_func("/comp_ipc/rejects_unsafe_fallback_dir",
                    test_rejects_unsafe_fallback_dir);
    g_test_add_func("/comp_ipc/fallback_nested_socket", test_fallback_nested_socket);
    g_test_add_func("/comp_ipc/xdg_runtime_dir_unchanged", test_xdg_runtime_dir_unchanged);
    return g_test_run();
}
