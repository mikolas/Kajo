#ifndef KAJO_MOD_AUDIO_H
#define KAJO_MOD_AUDIO_H

#include "mod_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _KajoModAudio KajoModAudio;
typedef void (*KajoModAudioSongEndedCb)(gpointer user_data);
typedef void (*KajoModAudioOpenCb)(guint64                generation,
                                   const KajoModMetadata *meta,
                                   const GError          *error,
                                   gpointer               user_data);
typedef void (*KajoModAudioSubsongCb)(guint64                generation,
                                      gboolean               ok,
                                      const KajoModMetadata *meta,
                                      gpointer               user_data);

typedef struct {
    gboolean          playing;
    gboolean          paused;
    gboolean          song_ended;
    double            pos_sec;
    double            duration_sec;
    KajoModTelemetry  telemetry;
    float             scope_l[KAJO_MOD_SCOPE_SAMPLES];
    float             scope_r[KAJO_MOD_SCOPE_SAMPLES];
    float             fft_bands[KAJO_MOD_FFT_BANDS];
    float             fft_peaks[KAJO_MOD_FFT_BANDS];
} KajoModAudioSnapshot;

KajoModAudio *kajo_mod_audio_new(void);
void          kajo_mod_audio_free(KajoModAudio *audio);

/* Transfers ownership of @eng into the audio worker thread (non-blocking).
 * Passing NULL closes the active engine on the worker thread. */
guint64       kajo_mod_audio_set_engine(KajoModAudio *audio, KajoModEngine *eng, gboolean start_playing);

/* Opens a module asynchronously on the audio worker thread and delivers the
 * resulting KajoModMetadata or GError to @cb on the default GMainContext.
 * Returns a monotonic generation ID for stale-completion filtering. */
guint64       kajo_mod_audio_open_async(KajoModAudio           *audio,
                                        const gchar            *path,
                                        int                     subsong_1based,
                                        const KajoModDspConfig *dsp,
                                        const gchar            *archive_nfo_name,
                                        const gchar            *archive_nfo_text,
                                        gboolean                start_playing,
                                        KajoModAudioOpenCb      cb,
                                        gpointer                user_data,
                                        GDestroyNotify          destroy);

void          kajo_mod_audio_stop(KajoModAudio *audio);
void          kajo_mod_audio_set_paused(KajoModAudio *audio, gboolean paused);
gboolean      kajo_mod_audio_get_paused(KajoModAudio *audio);
gboolean      kajo_mod_audio_is_active(KajoModAudio *audio);

void          kajo_mod_audio_seek(KajoModAudio *audio, double target_sec);
guint64       kajo_mod_audio_set_subsong_async(KajoModAudio         *audio,
                                               int                   subsong_1based,
                                               KajoModAudioSubsongCb cb,
                                               gpointer              user_data,
                                               GDestroyNotify        destroy);
void          kajo_mod_audio_apply_dsp(KajoModAudio *audio, const KajoModDspConfig *dsp);
void          kajo_mod_audio_set_volume(KajoModAudio *audio, double volume_0_to_1);
void          kajo_mod_audio_set_vis_mapped(KajoModAudio *audio, gboolean mapped);
void          kajo_mod_audio_set_song_ended_callback(KajoModAudio           *audio,
                                                     KajoModAudioSongEndedCb cb,
                                                     gpointer                user_data,
                                                     GDestroyNotify          destroy);

/* Thread-safe constant-time snapshot readout for the UI tick */
gboolean      kajo_mod_audio_get_snapshot(KajoModAudio *audio, KajoModAudioSnapshot *out_snap);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(KajoModAudio, kajo_mod_audio_free)

#ifdef __cplusplus
}
#endif

#endif /* KAJO_MOD_AUDIO_H */
