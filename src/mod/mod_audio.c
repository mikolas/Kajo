#include "mod_audio.h"
#include <pulse/pulseaudio.h>
#include <math.h>
#include <string.h>

#define FFT_SIZE 512

typedef enum {
    CMD_OPEN = 0,
    CMD_SET_ENGINE,
    CMD_STOP,
    CMD_SET_PAUSED,
    CMD_SEEK,
    CMD_SET_SUBSONG,
    CMD_APPLY_DSP
} AudioCmdType;

typedef struct {
    AudioCmdType          type;
    guint64               generation;
    guint64               seq;

    /* CMD_OPEN */
    gchar                *path;
    int                   subsong_1based;
    KajoModDspConfig      dsp;
    gchar                *archive_nfo_name;
    gchar                *archive_nfo_text;
    gboolean              start_playing;
    KajoModAudioOpenCb    open_cb;

    /* CMD_SET_ENGINE */
    KajoModEngine        *eng;

    /* CMD_SET_PAUSED */
    gboolean              paused;

    /* CMD_SEEK */
    double                target_sec;

    /* CMD_SET_SUBSONG */
    KajoModAudioSubsongCb subsong_cb;

    /* Callback user data (CMD_OPEN / CMD_SET_SUBSONG) */
    gpointer              user_data;
    GDestroyNotify        destroy;
} AudioCmd;

typedef enum {
    IDLE_SONG_ENDED = 0,
    IDLE_OPEN_DONE,
    IDLE_SUBSONG_DONE
} AudioIdleType;

typedef struct {
    KajoModAudio         *audio;
    guint                 source_id;
    AudioIdleType         type;
    guint64               generation;

    gboolean              ok;
    gboolean              has_meta;
    KajoModMetadata       meta;
    GError               *error;

    KajoModAudioOpenCb    open_cb;
    KajoModAudioSubsongCb subsong_cb;
    gpointer              user_data;
    GDestroyNotify        destroy;
} AudioIdleTask;

struct _KajoModAudio {
    /* Command queue & lifecycle lock (never held across engine or PulseAudio I/O) */
    GMutex                  cmd_lock;
    GCond                   cmd_cond;
    GThread                *thread;
    gboolean                quit;
    pa_mainloop            *ml;
    GQueue                  cmd_queue;
    guint64                 latest_generation;
    guint64                 cmd_seq;
    double                  desired_volume;
    gboolean                desired_vis_mapped;

    KajoModAudioSongEndedCb song_ended_cb;
    gpointer                song_ended_user_data;
    GDestroyNotify          song_ended_destroy;
    GPtrArray              *pending_idles; /* AudioIdleTask * */

    /* Snapshot lock (narrow lock protecting only double-buffered snapshot copy) */
    GMutex                  snap_lock;
    KajoModAudioSnapshot    snap_buf[2];
    int                     snap_active_idx;
    gboolean                snap_has_eng;
    gboolean                snap_paused;
    guint64                 snap_optimistic_seq;

    /* Exclusively owned by audio_worker_thread (never touched by UI thread) */
    KajoModEngine          *eng;
    gboolean                playing;
    gboolean                paused;
    gboolean                flush_pending;
    gboolean                song_ended_fired;
    guint64                 worker_generation;
    guint64                 worker_applied_seq;
    KajoModAudioSnapshot    worker_snap;

    /* Read-only after kajo_mod_audio_new() */
    float                   hann[FFT_SIZE];
};

static void
audio_cmd_free(AudioCmd *cmd)
{
    if (!cmd) return;
    g_free(cmd->path);
    g_free(cmd->archive_nfo_name);
    g_free(cmd->archive_nfo_text);
    if (cmd->eng) {
        kajo_mod_engine_free(cmd->eng);
        cmd->eng = NULL;
    }
    if (cmd->destroy && cmd->user_data) {
        cmd->destroy(cmd->user_data);
    }
    g_free(cmd);
}

static void
audio_idle_task_free(AudioIdleTask *task)
{
    if (!task) return;
    if (task->has_meta) {
        kajo_mod_metadata_clear(&task->meta);
    }
    g_clear_error(&task->error);
    if (task->destroy && task->user_data) {
        task->destroy(task->user_data);
    }
    g_free(task);
}

static void
wake_audio_worker_locked(KajoModAudio *audio)
{
    g_cond_broadcast(&audio->cmd_cond);
    if (audio->ml) {
        pa_mainloop_wakeup(audio->ml);
    }
}

static gboolean
on_audio_idle_dispatch(gpointer data)
{
    AudioIdleTask *task = (AudioIdleTask *)data;
    KajoModAudio *audio = task->audio;

    g_mutex_lock(&audio->cmd_lock);
    g_ptr_array_remove_fast(audio->pending_idles, task);
    task->source_id = 0;

    gboolean quit  = audio->quit;
    gboolean stale = (task->generation != audio->latest_generation);
    KajoModAudioSongEndedCb se_cb = audio->song_ended_cb;
    gpointer                se_ud = audio->song_ended_user_data;
    g_mutex_unlock(&audio->cmd_lock);

    if (!quit && !stale) {
        switch (task->type) {
        case IDLE_SONG_ENDED:
            if (se_cb) {
                se_cb(se_ud);
            }
            break;
        case IDLE_OPEN_DONE:
            if (task->open_cb) {
                task->open_cb(task->generation,
                              task->has_meta ? &task->meta : NULL,
                              task->error,
                              task->user_data);
            }
            break;
        case IDLE_SUBSONG_DONE:
            if (task->subsong_cb) {
                task->subsong_cb(task->generation,
                                 task->ok,
                                 task->has_meta ? &task->meta : NULL,
                                 task->user_data);
            }
            break;
        }
    }

    audio_idle_task_free(task);
    return G_SOURCE_REMOVE;
}

static void
schedule_idle_task(KajoModAudio *audio, AudioIdleTask *task)
{
    g_mutex_lock(&audio->cmd_lock);
    if (audio->quit || task->generation != audio->latest_generation) {
        g_mutex_unlock(&audio->cmd_lock);
        audio_idle_task_free(task);
        return;
    }
    task->audio = audio;
    g_ptr_array_add(audio->pending_idles, task);
    task->source_id = g_idle_add(on_audio_idle_dispatch, task);
    g_mutex_unlock(&audio->cmd_lock);
}

static void
on_pa_stream_write(pa_stream *s G_GNUC_UNUSED,
                   size_t     nbytes G_GNUC_UNUSED,
                   void      *userdata G_GNUC_UNUSED)
{
    /* Presence of a write callback ensures PulseAudio wakes pa_mainloop_iterate()
     * whenever the playback buffer has room for more PCM frames. */
}

static void
fft_radix2_512(float re[FFT_SIZE], float im[FFT_SIZE])
{
    int j = 0;
    for (int i = 0; i < FFT_SIZE; i++) {
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
        int m = FFT_SIZE >> 1;
        while (m >= 1 && j >= m) {
            j -= m;
            m >>= 1;
        }
        j += m;
    }

    for (int len = 2; len <= FFT_SIZE; len <<= 1) {
        int half = len >> 1;
        double ang = -2.0 * G_PI / (double)len;
        float wlen_r = (float)cos(ang);
        float wlen_i = (float)sin(ang);
        for (int i = 0; i < FFT_SIZE; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (int k = 0; k < half; k++) {
                int u = i + k;
                int v = i + k + half;
                float tr = wr * re[v] - wi * im[v];
                float ti = wr * im[v] + wi * re[v];
                re[v] = re[u] - tr;
                im[v] = im[u] - ti;
                re[u] += tr;
                im[u] += ti;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

static void
update_scope_and_fft(KajoModAudio  *audio,
                     const int16_t *stereo_frames,
                     int            n_frames,
                     gboolean       vis_mapped)
{
    if (!vis_mapped || n_frames <= 0) return;

    int scope_n = MIN(n_frames, KAJO_MOD_SCOPE_SAMPLES);
    for (int i = 0; i < scope_n; i++) {
        audio->worker_snap.scope_l[i] = (float)stereo_frames[i * 2] / 32768.0f;
        audio->worker_snap.scope_r[i] = (float)stereo_frames[i * 2 + 1] / 32768.0f;
    }
    for (int i = scope_n; i < KAJO_MOD_SCOPE_SAMPLES; i++) {
        audio->worker_snap.scope_l[i] = 0.0f;
        audio->worker_snap.scope_r[i] = 0.0f;
    }

    float re[FFT_SIZE];
    float im[FFT_SIZE];
    for (int i = 0; i < FFT_SIZE; i++) {
        if (i < n_frames) {
            float mono = ((float)stereo_frames[i * 2] + (float)stereo_frames[i * 2 + 1]) / 65536.0f;
            re[i] = mono * audio->hann[i];
        } else {
            re[i] = 0.0f;
        }
        im[i] = 0.0f;
    }

    fft_radix2_512(re, im);

    /* 16 logarithmic bin ranges across 0..255 (93.75 Hz per bin at 48 kHz) */
    static const int k_bin_edges[17] = {
        1, 2, 3, 4, 6, 8, 11, 15, 21, 29, 40, 55, 76, 105, 145, 195, 255
    };

    for (int b = 0; b < KAJO_MOD_FFT_BANDS; b++) {
        int b0 = k_bin_edges[b];
        int b1 = MAX(b0, k_bin_edges[b + 1]);
        float sum = 0.0f;
        for (int k = b0; k <= b1 && k < (FFT_SIZE / 2); k++) {
            float mag = sqrtf(re[k] * re[k] + im[k] * im[k]) / (float)(FFT_SIZE / 4);
            if (mag > sum) sum = mag;
        }
        /* Convert amplitude to dB scale (-56 dB .. 0 dB) */
        float db = 20.0f * log10f(sum + 1e-5f);
        float norm = (db + 52.0f) / 48.0f;
        norm = CLAMP(norm, 0.03f, 1.0f);

        float prev = audio->worker_snap.fft_bands[b];
        float cur  = (norm > prev) ? (prev * 0.35f + norm * 0.65f)
                                   : (prev * 0.72f + norm * 0.28f);
        audio->worker_snap.fft_bands[b] = cur;

        if (cur >= audio->worker_snap.fft_peaks[b]) {
            audio->worker_snap.fft_peaks[b] = cur;
        } else {
            audio->worker_snap.fft_peaks[b] = MAX(cur, audio->worker_snap.fft_peaks[b] - 0.015f);
        }
    }
}

static void
apply_stereo_sep_and_volume(int16_t *stereo_frames,
                            int      n_frames,
                            double   sep_pct,
                            double   vol)
{
    double sep = CLAMP(sep_pct / 100.0, 0.0, 1.0);
    double gain = CLAMP(vol, 0.0, 1.0);
    /* sep = 1.0 -> full stereo; sep = 0.0 -> 50/50 mono; sep = 0.7 -> 85/15 Amiga crossfeed */
    double same_w  = 0.5 * (1.0 + sep) * gain;
    double cross_w = 0.5 * (1.0 - sep) * gain;

    for (int i = 0; i < n_frames; i++) {
        double l = (double)stereo_frames[i * 2];
        double r = (double)stereo_frames[i * 2 + 1];
        int32_t out_l = (int32_t)(l * same_w + r * cross_w);
        int32_t out_r = (int32_t)(r * same_w + l * cross_w);
        stereo_frames[i * 2]     = (int16_t)CLAMP(out_l, -32768, 32767);
        stereo_frames[i * 2 + 1] = (int16_t)CLAMP(out_r, -32768, 32767);
    }
}

static void
worker_publish_snapshot(KajoModAudio *audio, gboolean force_clear_ended)
{
    g_mutex_lock(&audio->snap_lock);
    if (audio->worker_applied_seq < audio->snap_optimistic_seq) {
        /* A newer UI-side seek/pause/stop/set_engine command is queued;
         * do not overwrite its optimistic snapshot with stale render state. */
        g_mutex_unlock(&audio->snap_lock);
        return;
    }
    int next_idx = 1 - audio->snap_active_idx;
    gboolean prev_ended = audio->snap_buf[audio->snap_active_idx].song_ended;
    audio->snap_buf[next_idx] = audio->worker_snap;
    if (!force_clear_ended && prev_ended) {
        audio->snap_buf[next_idx].song_ended = TRUE;
    }
    audio->snap_active_idx = next_idx;
    audio->snap_has_eng    = (audio->eng != NULL);
    audio->snap_paused     = audio->paused;
    g_mutex_unlock(&audio->snap_lock);
}

static int
worker_render_and_publish(KajoModAudio *audio, int16_t *pcm_buf, int max_frames)
{
    g_mutex_lock(&audio->cmd_lock);
    double   volume     = audio->desired_volume;
    gboolean vis_mapped = audio->desired_vis_mapped;
    g_mutex_unlock(&audio->cmd_lock);

    gboolean ended = FALSE;
    int got = kajo_mod_engine_render(audio->eng, pcm_buf, max_frames, &ended);
    if (got > 0) {
        double eff_vol = volume;
        if (audio->eng->dsp.end_action == KAJO_MOD_END_NEXT_MOD &&
            audio->eng->meta.duration_sec > 4.0) {
            double rem = audio->eng->meta.duration_sec - audio->eng->pos_sec;
            if (rem < 4.0) {
                eff_vol *= CLAMP(rem / 4.0, 0.0, 1.0);
            }
        }
        apply_stereo_sep_and_volume(pcm_buf, got,
                                    audio->eng->dsp.stereo_sep_pct,
                                    eff_vol);
        update_scope_and_fft(audio, pcm_buf, got, vis_mapped);
    }

    kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
    audio->worker_snap.pos_sec      = audio->eng->pos_sec;
    audio->worker_snap.duration_sec = audio->eng->meta.duration_sec;

    gboolean emit_song_ended = FALSE;
    if (ended) {
        audio->worker_snap.song_ended = TRUE;
        audio->playing                = FALSE;
        if (!audio->song_ended_fired) {
            audio->song_ended_fired = TRUE;
            emit_song_ended = TRUE;
        }
    }
    audio->worker_snap.playing = audio->playing && !audio->paused;
    audio->worker_snap.paused  = audio->paused;
    worker_publish_snapshot(audio, FALSE);

    if (emit_song_ended) {
        AudioIdleTask *task = g_new0(AudioIdleTask, 1);
        task->type       = IDLE_SONG_ENDED;
        task->generation = audio->worker_generation;
        schedule_idle_task(audio, task);
    }
    return got;
}

static void
worker_execute_command(KajoModAudio *audio, AudioCmd *cmd)
{
    switch (cmd->type) {
    case CMD_OPEN: {
        g_mutex_lock(&audio->cmd_lock);
        gboolean superseded = audio->quit || (cmd->generation != audio->latest_generation);
        g_mutex_unlock(&audio->cmd_lock);
        if (superseded) {
            break;
        }

        GError *err = NULL;
        KajoModEngine *new_eng = kajo_mod_engine_open(
            cmd->path,
            cmd->subsong_1based,
            &cmd->dsp,
            cmd->archive_nfo_name,
            cmd->archive_nfo_text,
            &err);

        g_mutex_lock(&audio->cmd_lock);
        superseded = audio->quit || (cmd->generation != audio->latest_generation);
        g_mutex_unlock(&audio->cmd_lock);

        if (superseded) {
            if (new_eng) kajo_mod_engine_free(new_eng);
            g_clear_error(&err);
            break;
        }

        if (cmd->seq > audio->worker_applied_seq) {
            audio->worker_applied_seq = cmd->seq;
        }

        AudioIdleTask *task = g_new0(AudioIdleTask, 1);
        task->type       = IDLE_OPEN_DONE;
        task->generation = cmd->generation;
        task->open_cb    = cmd->open_cb;
        task->user_data  = cmd->user_data;
        task->destroy    = cmd->destroy;
        cmd->user_data   = NULL;
        cmd->destroy     = NULL;

        if (new_eng) {
            if (audio->eng) {
                kajo_mod_engine_free(audio->eng);
            }
            audio->eng               = new_eng;
            audio->playing           = cmd->start_playing;
            audio->paused            = FALSE;
            audio->flush_pending     = TRUE;
            audio->song_ended_fired  = FALSE;
            audio->worker_generation = cmd->generation;

            memset(&audio->worker_snap, 0, sizeof(audio->worker_snap));
            audio->worker_snap.playing      = audio->playing;
            audio->worker_snap.duration_sec = audio->eng->meta.duration_sec;
            kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
            worker_publish_snapshot(audio, TRUE);

            kajo_mod_metadata_init(&task->meta);
            kajo_mod_metadata_copy(&task->meta, &audio->eng->meta);
            task->has_meta = TRUE;
            task->ok       = TRUE;
        } else {
            task->error = err;
            task->ok    = FALSE;
        }
        schedule_idle_task(audio, task);
        break;
    }

    case CMD_SET_ENGINE:
        if (audio->eng) {
            kajo_mod_engine_free(audio->eng);
        }
        audio->eng               = cmd->eng;
        cmd->eng                 = NULL;
        audio->playing           = (audio->eng != NULL) && cmd->start_playing;
        audio->paused            = FALSE;
        audio->flush_pending     = TRUE;
        audio->song_ended_fired  = FALSE;
        audio->worker_generation = cmd->generation;
        if (cmd->seq > audio->worker_applied_seq) {
            audio->worker_applied_seq = cmd->seq;
        }

        memset(&audio->worker_snap, 0, sizeof(audio->worker_snap));
        if (audio->eng) {
            audio->worker_snap.playing      = audio->playing;
            audio->worker_snap.duration_sec = audio->eng->meta.duration_sec;
            kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
        }
        worker_publish_snapshot(audio, TRUE);
        break;

    case CMD_STOP:
        audio->playing          = FALSE;
        audio->paused           = FALSE;
        audio->flush_pending    = TRUE;
        audio->song_ended_fired = FALSE;
        if (cmd->seq > audio->worker_applied_seq) {
            audio->worker_applied_seq = cmd->seq;
        }
        if (audio->eng) {
            kajo_mod_engine_seek(audio->eng, 0.0);
            audio->worker_snap.pos_sec = 0.0;
            kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
        }
        audio->worker_snap.playing    = FALSE;
        audio->worker_snap.paused     = FALSE;
        audio->worker_snap.song_ended = FALSE;
        worker_publish_snapshot(audio, TRUE);
        break;

    case CMD_SET_PAUSED:
        audio->paused = cmd->paused;
        if (!audio->paused && audio->eng) {
            audio->playing = TRUE;
        }
        if (cmd->seq > audio->worker_applied_seq) {
            audio->worker_applied_seq = cmd->seq;
        }
        audio->worker_snap.paused  = audio->paused;
        audio->worker_snap.playing = audio->playing && !audio->paused;
        worker_publish_snapshot(audio, FALSE);
        break;

    case CMD_SEEK:
        if (cmd->seq > audio->worker_applied_seq) {
            audio->worker_applied_seq = cmd->seq;
        }
        if (audio->eng) {
            kajo_mod_engine_seek(audio->eng, cmd->target_sec);
            audio->worker_snap.pos_sec    = audio->eng->pos_sec;
            audio->worker_snap.song_ended = FALSE;
            audio->song_ended_fired       = FALSE;
            audio->flush_pending          = TRUE;
            kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
            worker_publish_snapshot(audio, TRUE);
        }
        break;

    case CMD_SET_SUBSONG: {
        g_mutex_lock(&audio->cmd_lock);
        gboolean superseded = audio->quit || (cmd->generation != audio->latest_generation);
        g_mutex_unlock(&audio->cmd_lock);
        if (superseded) {
            break;
        }

        gboolean ok = FALSE;
        KajoModMetadata meta_copy;
        kajo_mod_metadata_init(&meta_copy);

        if (audio->eng) {
            ok = kajo_mod_engine_set_subsong(audio->eng, cmd->subsong_1based);
            if (ok) {
                audio->worker_generation      = cmd->generation;
                audio->worker_snap.pos_sec    = 0.0;
                audio->worker_snap.duration_sec = audio->eng->meta.duration_sec;
                audio->worker_snap.song_ended = FALSE;
                audio->song_ended_fired       = FALSE;
                audio->flush_pending          = TRUE;
                audio->playing                = TRUE;
                audio->paused                 = FALSE;
                audio->worker_snap.playing    = TRUE;
                audio->worker_snap.paused     = FALSE;
                kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
                worker_publish_snapshot(audio, TRUE);
                kajo_mod_metadata_copy(&meta_copy, &audio->eng->meta);
            }
        }

        g_mutex_lock(&audio->cmd_lock);
        superseded = audio->quit || (cmd->generation != audio->latest_generation);
        g_mutex_unlock(&audio->cmd_lock);

        if (superseded || !cmd->subsong_cb) {
            kajo_mod_metadata_clear(&meta_copy);
            break;
        }

        AudioIdleTask *task = g_new0(AudioIdleTask, 1);
        task->type       = IDLE_SUBSONG_DONE;
        task->generation = cmd->generation;
        task->ok         = ok;
        task->subsong_cb = cmd->subsong_cb;
        task->user_data  = cmd->user_data;
        task->destroy    = cmd->destroy;
        cmd->user_data   = NULL;
        cmd->destroy     = NULL;
        if (ok) {
            task->meta     = meta_copy;
            task->has_meta = TRUE;
        } else {
            kajo_mod_metadata_clear(&meta_copy);
        }
        schedule_idle_task(audio, task);
        break;
    }

    case CMD_APPLY_DSP:
        if (audio->eng) {
            kajo_mod_engine_apply_dsp(audio->eng, &cmd->dsp);
            kajo_mod_engine_poll_telemetry(audio->eng, &audio->worker_snap.telemetry);
            worker_publish_snapshot(audio, FALSE);
        }
        break;
    }
}

static gboolean
worker_drain_commands(KajoModAudio *audio)
{
    while (TRUE) {
        g_mutex_lock(&audio->cmd_lock);
        if (audio->quit) {
            g_mutex_unlock(&audio->cmd_lock);
            return FALSE;
        }
        AudioCmd *cmd = (AudioCmd *)g_queue_pop_head(&audio->cmd_queue);
        g_mutex_unlock(&audio->cmd_lock);

        if (!cmd) {
            return TRUE;
        }
        worker_execute_command(audio, cmd);
        audio_cmd_free(cmd);
    }
}

static gpointer
audio_worker_thread(gpointer user_data)
{
    KajoModAudio *audio = (KajoModAudio *)user_data;

    pa_mainloop *ml = pa_mainloop_new();
    pa_context  *ctx = NULL;
    pa_stream   *stream = NULL;
    gboolean     pa_ready = FALSE;
    gboolean     stream_corked = TRUE;

    g_mutex_lock(&audio->cmd_lock);
    audio->ml = ml;
    g_mutex_unlock(&audio->cmd_lock);

    if (ml) {
        pa_mainloop_api *api = pa_mainloop_get_api(ml);
        ctx = pa_context_new(api, "Kajo Mod Player");
        if (ctx && pa_context_connect(ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) >= 0) {
            for (int tries = 0; tries < 50; tries++) {
                pa_mainloop_iterate(ml, 0, NULL);
                pa_context_state_t st = pa_context_get_state(ctx);
                if (st == PA_CONTEXT_READY) {
                    pa_ready = TRUE;
                    break;
                }
                if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) break;
                g_usleep(4000);
            }
        }
        if (pa_ready) {
            pa_sample_spec ss = {
                .format   = PA_SAMPLE_S16LE,
                .rate     = KAJO_MOD_SAMPLE_RATE,
                .channels = 2
            };
            stream = pa_stream_new(ctx, "Module Synthesis", &ss, NULL);
            if (stream) {
                pa_buffer_attr attr = {
                    .maxlength = (uint32_t)-1,
                    .tlength   = 4800 * 4, /* ~100ms target latency */
                    .prebuf    = (uint32_t)-1,
                    .minreq    = (uint32_t)-1,
                    .fragsize  = (uint32_t)-1
                };
                pa_stream_set_write_callback(stream, on_pa_stream_write, NULL);
                pa_stream_connect_playback(stream, NULL, &attr,
                                           PA_STREAM_ADJUST_LATENCY | PA_STREAM_START_CORKED,
                                           NULL, NULL);
                for (int tries = 0; tries < 50; tries++) {
                    pa_mainloop_iterate(ml, 0, NULL);
                    pa_stream_state_t sst = pa_stream_get_state(stream);
                    if (sst == PA_STREAM_READY) break;
                    if (sst == PA_STREAM_FAILED || sst == PA_STREAM_TERMINATED) {
                        pa_stream_set_write_callback(stream, NULL, NULL);
                        pa_stream_unref(stream);
                        stream = NULL;
                        break;
                    }
                    g_usleep(4000);
                }
                if (stream && pa_stream_get_state(stream) != PA_STREAM_READY) {
                    pa_stream_set_write_callback(stream, NULL, NULL);
                    pa_stream_disconnect(stream);
                    pa_stream_unref(stream);
                    stream = NULL;
                }
            }
        }
    }

    int16_t pcm_buf[512 * 2];

    while (TRUE) {
        if (!worker_drain_commands(audio)) {
            break;
        }

        if (!audio->eng || !audio->playing || audio->paused) {
            gboolean do_flush = audio->flush_pending;
            audio->flush_pending = FALSE;
            gboolean do_cork = (stream != NULL && !stream_corked);
            if (stream && (do_cork || do_flush)) {
                if (do_flush) {
                    pa_operation *op = pa_stream_flush(stream, NULL, NULL);
                    if (op) pa_operation_unref(op);
                }
                if (do_cork) {
                    pa_operation *op = pa_stream_cork(stream, 1, NULL, NULL);
                    if (op) pa_operation_unref(op);
                    stream_corked = TRUE;
                }
                pa_mainloop_iterate(ml, 0, NULL);
                continue;
            }

            g_mutex_lock(&audio->cmd_lock);
            while (!audio->quit && g_queue_is_empty(&audio->cmd_queue)) {
                g_cond_wait(&audio->cmd_cond, &audio->cmd_lock);
            }
            gboolean quit = audio->quit;
            g_mutex_unlock(&audio->cmd_lock);
            if (quit) {
                break;
            }
            continue;
        }

        gboolean do_flush = audio->flush_pending;
        audio->flush_pending = FALSE;

        if (stream) {
            if (do_flush) {
                pa_operation *op = pa_stream_flush(stream, NULL, NULL);
                if (op) pa_operation_unref(op);
            }
            if (stream_corked) {
                pa_operation *op = pa_stream_cork(stream, 0, NULL, NULL);
                if (op) pa_operation_unref(op);
                stream_corked = FALSE;
            }

            pa_mainloop_iterate(ml, 0, NULL);
            if (pa_context_get_state(ctx) != PA_CONTEXT_READY ||
                pa_stream_get_state(stream) != PA_STREAM_READY) {
                pa_stream_set_write_callback(stream, NULL, NULL);
                pa_stream_disconnect(stream);
                pa_stream_unref(stream);
                stream = NULL;
                stream_corked = TRUE;
                continue;
            }

            size_t writable = pa_stream_writable_size(stream);
            if (writable == (size_t)-1) {
                pa_stream_set_write_callback(stream, NULL, NULL);
                pa_stream_disconnect(stream);
                pa_stream_unref(stream);
                stream = NULL;
                stream_corked = TRUE;
                continue;
            }

            if (writable < sizeof(pcm_buf)) {
                g_mutex_lock(&audio->cmd_lock);
                gboolean has_work = audio->quit || !g_queue_is_empty(&audio->cmd_queue);
                g_mutex_unlock(&audio->cmd_lock);
                if (has_work) {
                    continue;
                }
                if (pa_mainloop_iterate(ml, 1, NULL) < 0) {
                    pa_stream_set_write_callback(stream, NULL, NULL);
                    pa_stream_disconnect(stream);
                    pa_stream_unref(stream);
                    stream = NULL;
                    stream_corked = TRUE;
                }
                continue;
            }

            if (!worker_drain_commands(audio)) {
                break;
            }
            if (!audio->eng || !audio->playing || audio->paused || audio->flush_pending) {
                continue;
            }

            int got = worker_render_and_publish(audio, pcm_buf, 512);
            if (got > 0) {
                if (pa_stream_write(stream, pcm_buf, (size_t)got * 4,
                                    NULL, 0, PA_SEEK_RELATIVE) < 0) {
                    pa_stream_set_write_callback(stream, NULL, NULL);
                    pa_stream_disconnect(stream);
                    pa_stream_unref(stream);
                    stream = NULL;
                    stream_corked = TRUE;
                } else {
                    pa_mainloop_iterate(ml, 0, NULL);
                }
            }
        } else {
            worker_render_and_publish(audio, pcm_buf, 512);
            /* 512 frames @ 48 kHz = 10666 us fallback pacing; wake early on commands/quit */
            gint64 end_time = g_get_monotonic_time() + 10666;
            g_mutex_lock(&audio->cmd_lock);
            while (!audio->quit && g_queue_is_empty(&audio->cmd_queue)) {
                if (!g_cond_wait_until(&audio->cmd_cond, &audio->cmd_lock, end_time)) {
                    break;
                }
            }
            g_mutex_unlock(&audio->cmd_lock);
        }
    }

    /* Exclusive engine owner cleans up active engine before exiting */
    if (audio->eng) {
        kajo_mod_engine_free(audio->eng);
        audio->eng = NULL;
    }

    g_mutex_lock(&audio->cmd_lock);
    audio->ml = NULL;
    g_mutex_unlock(&audio->cmd_lock);

    if (stream) {
        pa_stream_set_write_callback(stream, NULL, NULL);
        pa_stream_disconnect(stream);
        pa_stream_unref(stream);
    }
    if (ctx) {
        pa_context_disconnect(ctx);
        pa_context_unref(ctx);
    }
    if (ml) {
        pa_mainloop_free(ml);
    }
    return NULL;
}

KajoModAudio *
kajo_mod_audio_new(void)
{
    KajoModAudio *audio = g_new0(KajoModAudio, 1);
    g_mutex_init(&audio->cmd_lock);
    g_cond_init(&audio->cmd_cond);
    g_mutex_init(&audio->snap_lock);
    g_queue_init(&audio->cmd_queue);
    audio->pending_idles      = g_ptr_array_new();
    audio->desired_volume     = 0.85;
    audio->desired_vis_mapped = TRUE;

    for (int i = 0; i < FFT_SIZE; i++) {
        audio->hann[i] = (float)(0.5 * (1.0 - cos(2.0 * G_PI * (double)i / (double)(FFT_SIZE - 1))));
    }

    audio->thread = g_thread_new("kajo-mod-audio", audio_worker_thread, audio);
    return audio;
}

void
kajo_mod_audio_free(KajoModAudio *audio)
{
    if (!audio) return;

    g_mutex_lock(&audio->cmd_lock);
    audio->quit = TRUE;
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    if (audio->thread) {
        g_thread_join(audio->thread);
        audio->thread = NULL;
    }

    /* Drain any unexecuted queued commands */
    AudioCmd *cmd = NULL;
    while ((cmd = (AudioCmd *)g_queue_pop_head(&audio->cmd_queue)) != NULL) {
        audio_cmd_free(cmd);
    }

    /* Cancel and free all pending main-loop idle sources */
    if (audio->pending_idles) {
        for (guint i = 0; i < audio->pending_idles->len; i++) {
            AudioIdleTask *task = (AudioIdleTask *)g_ptr_array_index(audio->pending_idles, i);
            if (task->source_id != 0) {
                g_source_remove(task->source_id);
                task->source_id = 0;
            }
            audio_idle_task_free(task);
        }
        g_ptr_array_unref(audio->pending_idles);
        audio->pending_idles = NULL;
    }

    if (audio->song_ended_destroy && audio->song_ended_user_data) {
        audio->song_ended_destroy(audio->song_ended_user_data);
    }
    audio->song_ended_cb        = NULL;
    audio->song_ended_user_data = NULL;
    audio->song_ended_destroy   = NULL;

    g_mutex_clear(&audio->snap_lock);
    g_mutex_clear(&audio->cmd_lock);
    g_cond_clear(&audio->cmd_cond);
    g_free(audio);
}

guint64
kajo_mod_audio_set_engine(KajoModAudio *audio, KajoModEngine *eng, gboolean start_playing)
{
    if (!audio) {
        if (eng) kajo_mod_engine_free(eng);
        return 0;
    }

    /* Read immutable metadata before transferring ownership to worker */
    double init_dur = eng ? eng->meta.duration_sec : 0.0;

    AudioCmd *cmd = g_new0(AudioCmd, 1);
    cmd->type          = CMD_SET_ENGINE;
    cmd->eng           = eng;
    cmd->start_playing = start_playing;

    g_mutex_lock(&audio->cmd_lock);
    guint64 gen = ++audio->latest_generation;
    guint64 seq = ++audio->cmd_seq;
    cmd->generation = gen;
    cmd->seq        = seq;
    g_queue_push_tail(&audio->cmd_queue, cmd);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    g_mutex_lock(&audio->snap_lock);
    if (seq >= audio->snap_optimistic_seq) {
        audio->snap_optimistic_seq = seq;
        int next_idx = 1 - audio->snap_active_idx;
        memset(&audio->snap_buf[next_idx], 0, sizeof(audio->snap_buf[next_idx]));
        if (eng) {
            audio->snap_buf[next_idx].playing      = start_playing;
            audio->snap_buf[next_idx].duration_sec = init_dur;
        }
        audio->snap_active_idx = next_idx;
        audio->snap_has_eng    = (eng != NULL);
        audio->snap_paused     = FALSE;
    }
    g_mutex_unlock(&audio->snap_lock);

    return gen;
}

guint64
kajo_mod_audio_open_async(KajoModAudio           *audio,
                          const gchar            *path,
                          int                     subsong_1based,
                          const KajoModDspConfig *dsp,
                          const gchar            *archive_nfo_name,
                          const gchar            *archive_nfo_text,
                          gboolean                start_playing,
                          KajoModAudioOpenCb      cb,
                          gpointer                user_data,
                          GDestroyNotify          destroy)
{
    if (!audio) {
        if (destroy && user_data) destroy(user_data);
        return 0;
    }

    AudioCmd *cmd = g_new0(AudioCmd, 1);
    cmd->type             = CMD_OPEN;
    cmd->path             = g_strdup(path);
    cmd->subsong_1based   = subsong_1based;
    if (dsp) {
        cmd->dsp = *dsp;
    } else {
        kajo_mod_dsp_config_init(&cmd->dsp);
    }
    cmd->archive_nfo_name = g_strdup(archive_nfo_name);
    cmd->archive_nfo_text = g_strdup(archive_nfo_text);
    cmd->start_playing    = start_playing;
    cmd->open_cb          = cb;
    cmd->user_data        = user_data;
    cmd->destroy          = destroy;

    g_mutex_lock(&audio->cmd_lock);
    guint64 gen = ++audio->latest_generation;
    guint64 seq = ++audio->cmd_seq;
    cmd->generation = gen;
    cmd->seq        = seq;
    g_queue_push_tail(&audio->cmd_queue, cmd);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    return gen;
}

void
kajo_mod_audio_stop(KajoModAudio *audio)
{
    if (!audio) return;

    AudioCmd *cmd = g_new0(AudioCmd, 1);
    cmd->type = CMD_STOP;

    g_mutex_lock(&audio->cmd_lock);
    guint64 seq = ++audio->cmd_seq;
    cmd->seq = seq;
    g_queue_push_tail(&audio->cmd_queue, cmd);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    g_mutex_lock(&audio->snap_lock);
    if (seq >= audio->snap_optimistic_seq) {
        audio->snap_optimistic_seq = seq;
        KajoModAudioSnapshot *cur = &audio->snap_buf[audio->snap_active_idx];
        cur->playing    = FALSE;
        cur->paused     = FALSE;
        cur->song_ended = FALSE;
        if (audio->snap_has_eng) {
            cur->pos_sec = 0.0;
        }
        audio->snap_paused = FALSE;
    }
    g_mutex_unlock(&audio->snap_lock);
}

void
kajo_mod_audio_set_paused(KajoModAudio *audio, gboolean paused)
{
    if (!audio) return;

    AudioCmd *cmd = g_new0(AudioCmd, 1);
    cmd->type   = CMD_SET_PAUSED;
    cmd->paused = paused;

    g_mutex_lock(&audio->cmd_lock);
    guint64 seq = ++audio->cmd_seq;
    cmd->seq = seq;
    g_queue_push_tail(&audio->cmd_queue, cmd);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    g_mutex_lock(&audio->snap_lock);
    if (seq >= audio->snap_optimistic_seq) {
        audio->snap_optimistic_seq = seq;
        KajoModAudioSnapshot *cur = &audio->snap_buf[audio->snap_active_idx];
        audio->snap_paused = paused;
        cur->paused        = paused;
        cur->playing       = audio->snap_has_eng && !paused;
    }
    g_mutex_unlock(&audio->snap_lock);
}

gboolean
kajo_mod_audio_get_paused(KajoModAudio *audio)
{
    if (!audio) return FALSE;
    g_mutex_lock(&audio->snap_lock);
    gboolean p = audio->snap_paused;
    g_mutex_unlock(&audio->snap_lock);
    return p;
}

gboolean
kajo_mod_audio_is_active(KajoModAudio *audio)
{
    if (!audio) return FALSE;
    g_mutex_lock(&audio->snap_lock);
    gboolean act = audio->snap_has_eng;
    g_mutex_unlock(&audio->snap_lock);
    return act;
}

void
kajo_mod_audio_seek(KajoModAudio *audio, double target_sec)
{
    if (!audio) return;
    if (target_sec < 0.0) target_sec = 0.0;

    g_mutex_lock(&audio->cmd_lock);
    guint64 seq = ++audio->cmd_seq;

    /* Coalesce with any trailing queued CMD_SEEK without crossing state barriers */
    gboolean coalesced = FALSE;
    for (GList *l = audio->cmd_queue.tail; l != NULL; l = l->prev) {
        AudioCmd *c = (AudioCmd *)l->data;
        if (c->type == CMD_SEEK) {
            c->target_sec = target_sec;
            c->seq        = seq;
            coalesced     = TRUE;
            break;
        }
        if (c->type == CMD_OPEN || c->type == CMD_SET_ENGINE ||
            c->type == CMD_SET_SUBSONG || c->type == CMD_STOP) {
            break;
        }
    }
    if (!coalesced) {
        AudioCmd *cmd = g_new0(AudioCmd, 1);
        cmd->type       = CMD_SEEK;
        cmd->target_sec = target_sec;
        cmd->seq        = seq;
        g_queue_push_tail(&audio->cmd_queue, cmd);
    }
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    g_mutex_lock(&audio->snap_lock);
    if (audio->snap_has_eng && seq >= audio->snap_optimistic_seq) {
        audio->snap_optimistic_seq = seq;
        KajoModAudioSnapshot *cur = &audio->snap_buf[audio->snap_active_idx];
        double clamped = target_sec;
        if (cur->duration_sec > 0.0) {
            clamped = MIN(clamped, cur->duration_sec);
        }
        cur->pos_sec    = clamped;
        cur->song_ended = FALSE;
    }
    g_mutex_unlock(&audio->snap_lock);
}

guint64
kajo_mod_audio_set_subsong_async(KajoModAudio         *audio,
                                 int                   subsong_1based,
                                 KajoModAudioSubsongCb cb,
                                 gpointer              user_data,
                                 GDestroyNotify        destroy)
{
    if (!audio) {
        if (destroy && user_data) destroy(user_data);
        return 0;
    }

    AudioCmd *cmd = g_new0(AudioCmd, 1);
    cmd->type           = CMD_SET_SUBSONG;
    cmd->subsong_1based = subsong_1based;
    cmd->subsong_cb     = cb;
    cmd->user_data      = user_data;
    cmd->destroy        = destroy;

    g_mutex_lock(&audio->cmd_lock);
    guint64 gen = ++audio->latest_generation;
    cmd->generation = gen;
    g_queue_push_tail(&audio->cmd_queue, cmd);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);

    return gen;
}

void
kajo_mod_audio_apply_dsp(KajoModAudio *audio, const KajoModDspConfig *dsp)
{
    if (!audio || !dsp) return;

    g_mutex_lock(&audio->cmd_lock);
    /* Coalesce with any trailing queued CMD_APPLY_DSP without crossing open/engine barriers */
    gboolean coalesced = FALSE;
    for (GList *l = audio->cmd_queue.tail; l != NULL; l = l->prev) {
        AudioCmd *c = (AudioCmd *)l->data;
        if (c->type == CMD_APPLY_DSP) {
            c->dsp    = *dsp;
            coalesced = TRUE;
            break;
        }
        if (c->type == CMD_OPEN || c->type == CMD_SET_ENGINE) {
            break;
        }
    }
    if (!coalesced) {
        AudioCmd *cmd = g_new0(AudioCmd, 1);
        cmd->type = CMD_APPLY_DSP;
        cmd->dsp  = *dsp;
        g_queue_push_tail(&audio->cmd_queue, cmd);
    }
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);
}

void
kajo_mod_audio_set_volume(KajoModAudio *audio, double volume_0_to_1)
{
    if (!audio) return;
    g_mutex_lock(&audio->cmd_lock);
    audio->desired_volume = CLAMP(volume_0_to_1, 0.0, 1.0);
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);
}

void
kajo_mod_audio_set_vis_mapped(KajoModAudio *audio, gboolean mapped)
{
    if (!audio) return;
    g_mutex_lock(&audio->cmd_lock);
    audio->desired_vis_mapped = mapped;
    wake_audio_worker_locked(audio);
    g_mutex_unlock(&audio->cmd_lock);
}

void
kajo_mod_audio_set_song_ended_callback(KajoModAudio           *audio,
                                       KajoModAudioSongEndedCb cb,
                                       gpointer                user_data,
                                       GDestroyNotify          destroy)
{
    if (!audio) return;
    g_mutex_lock(&audio->cmd_lock);
    GDestroyNotify old_destroy = audio->song_ended_destroy;
    gpointer       old_ud      = audio->song_ended_user_data;
    audio->song_ended_cb        = cb;
    audio->song_ended_user_data = user_data;
    audio->song_ended_destroy   = destroy;
    g_mutex_unlock(&audio->cmd_lock);

    if (old_destroy && old_ud) {
        old_destroy(old_ud);
    }
}

gboolean
kajo_mod_audio_get_snapshot(KajoModAudio *audio, KajoModAudioSnapshot *out_snap)
{
    if (!audio || !out_snap) return FALSE;
    g_mutex_lock(&audio->snap_lock);
    gboolean has_eng = audio->snap_has_eng;
    *out_snap = audio->snap_buf[audio->snap_active_idx];
    /* Clear song_ended one-shot flag once consumed by UI */
    audio->snap_buf[audio->snap_active_idx].song_ended = FALSE;
    g_mutex_unlock(&audio->snap_lock);
    return has_eng;
}
