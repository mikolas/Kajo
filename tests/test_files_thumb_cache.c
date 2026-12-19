#include <gtk/gtk.h>
#include <gio/gio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "../src/files/files_thumb_cache.h"

static GdkTexture *
make_solid_texture(int w, int h, guint8 r, guint8 g, guint8 b)
{
    gsize len = (gsize)w * (gsize)h * 4u;
    guint8 *buf = g_malloc(len);
    for (gsize i = 0; i < len; i += 4) {
        buf[i + 0] = r;
        buf[i + 1] = g;
        buf[i + 2] = b;
        buf[i + 3] = 255;
    }
    g_autoptr(GBytes) bytes = g_bytes_new_take(buf, len);
    return gdk_memory_texture_new(w, h, GDK_MEMORY_R8G8B8A8, bytes, (gsize)w * 4u);
}

static char *
write_test_jpeg(const char *dir, const char *name, int w, int h, gboolean inject_exif_rot90)
{
    g_autoptr(GdkPixbuf) pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
    g_assert_nonnull(pb);
    gdk_pixbuf_fill(pb, 0x336699ff);

    char *path = g_build_filename(dir, name, NULL);
    g_autoptr(GError) err = NULL;

    if (!inject_exif_rot90) {
        gboolean ok = gdk_pixbuf_save(pb, path, "jpeg", &err, "quality", "75", NULL);
        g_assert_no_error(err);
        g_assert_true(ok);
        return path;
    }

    /* Save to memory buffer and inject a minimal valid EXIF APP1 segment
     * with Orientation = 6 (90 deg CW) immediately after SOI (FF D8). */
    gchar *jpeg_buf = NULL;
    gsize jpeg_len = 0;
    gboolean ok = gdk_pixbuf_save_to_buffer(pb, &jpeg_buf, &jpeg_len, "jpeg", &err, "quality", "75", NULL);
    g_assert_no_error(err);
    g_assert_true(ok);
    g_assert_cmpuint(jpeg_len, >, 2);
    g_assert_cmpuint((guint8)jpeg_buf[0], ==, 0xFF);
    g_assert_cmpuint((guint8)jpeg_buf[1], ==, 0xD8);

    /* Minimal big-endian TIFF EXIF APP1 segment:
     * FF E1 | len(00 22 = 34) | "Exif\0\0" (6)
     * TIFF header: "MM" (2) | 00 2A (2) | IFD0 offset 00 00 00 08 (4)
     * IFD0: count 00 01 (2) | Tag 01 12 (Orientation) | Type 00 03 (SHORT)
     *       | Count 00 00 00 01 | Value 00 06 00 00 (6 = Rotate 90 CW)
     *       | Next IFD 00 00 00 00 (4)
     * Total APP1 payload after FF E1 = 2 (len) + 6 + 8 + 2 + 12 + 4 = 34 bytes (0x0022). */
    static const guint8 exif_app1[] = {
        0xFF, 0xE1, 0x00, 0x22,
        'E',  'x',  'i',  'f',  0x00, 0x00,
        'M',  'M',  0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
        0x00, 0x01,
        0x01, 0x12, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x06, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };

    g_autoptr(GByteArray) out = g_byte_array_new();
    g_byte_array_append(out, (const guint8 *)jpeg_buf, 2);
    g_byte_array_append(out, exif_app1, sizeof(exif_app1));
    g_byte_array_append(out, (const guint8 *)(jpeg_buf + 2), (guint)(jpeg_len - 2));
    g_free(jpeg_buf);

    ok = g_file_set_contents(path, (const char *)out->data, (gssize)out->len, &err);
    g_assert_no_error(err);
    g_assert_true(ok);
    return path;
}

static void
wait_until_count(const int *counter, int expected)
{
    gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    while (*counter < expected && g_get_monotonic_time() < deadline) {
        if (!g_main_context_iteration(NULL, FALSE))
            g_usleep(1000);
    }
    g_assert_cmpint(*counter, ==, expected);
}

static void
drain_main_loop_ms(int ms)
{
    gint64 deadline = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < deadline) {
        if (!g_main_context_iteration(NULL, FALSE))
            g_usleep(1000);
    }
}

/* ─── Test 1: LRU Eviction & Byte Budget Enforcement ─── */

static void
test_lru_eviction_and_mru_promotion(void)
{
    /* Each 48x48 RGBA texture is 9216 bytes. Budget for 3 entries = 27648 bytes. */
    const gsize one = 48u * 48u * 4u;
    KajoFilesThumbCache *cache = kajo_files_thumb_cache_new(one * 3u, 4);
    g_assert_cmpuint(kajo_files_thumb_cache_get_max_bytes(cache), ==, one * 3u);

    g_autoptr(GdkTexture) tA = make_solid_texture(48, 48, 255, 0, 0);
    g_autoptr(GdkTexture) tB = make_solid_texture(48, 48, 0, 255, 0);
    g_autoptr(GdkTexture) tC = make_solid_texture(48, 48, 0, 0, 255);
    g_autoptr(GdkTexture) tD = make_solid_texture(48, 48, 255, 255, 0);
    g_autoptr(GdkTexture) tHuge = make_solid_texture(256, 256, 128, 128, 128);

    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///a.jpg", 100, 500, 48, tA));
    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///b.jpg", 100, 500, 48, tB));
    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///c.jpg", 100, 500, 48, tC));
    g_assert_cmpuint(kajo_files_thumb_cache_get_entry_count(cache), ==, 3);
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), ==, one * 3u);

    /* Touch A so LRU order becomes: B (oldest), C, A (newest). */
    g_autoptr(GdkTexture) hitA = kajo_files_thumb_cache_lookup(cache, "file:///a.jpg", 100, 500, 48);
    g_assert_true(hitA == tA);

    /* Insert D -> must evict B, keeping A, C, D. */
    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///d.jpg", 100, 500, 48, tD));
    g_assert_cmpuint(kajo_files_thumb_cache_get_entry_count(cache), ==, 3);
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), ==, one * 3u);

    g_autoptr(GdkTexture) missB = kajo_files_thumb_cache_lookup(cache, "file:///b.jpg", 100, 500, 48);
    g_assert_null(missB);

    g_autoptr(GdkTexture) stillA = kajo_files_thumb_cache_lookup(cache, "file:///a.jpg", 100, 500, 48);
    g_autoptr(GdkTexture) stillC = kajo_files_thumb_cache_lookup(cache, "file:///c.jpg", 100, 500, 48);
    g_autoptr(GdkTexture) stillD = kajo_files_thumb_cache_lookup(cache, "file:///d.jpg", 100, 500, 48);
    g_assert_nonnull(stillA);
    g_assert_nonnull(stillC);
    g_assert_nonnull(stillD);

    /* Oversized texture (> max_bytes) must not be inserted or breach budget. */
    g_assert_false(kajo_files_thumb_cache_insert(cache, "file:///huge.jpg", 100, 500, 256, tHuge));
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), <=, one * 3u);

    kajo_files_thumb_cache_clear(cache);
    g_assert_cmpuint(kajo_files_thumb_cache_get_entry_count(cache), ==, 0);
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), ==, 0);

    kajo_files_thumb_cache_free(cache);
}

/* ─── Test 2: Key Invalidation on mtime_sec, file_size, and scale_factor ─── */

static void
test_key_invalidation(void)
{
    g_assert_cmpint(kajo_files_thumb_target_px_for_scale(0), ==, 48);
    g_assert_cmpint(kajo_files_thumb_target_px_for_scale(1), ==, 48);
    g_assert_cmpint(kajo_files_thumb_target_px_for_scale(2), ==, 96);
    g_assert_cmpint(kajo_files_thumb_target_px_for_scale(3), ==, 144);
    g_assert_cmpint(kajo_files_thumb_target_px_for_scale(8), ==, 256);

    KajoFilesThumbCache *cache = kajo_files_thumb_cache_new(0, 0);
    g_autoptr(GdkTexture) t1x = make_solid_texture(48, 48, 10, 20, 30);
    g_autoptr(GdkTexture) t2x = make_solid_texture(96, 96, 40, 50, 60);

    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///photo.jpg", 1700000000, 4096, 48, t1x));

    /* Exact match hits. */
    g_autoptr(GdkTexture) hit = kajo_files_thumb_cache_lookup(cache, "file:///photo.jpg", 1700000000, 4096, 48);
    g_assert_true(hit == t1x);

    /* Changed mtime_sec misses. */
    g_assert_null(kajo_files_thumb_cache_lookup(cache, "file:///photo.jpg", 1700000001, 4096, 48));

    /* Changed file_size misses. */
    g_assert_null(kajo_files_thumb_cache_lookup(cache, "file:///photo.jpg", 1700000000, 8192, 48));

    /* Changed scale (target_px=96) misses until inserted separately. */
    g_assert_null(kajo_files_thumb_cache_lookup(cache, "file:///photo.jpg", 1700000000, 4096, 96));
    g_assert_true(kajo_files_thumb_cache_insert(cache, "file:///photo.jpg", 1700000000, 4096, 96, t2x));
    g_autoptr(GdkTexture) hit2x = kajo_files_thumb_cache_lookup(cache, "file:///photo.jpg", 1700000000, 4096, 96);
    g_assert_true(hit2x == t2x);

    /* Changed URI misses. */
    g_assert_null(kajo_files_thumb_cache_lookup(cache, "file:///other.jpg", 1700000000, 4096, 48));

    kajo_files_thumb_cache_free(cache);
}

/* ─── Test 3: URI-First Eligibility & Remote GVFS Size Guard ─── */

static void
test_eligibility_local_and_remote(void)
{
    g_autoptr(GFile) local = g_file_new_for_uri("file:///tmp/photo.jpg");
    g_autoptr(GFile) sftp = g_file_new_for_uri("sftp://server.local/photos/pic.jpg");
    g_autoptr(GFile) smb = g_file_new_for_uri("smb://nas/share/pic.png");
    g_autoptr(GFile) archive = g_file_new_for_uri("archive:///tmp/a.zip/pic.png");
    g_autoptr(GFile) network = g_file_new_for_uri("network:///");

    /* Local files up to 64 MiB allowed (covers 4000x3000+ photos). */
    g_assert_true(kajo_files_thumb_should_load(local, "image/jpeg", 12ULL * 1024ULL * 1024ULL, FALSE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(local, "image/jpeg", 100ULL * 1024ULL * 1024ULL, FALSE, FALSE));

    /* Remote GVFS files allowed up to 2 MiB guard. */
    g_assert_true(kajo_files_thumb_should_load(sftp, "image/jpeg", 1024ULL * 1024ULL, FALSE, FALSE));
    g_assert_true(kajo_files_thumb_should_load(smb, "image/png", 2ULL * 1024ULL * 1024ULL, FALSE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(sftp, "image/jpeg", 3ULL * 1024ULL * 1024ULL, FALSE, FALSE));

    /* Virtual non-stream schemes, directories, mountables, non-images, 0-byte files skipped. */
    g_assert_false(kajo_files_thumb_should_load(archive, "image/png", 4096, FALSE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(network, "image/png", 4096, FALSE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(local, "text/plain", 4096, FALSE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(local, "image/jpeg", 4096, TRUE, FALSE));
    g_assert_false(kajo_files_thumb_should_load(local, "image/jpeg", 4096, FALSE, TRUE));
    g_assert_false(kajo_files_thumb_should_load(local, "image/jpeg", 0, FALSE, FALSE));
}

/* ─── Test 4: Scaled Decode of 40 x 4000x3000 Photos, Budget & Zero-Decode Cache Hits ─── */

typedef struct {
    int completed;
    int succeeded;
    int cancelled;
    int destroyed;
    int last_w;
    int last_h;
} LoadBatchState;

static void
on_batch_thumb_loaded(GdkTexture *tex, const GError *err, gpointer user_data)
{
    LoadBatchState *st = user_data;
    st->completed++;
    if (err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        st->cancelled++;
        return;
    }
    if (tex) {
        st->succeeded++;
        st->last_w = gdk_texture_get_width(tex);
        st->last_h = gdk_texture_get_height(tex);
    }
}

static void
on_batch_destroy(gpointer user_data)
{
    LoadBatchState *st = user_data;
    st->destroyed++;
}

static void
test_scaled_decode_40_photos_and_cache_hits(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-thumb-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_assert_nonnull(tmp_dir);

    /* Create one 4000x3000 JPEG and hardlink/copy it into 40 distinct paths. */
    g_autofree char *master_path = write_test_jpeg(tmp_dir, "photo_00.jpg", 4000, 3000, FALSE);
    g_autofree char *master_data = NULL;
    gsize master_len = 0;
    g_assert_true(g_file_get_contents(master_path, &master_data, &master_len, &err));
    g_assert_no_error(err);

    GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
    g_ptr_array_add(files, g_file_new_for_path(master_path));
    for (int i = 1; i < 40; i++) {
        g_autofree char *p = g_strdup_printf("%s/photo_%02d.jpg", tmp_dir, i);
        g_assert_true(g_file_set_contents(p, master_data, (gssize)master_len, &err));
        g_assert_no_error(err);
        g_ptr_array_add(files, g_file_new_for_path(p));
    }

    KajoFilesThumbCache *cache = kajo_files_thumb_cache_new(
        KAJO_FILES_THUMB_DEFAULT_BUDGET_BYTES,
        KAJO_FILES_THUMB_DEFAULT_MAX_WORKERS
    );

    LoadBatchState st = {0};
    for (guint i = 0; i < files->len; i++) {
        GFile *f = g_ptr_array_index(files, i);
        g_autofree char *uri = g_file_get_uri(f);
        kajo_files_thumb_cache_load_async(
            cache, f, uri, 1700000000, master_len,
            kajo_files_thumb_target_px_for_scale(2), /* 2x HiDPI = 96px */
            NULL, on_batch_thumb_loaded, &st, on_batch_destroy
        );
    }

    /* Concurrency cap: active workers must never exceed 4. */
    g_assert_cmpuint(kajo_files_thumb_cache_get_active_workers(cache), <=, 4);

    wait_until_count(&st.completed, 40);
    g_assert_cmpint(st.succeeded, ==, 40);
    g_assert_cmpint(st.destroyed, ==, 40);
    g_assert_cmpint(st.last_w, ==, 96);
    g_assert_cmpint(st.last_h, ==, 72); /* 4:3 aspect ratio preserved */
    g_assert_cmpuint(kajo_files_thumb_cache_get_entry_count(cache), ==, 40);
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), ==, 40u * 96u * 72u * 4u);
    g_assert_cmpuint(kajo_files_thumb_cache_get_bytes(cache), <, KAJO_FILES_THUMB_DEFAULT_BUDGET_BYTES);
    g_assert_cmpuint(kajo_files_thumb_cache_get_decode_count(cache), ==, 40);

    /* Scroll back up over all 40 photos: must serve from cache with ZERO new decodes. */
    LoadBatchState hit_st = {0};
    for (guint i = 0; i < files->len; i++) {
        GFile *f = g_ptr_array_index(files, i);
        g_autofree char *uri = g_file_get_uri(f);
        kajo_files_thumb_cache_load_async(
            cache, f, uri, 1700000000, master_len,
            kajo_files_thumb_target_px_for_scale(2),
            NULL, on_batch_thumb_loaded, &hit_st, on_batch_destroy
        );
    }
    g_assert_cmpint(hit_st.completed, ==, 40);
    g_assert_cmpint(hit_st.succeeded, ==, 40);
    g_assert_cmpint(hit_st.destroyed, ==, 40);
    g_assert_cmpuint(kajo_files_thumb_cache_get_decode_count(cache), ==, 40);

    /* Check 1x (48px -> 48x36) and 3x (144px -> 144x108). */
    GFile *first = g_ptr_array_index(files, 0);
    g_autofree char *first_uri = g_file_get_uri(first);
    LoadBatchState s1 = {0}, s3 = {0};
    kajo_files_thumb_cache_load_async(cache, first, first_uri, 1700000000, master_len,
                                      kajo_files_thumb_target_px_for_scale(1),
                                      NULL, on_batch_thumb_loaded, &s1, NULL);
    kajo_files_thumb_cache_load_async(cache, first, first_uri, 1700000000, master_len,
                                      kajo_files_thumb_target_px_for_scale(3),
                                      NULL, on_batch_thumb_loaded, &s3, NULL);
    wait_until_count(&s1.completed, 1);
    wait_until_count(&s3.completed, 1);
    g_assert_cmpint(s1.last_w, ==, 48);
    g_assert_cmpint(s1.last_h, ==, 36);
    g_assert_cmpint(s3.last_w, ==, 144);
    g_assert_cmpint(s3.last_h, ==, 108);

    kajo_files_thumb_cache_free(cache);

    for (guint i = 0; i < files->len; i++) {
        GFile *f = g_ptr_array_index(files, i);
        g_file_delete(f, NULL, NULL);
    }
    g_ptr_array_unref(files);
    g_rmdir(tmp_dir);
}

/* ─── Test 5: EXIF Orientation Handling (1x and 2x) ─── */

static void
test_exif_orientation(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-thumb-exif-XXXXXX", &err);
    g_assert_no_error(err);

    /* Stored pixels are 400x200 landscape, with EXIF Orientation=6 (rotate 90 CW)
     * so the upright image MUST be 200x400 portrait (24x48 at 1x, 48x96 at 2x). */
    g_autofree char *path = write_test_jpeg(tmp_dir, "rot90.jpg", 400, 200, TRUE);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autofree char *uri = g_file_get_uri(file);

    KajoFilesThumbCache *cache = kajo_files_thumb_cache_new(0, 0);
    LoadBatchState s1 = {0}, s2 = {0};

    kajo_files_thumb_cache_load_async(cache, file, uri, 100, 1234,
                                      kajo_files_thumb_target_px_for_scale(1),
                                      NULL, on_batch_thumb_loaded, &s1, NULL);
    kajo_files_thumb_cache_load_async(cache, file, uri, 100, 1234,
                                      kajo_files_thumb_target_px_for_scale(2),
                                      NULL, on_batch_thumb_loaded, &s2, NULL);
    wait_until_count(&s1.completed, 1);
    wait_until_count(&s2.completed, 1);

    g_assert_cmpint(s1.succeeded, ==, 1);
    g_assert_cmpint(s1.last_w, ==, 24);
    g_assert_cmpint(s1.last_h, ==, 48);

    g_assert_cmpint(s2.succeeded, ==, 1);
    g_assert_cmpint(s2.last_w, ==, 48);
    g_assert_cmpint(s2.last_h, ==, 96);

    kajo_files_thumb_cache_free(cache);
    g_unlink(path);
    g_rmdir(tmp_dir);
}

/* ─── Test 6: Deduplication, Partial Cancellation, GWeakRef & Teardown Safety ─── */

typedef struct {
    GWeakRef target_ref;
    int callback_ran;
    int target_was_alive;
    int *destroyed_counter;
} WeakGuardCtx;

static void
weak_guard_ctx_free(gpointer data)
{
    WeakGuardCtx *ctx = data;
    if (ctx->destroyed_counter)
        (*ctx->destroyed_counter)++;
    g_weak_ref_clear(&ctx->target_ref);
    g_free(ctx);
}

static void
on_weak_guard_ready(GdkTexture *tex, const GError *err G_GNUC_UNUSED, gpointer user_data)
{
    WeakGuardCtx *ctx = user_data;
    ctx->callback_ran++;
    g_autoptr(GObject) obj = g_weak_ref_get(&ctx->target_ref);
    if (obj && tex)
        ctx->target_was_alive++;
}

static void
test_deduplication_cancellation_and_teardown(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-thumb-cancel-XXXXXX", &err);
    g_assert_no_error(err);

    g_autofree char *p1 = write_test_jpeg(tmp_dir, "dup.jpg", 800, 600, FALSE);
    g_autofree char *p2 = write_test_jpeg(tmp_dir, "partial.jpg", 800, 600, FALSE);
    g_autofree char *p3 = write_test_jpeg(tmp_dir, "weak.jpg", 800, 600, FALSE);
    g_autoptr(GFile) f1 = g_file_new_for_path(p1);
    g_autoptr(GFile) f2 = g_file_new_for_path(p2);
    g_autoptr(GFile) f3 = g_file_new_for_path(p3);
    g_autofree char *u1 = g_file_get_uri(f1);
    g_autofree char *u2 = g_file_get_uri(f2);
    g_autofree char *u3 = g_file_get_uri(f3);

    KajoFilesThumbCache *cache = kajo_files_thumb_cache_new(0, 4);

    /* 6a. Pre-cancelled GCancellable never spawns a worker. */
    g_autoptr(GCancellable) pre_cancel = g_cancellable_new();
    g_cancellable_cancel(pre_cancel);
    LoadBatchState pre_st = {0};
    kajo_files_thumb_cache_load_async(cache, f1, u1, 10, 100, 48,
                                      pre_cancel, on_batch_thumb_loaded, &pre_st, on_batch_destroy);
    g_assert_cmpint(pre_st.completed, ==, 1);
    g_assert_cmpint(pre_st.cancelled, ==, 1);
    g_assert_cmpint(pre_st.destroyed, ==, 1);
    g_assert_cmpuint(kajo_files_thumb_cache_get_decode_count(cache), ==, 0);

    /* 6b. Deduplication: 6 concurrent requests for identical key -> exactly 1 worker decode. */
    LoadBatchState dup_st = {0};
    for (int i = 0; i < 6; i++) {
        kajo_files_thumb_cache_load_async(cache, f1, u1, 10, 100, 96,
                                          NULL, on_batch_thumb_loaded, &dup_st, on_batch_destroy);
    }
    wait_until_count(&dup_st.completed, 6);
    g_assert_cmpint(dup_st.succeeded, ==, 6);
    g_assert_cmpint(dup_st.destroyed, ==, 6);
    g_assert_cmpuint(kajo_files_thumb_cache_get_decode_count(cache), ==, 1);

    /* 6c. Partial cancellation of deduplicated waiters: cancelling waiter A must NOT
     *     cancel waiter B for the same key. */
    g_autoptr(GCancellable) cancelA = g_cancellable_new();
    g_autoptr(GCancellable) cancelB = g_cancellable_new();
    LoadBatchState stA = {0}, stB = {0};
    kajo_files_thumb_cache_load_async(cache, f2, u2, 20, 200, 96,
                                      cancelA, on_batch_thumb_loaded, &stA, on_batch_destroy);
    kajo_files_thumb_cache_load_async(cache, f2, u2, 20, 200, 96,
                                      cancelB, on_batch_thumb_loaded, &stB, on_batch_destroy);
    g_cancellable_cancel(cancelA);
    g_assert_cmpint(stA.cancelled, ==, 1);
    g_assert_cmpint(stA.destroyed, ==, 1);

    wait_until_count(&stB.completed, 1);
    g_assert_cmpint(stB.succeeded, ==, 1);
    g_assert_cmpint(stB.destroyed, ==, 1);

    /* 6d. GWeakRef guard: target object destroyed before decode completes. */
    GObject *ephemeral = g_object_new(G_TYPE_OBJECT, NULL);
    int weak_destroyed = 0;
    WeakGuardCtx *wctx = g_new0(WeakGuardCtx, 1);
    g_weak_ref_init(&wctx->target_ref, ephemeral);
    wctx->destroyed_counter = &weak_destroyed;
    kajo_files_thumb_cache_load_async(cache, f3, u3, 30, 300, 96,
                                      NULL, on_weak_guard_ready, wctx, weak_guard_ctx_free);
    g_object_unref(ephemeral); /* target gone before main loop drains */
    wait_until_count(&weak_destroyed, 1);

    /* 6e. Freeing cache mid-decode cancels in-flight workers and destroys all waiters cleanly. */
    kajo_files_thumb_cache_clear(cache);
    LoadBatchState tear_st = {0};
    g_autoptr(GCancellable) c_tear1 = g_cancellable_new();
    g_autoptr(GCancellable) c_tear2 = g_cancellable_new();
    kajo_files_thumb_cache_load_async(cache, f1, u1, 99, 100, 48,
                                      c_tear1, on_batch_thumb_loaded, &tear_st, on_batch_destroy);
    kajo_files_thumb_cache_load_async(cache, f2, u2, 99, 200, 48,
                                      c_tear2, on_batch_thumb_loaded, &tear_st, on_batch_destroy);
    kajo_files_thumb_cache_free(cache);

    /* Waiter destroy notifies must have run deterministically during cache_free. */
    g_assert_cmpint(tear_st.destroyed, ==, 2);

    /* Cancelling caller cancellables after cache_free must be a safe no-op. */
    g_cancellable_cancel(c_tear1);
    g_cancellable_cancel(c_tear2);

    /* Drain main loop so any winding-down worker GTasks complete safely without touching freed cache. */
    drain_main_loop_ms(50);

    g_unlink(p1);
    g_unlink(p2);
    g_unlink(p3);
    g_rmdir(tmp_dir);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/files/thumb-cache/lru-eviction", test_lru_eviction_and_mru_promotion);
    g_test_add_func("/files/thumb-cache/key-invalidation", test_key_invalidation);
    g_test_add_func("/files/thumb-cache/eligibility-local-remote", test_eligibility_local_and_remote);
    g_test_add_func("/files/thumb-cache/scaled-decode-40-photos", test_scaled_decode_40_photos_and_cache_hits);
    g_test_add_func("/files/thumb-cache/exif-orientation", test_exif_orientation);
    g_test_add_func("/files/thumb-cache/dedup-cancel-teardown", test_deduplication_cancellation_and_teardown);

    return g_test_run();
}
