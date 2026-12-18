#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include "../src/player/player_queue.h"
#include "../src/player/player_mpv_private.h"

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

typedef struct {
    int calls;
    KajoMpvDirtyFlags last_dirty;
    KajoMpvDirtyFlags seen_dirty;
    gint64 last_position_usec;
} MpvSpy;

static void
on_mpv_spy_state_changed(const KajoMpvState *state,
                         KajoMpvDirtyFlags dirty,
                         gpointer user_data)
{
    MpvSpy *spy = user_data;
    spy->calls++;
    spy->last_dirty = dirty;
    spy->seen_dirty |= dirty;
    spy->last_position_usec = state ? state->position_usec : -1;
}

static gboolean
quit_main_loop_cb(gpointer user_data)
{
    g_main_loop_quit(user_data);
    return G_SOURCE_REMOVE;
}

static void
test_mpv_dirty_classification(void)
{
    g_assert_cmpuint(kajo_player_mpv_classify_property("time-pos"), ==, KAJO_MPV_DIRTY_POSITION);
    g_assert_cmpuint(kajo_player_mpv_classify_property("duration"), ==, KAJO_MPV_DIRTY_PLAYBACK);
    g_assert_cmpuint(kajo_player_mpv_classify_property("pause"), ==, KAJO_MPV_DIRTY_PLAYBACK);
    g_assert_cmpuint(kajo_player_mpv_classify_property("eof-reached"), ==, KAJO_MPV_DIRTY_PLAYBACK);

    g_assert_cmpuint(kajo_player_mpv_classify_property("video-params/w"),
                     ==, (KAJO_MPV_DIRTY_STREAM_META | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("video-params/h"),
                     ==, (KAJO_MPV_DIRTY_STREAM_META | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("video-format"),
                     ==, (KAJO_MPV_DIRTY_STREAM_META | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("hwdec-current"),
                     ==, (KAJO_MPV_DIRTY_STREAM_META | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("audio-codec-name"),
                     ==, (KAJO_MPV_DIRTY_STREAM_META | KAJO_MPV_DIRTY_TELEMETRY));

    g_assert_cmpuint(kajo_player_mpv_classify_property("container-fps"), ==, KAJO_MPV_DIRTY_TELEMETRY);
    g_assert_cmpuint(kajo_player_mpv_classify_property("frame-drop-count"), ==, KAJO_MPV_DIRTY_TELEMETRY);
    g_assert_cmpuint(kajo_player_mpv_classify_property("video-params/pixelformat"), ==, KAJO_MPV_DIRTY_TELEMETRY);
    g_assert_cmpuint(kajo_player_mpv_classify_property("video-params/colormatrix"), ==, KAJO_MPV_DIRTY_TELEMETRY);
    g_assert_cmpuint(kajo_player_mpv_classify_property("audio-params/channel-count"), ==, KAJO_MPV_DIRTY_TELEMETRY);
    g_assert_cmpuint(kajo_player_mpv_classify_property("audio-params/samplerate"), ==, KAJO_MPV_DIRTY_TELEMETRY);

    g_assert_cmpuint(kajo_player_mpv_classify_property("speed"),
                     ==, (KAJO_MPV_DIRTY_CONTROLS | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("sub-delay"),
                     ==, (KAJO_MPV_DIRTY_CONTROLS | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("sub-scale"),
                     ==, (KAJO_MPV_DIRTY_CONTROLS | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("audio-delay"),
                     ==, (KAJO_MPV_DIRTY_CONTROLS | KAJO_MPV_DIRTY_TELEMETRY));

    g_assert_cmpuint(kajo_player_mpv_classify_property("sub-visibility"),
                     ==, (KAJO_MPV_DIRTY_TRACKS | KAJO_MPV_DIRTY_TELEMETRY));
    g_assert_cmpuint(kajo_player_mpv_classify_property("track-list"), ==, KAJO_MPV_DIRTY_TRACKS);
    g_assert_cmpuint(kajo_player_mpv_classify_property("chapter"), ==, KAJO_MPV_DIRTY_CHAPTERS);
    g_assert_cmpuint(kajo_player_mpv_classify_property("chapter-list"), ==, KAJO_MPV_DIRTY_CHAPTERS);

    g_assert_cmpuint(kajo_player_mpv_classify_property("unknown-prop"), ==, KAJO_MPV_DIRTY_NONE);
    g_assert_cmpuint(kajo_player_mpv_classify_property(NULL), ==, KAJO_MPV_DIRTY_NONE);
}

static void
test_mpv_position_throttling(void)
{
    MpvSpy spy = {0};
    KajoPlayerMpv *mpv = kajo_player_mpv_new_for_test(on_mpv_spy_state_changed, &spy);
    g_assert_nonnull(mpv);

    /* Simulate 60 fps playback over 2 seconds (120 ticks at ~16.67 ms steps). */
    gint64 t0 = 1000000;
    for (int frame = 0; frame < 120; frame++) {
        gint64 pos_usec = (gint64)frame * 16667;
        gint64 now_usec = t0 + pos_usec;
        kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_POSITION, pos_usec, now_usec);
        /* Getter must always return the exact latest position immediately. */
        g_assert_cmpint(kajo_player_mpv_get_position_usec(mpv), ==, pos_usec);
    }

    /* Position-only callbacks must stay at <= 4 Hz (at most 9 over 2s including t=0). */
    g_assert_cmpint(spy.calls, >=, 2);
    g_assert_cmpint(spy.calls, <=, 9);
    g_assert_cmpuint(spy.seen_dirty, ==, KAJO_MPV_DIRTY_POSITION);

    /* A pending throttled position update must flush via the one-shot timer. */
    g_assert_true(kajo_player_mpv_test_has_throttle_timer(mpv));
    int calls_before_timer = spy.calls;
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(300, quit_main_loop_cb, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);

    g_assert_cmpint(spy.calls, ==, calls_before_timer + 1);
    g_assert_cmpint(spy.last_position_usec, ==, 119 * 16667);
    g_assert_false(kajo_player_mpv_test_has_throttle_timer(mpv));

    kajo_player_mpv_free(mpv);
}

static void
test_mpv_immediate_flush_on_state_transition(void)
{
    MpvSpy spy = {0};
    KajoPlayerMpv *mpv = kajo_player_mpv_new_for_test(on_mpv_spy_state_changed, &spy);
    g_assert_nonnull(mpv);

    /* First position tick emits immediately. */
    kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_POSITION, 100000, 1000000);
    g_assert_cmpint(spy.calls, ==, 1);
    g_assert_cmpuint(spy.last_dirty, ==, KAJO_MPV_DIRTY_POSITION);
    g_assert_false(kajo_player_mpv_test_has_throttle_timer(mpv));

    /* Second tick 20 ms later in the same second is throttled and arms the timer. */
    kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_POSITION, 120000, 1020000);
    g_assert_cmpint(spy.calls, ==, 1);
    g_assert_cmpint(kajo_player_mpv_get_position_usec(mpv), ==, 120000);
    g_assert_true(kajo_player_mpv_test_has_throttle_timer(mpv));

    /* Non-position transition (e.g. pause / EOF / seek) flushes immediately
     * with both pending POSITION and PLAYBACK bits and cancels the timer. */
    kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_PLAYBACK, 120000, 1030000);
    g_assert_cmpint(spy.calls, ==, 2);
    g_assert_cmpuint(spy.last_dirty, ==, (KAJO_MPV_DIRTY_POSITION | KAJO_MPV_DIRTY_PLAYBACK));
    g_assert_cmpint(spy.last_position_usec, ==, 120000);
    g_assert_false(kajo_player_mpv_test_has_throttle_timer(mpv));

    kajo_player_mpv_free(mpv);
}

static void
test_mpv_detach_cancels_throttle_timer(void)
{
    MpvSpy spy = {0};
    KajoPlayerMpv *mpv = kajo_player_mpv_new_for_test(on_mpv_spy_state_changed, &spy);
    g_assert_nonnull(mpv);

    /* First tick flushes; second tick arms the 250 ms throttle timer. */
    kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_POSITION, 50000, 2000000);
    kajo_player_mpv_test_commit_dirty(mpv, KAJO_MPV_DIRTY_POSITION, 70000, 2020000);
    g_assert_cmpint(spy.calls, ==, 1);
    g_assert_true(kajo_player_mpv_test_has_throttle_timer(mpv));

    /* Detach twice (idempotency) must cancel the timer and suppress callbacks. */
    kajo_player_mpv_detach(mpv);
    kajo_player_mpv_detach(mpv);
    g_assert_false(kajo_player_mpv_test_has_throttle_timer(mpv));

    spy.calls = 0;
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_timeout_add(300, quit_main_loop_cb, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);

    g_assert_cmpint(spy.calls, ==, 0);

    kajo_player_mpv_free(mpv);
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
    g_test_add_func("/player/mpv_dirty_classification", test_mpv_dirty_classification);
    g_test_add_func("/player/mpv_position_throttling", test_mpv_position_throttling);
    g_test_add_func("/player/mpv_immediate_flush_on_state_transition", test_mpv_immediate_flush_on_state_transition);
    g_test_add_func("/player/mpv_detach_cancels_throttle_timer", test_mpv_detach_cancels_throttle_timer);

    return g_test_run();
}
