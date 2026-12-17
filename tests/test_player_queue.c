#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include "../src/player/player_queue.h"
#include "../src/player/player_mpv.h"

static void
test_format_time(void)
{
    g_autofree char *t0 = kajo_player_format_time(0);
    g_assert_cmpstr(t0, ==, "00:00");

    g_autofree char *tneg = kajo_player_format_time(-5000000);
    g_assert_cmpstr(tneg, ==, "00:00");

    g_autofree char *t9 = kajo_player_format_time(9 * G_USEC_PER_SEC);
    g_assert_cmpstr(t9, ==, "00:09");

    g_autofree char *t252 = kajo_player_format_time(252 * G_USEC_PER_SEC);
    g_assert_cmpstr(t252, ==, "04:12");

    g_autofree char *t6138 = kajo_player_format_time(6138LL * G_USEC_PER_SEC);
    g_assert_cmpstr(t6138, ==, "01:42:18");
}

static void
test_format_size(void)
{
    g_autofree char *s0 = kajo_player_format_size(512);
    g_assert_cmpstr(s0, ==, "512 B");

    g_autofree char *s_kb = kajo_player_format_size(2048);
    g_assert_cmpstr(s_kb, ==, "2.0 KB");

    g_autofree char *s_mb = kajo_player_format_size(10 * 1024 * 1024);
    g_assert_cmpstr(s_mb, ==, "10.0 MB");

    g_autofree char *s_gb = kajo_player_format_size(2ULL * 1024 * 1024 * 1024);
    g_assert_cmpstr(s_gb, ==, "2.00 GB");
}

static void
test_supported_media_detection(void)
{
    g_assert_true(kajo_player_is_supported_media("video/x-matroska", "movie.mkv"));
    g_assert_true(kajo_player_is_supported_media("video/mp4", "clip.mp4"));
    g_assert_true(kajo_player_is_supported_media("audio/flac", "track.flac"));
    g_assert_true(kajo_player_is_supported_media(NULL, "demo.webm"));
    g_assert_true(kajo_player_is_supported_media("application/ogg", "song.ogg"));

    g_assert_false(kajo_player_is_supported_media("text/plain", "notes.txt"));
    g_assert_false(kajo_player_is_supported_media("image/png", "photo.png"));

    g_assert_false(kajo_player_is_audio_only("video/mp4", "clip.mp4"));
    g_assert_false(kajo_player_is_audio_only(NULL, "movie.mkv"));
    g_assert_true(kajo_player_is_audio_only("audio/mpeg", "song.mp3"));
    g_assert_true(kajo_player_is_audio_only(NULL, "album.flac"));
}

static void
test_media_track_lifecycle(void)
{
    g_autoptr(GFile) file = g_file_new_for_path("/tmp/sample_video.mkv");
    KajoMediaTrack *track = kajo_media_track_new(file, "sample_video.mkv", "video/x-matroska", 1048576);
    g_assert_nonnull(track);
    g_assert_cmpstr(track->display_name, ==, "sample_video.mkv");
    g_assert_cmpstr(track->content_type, ==, "video/x-matroska");
    g_assert_cmpuint(track->size, ==, 1048576);
    g_assert_false(track->is_audio_only);
    kajo_media_track_free(track);
}

static void
test_mpv_track_format_label(void)
{
    KajoMpvTrack sub_track = {
        .id = 2,
        .type = KAJO_MPV_TRACK_SUB,
        .selected = TRUE,
        .is_default = TRUE,
        .external = FALSE,
        .title = (char *)"Full Dialogue",
        .lang = (char *)"eng",
        .codec = (char *)"ass",
        .channels = 0,
        .samplerate = 0,
    };
    g_autofree char *sub_lbl = kajo_mpv_track_format_label(&sub_track);
    g_assert_cmpstr(sub_lbl, ==, "#2  Full Dialogue (ENG)  [ASS] • DEF");

    KajoMpvTrack audio_track = {
        .id = 1,
        .type = KAJO_MPV_TRACK_AUDIO,
        .selected = TRUE,
        .is_default = FALSE,
        .external = FALSE,
        .title = NULL,
        .lang = (char *)"jpn",
        .codec = (char *)"flac",
        .channels = 6,
        .samplerate = 48000,
    };
    g_autofree char *aud_lbl = kajo_mpv_track_format_label(&audio_track);
    g_assert_cmpstr(aud_lbl, ==, "#1  JPN  [FLAC 6ch]");
}

static void
on_test_queue_track_selected(const KajoMediaTrack *track G_GNUC_UNUSED,
                             int index G_GNUC_UNUSED,
                             int total G_GNUC_UNUSED,
                             gpointer user_data)
{
    int *call_count = user_data;
    (*call_count)++;
}

static void
test_queue_detach_clears_callback(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *tmp_dir = g_dir_make_tmp("kajo-queue-detach-XXXXXX", &err);
    g_assert_no_error(err);
    g_assert_nonnull(tmp_dir);

    g_autofree char *path_a = g_build_filename(tmp_dir, "clip_a.mp4", NULL);
    g_autofree char *path_b = g_build_filename(tmp_dir, "clip_b.mp4", NULL);
    g_assert_true(g_file_set_contents(path_a, "a", 1, &err));
    g_assert_no_error(err);
    g_assert_true(g_file_set_contents(path_b, "b", 1, &err));
    g_assert_no_error(err);

    g_autoptr(GFile) file_a = g_file_new_for_path(path_a);
    g_autoptr(GFile) file_b = g_file_new_for_path(path_b);
    GFile *files[2] = { file_a, file_b };

    int call_count = 0;
    KajoPlayerQueue *queue = kajo_player_queue_new(NULL, NULL, on_test_queue_track_selected, &call_count);
    g_assert_nonnull(queue);

    /* Sanity check: callback fires before detach */
    kajo_player_queue_load_file_and_siblings(queue, file_a);
    g_assert_cmpint(call_count, ==, 1);

    /* After detach, callback must never fire again */
    kajo_player_queue_detach(queue);
    call_count = 0;

    kajo_player_queue_load_file_and_siblings(queue, file_a);
    g_assert_cmpint(call_count, ==, 0);

    kajo_player_queue_set_files(queue, files, 2);
    g_assert_cmpint(call_count, ==, 0);

    g_assert_true(kajo_player_queue_next(queue));
    g_assert_cmpint(call_count, ==, 0);

    kajo_player_queue_free(queue);
    g_remove(path_a);
    g_remove(path_b);
    g_rmdir(tmp_dir);
}

int
main(int argc, char *argv[])
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/player/format_time", test_format_time);
    g_test_add_func("/player/format_size", test_format_size);
    g_test_add_func("/player/media_detection", test_supported_media_detection);
    g_test_add_func("/player/track_lifecycle", test_media_track_lifecycle);
    g_test_add_func("/player/mpv_track_label", test_mpv_track_format_label);
    g_test_add_func("/player/queue_detach", test_queue_detach_clears_callback);

    return g_test_run();
}
