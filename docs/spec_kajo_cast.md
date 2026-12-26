# Kajo Cast Subsystem Specification (`src/cast/`)

Reusable, **100% in-process** Google Cast (`CASTV2`) casting subsystem for the Kajo desktop suite. First consumer is **`kajo-player`** (`src/player/player_cast.{c,h}`), targeting **Google TV Streamer** and any Cast-compatible receiver on the LAN via the Default Media Receiver (`CC1AD845`).

> **Scope:** Local/remote media playback and live byte-stream casting only. Desktop/tab WebRTC mirroring is intentionally out of scope.

---

## 1. Design Principles

1. **Zero Out-of-Process Helpers:** No `ffmpeg`, `ffprobe`, or `avahi-daemon` subprocesses and no temporary media files on disk. Everything runs in-process against dynamically linked native libraries.
2. **Protocol-Agnostic Public API:** Consumers pass a `KajoCastSource` (`LOCAL_FILE`, `REMOTE_URL`, or `LIVE_STREAM`) to `KajoCastSession`. Wire framing, HTTP streaming, WebVTT extraction, and codec remuxing stay encapsulated in `src/cast/`.
3. **FFmpeg Isolation for `kajo-web`:** `kajo_cast_core` has zero FFmpeg linkage so future `kajo-web` (`libcef.so`) integration can cast direct `REMOTE_URL` sources without symbol collisions.
4. **Zero Background Activity:** `libmicrodns` discovery runs in a stoppable worker `GThread` strictly while the Cast popover is mapped (`map` → start, `unmap` → stop). The `libsoup-3.0` HTTP server listens strictly while a Cast session is active—trying ports **`8090–8099`** in order on non-loopback LAN interfaces (falling back to ephemeral port `0` if busy; always `0` on loopback) so a single firewall rule covers receiver callbacks—and locks access to a 256-bit random token plus the active receiver's peer IP.
5. **Opt-In Protocol Tracing:** Set `KAJO_CAST_DEBUG=1` to log HTTP server listen URL, incoming requests (`method`, `remote`, `Range`, status), and non-heartbeat `CASTV2` TX/RX JSON messages to `stderr`.

---

## 2. Static Library Layers (`meson.build`)

| Library | Dependencies | Role |
| :--- | :--- | :--- |
| **`kajo_cast_proto`** | `libprotobuf-c`, `protoc-c` | Generated from unmodified `protocol/cast_channel.proto` (Chromium, BSD-3-Clause). |
| **`kajo_cast_core`** | `gio-2.0`, `json-glib-1.0`, `libsoup-3.0`, `microdns`, `libprotobuf-c`, `kajo_cast_proto` | GTK-free, FFmpeg-free: `KajoCastSource`, `KajoCastByteStream`, `KajoCastDiscovery`, `CastServer`, `Castv2Channel`, `KajoCastSession`. |
| **`kajo_cast_av`** | `kajo_cast_core`, `libavformat`, `libavcodec`, `libswresample`, `libswscale`, `libavutil` | GTK-free, in-process media engine: stream probe/classification, in-RAM WebVTT conversion, custom-`AVIOContext` fragmented-MP4 audio remux & H.264 transcode fallback. |
| **`kajo_cast_ui`** | `gtk4`, `kajo_cast_core` | Shared Aero + Metro Cast header button, map-gated device picker popover, and centered `CASTING TO: <DEVICE>` stage overlay card (`.cast-*` in `20-popovers-controls.css`). |

---

## 3. Media Delivery Tiers (`cast_av_probe.c` / `cast_av_remux.c`)

- **`DIRECT PLAY`:** Direct-playable video (`H.264`, `HEVC`, `VP9`, `AV1`, `VP8`) or audio (`AAC`, `MP3`, `Opus`, `FLAC`, `Vorbis`, `PCM_S16LE`/`S24LE`) in supported containers (`MP4`/`MOV`/`M4A`, `MKV`/`WebM`, `MP3`, `FLAC`, `Ogg`, `WAV`) and still images (`PNG`, `JPEG`, `WebP`, `GIF`). Served directly from `GFileInputStream` with **HTTP `206 Partial Content`** byte ranges (`0%` transcode CPU, native Cast `SEEK`).
- **`AUDIO REMUX`:** Compatible video stream with incompatible audio/container (e.g. `DTS`, `TrueHD`, `AC-3`/`E-AC-3`, `AVI`/`TS`). Video `AVPacket`s pass through zero-copy with monotonic timestamp rebasing from the first keyframe; audio decodes in-process → `SwrContext` (48 kHz stereo `FLTP`) → `AVAudioFifo` → `AAC` (192 kbps) → fragmented MP4 (`frag_keyframe+empty_moov+default_base_moof`) over a custom 64 KB `AVIOContext` callback into a bounded 1 MB `KajoCastByteStream`.
- **`TRANSCODE`:** Fallback for exotic video codecs (`MPEG-2`, `VC-1`, etc.). Decodes → `SwsContext` (`YUV420P`) → `libx264` (`veryfast`, `zerolatency`) + AAC into fragmented MP4.
- **Seeking on Remux / Transcode:** Restarts the in-process worker at `av_seek_frame(..., AVSEEK_FLAG_BACKWARD)` and records `base_offset_usec`, so the scrubber and MPRIS position always reflect the true media timestamp.
- **Subtitles (WebVTT + CORS):** External `.srt`/`.ass`/`.ssa`/`.vtt` and embedded text subtitle streams (`SUBRIP`, `ASS`, `SSA`, `MOV_TEXT`, `WEBVTT`, `TEXT`) are converted to WebVTT `GBytes` in RAM and served with `Content-Type: text/vtt; charset=utf-8` and `Access-Control-Allow-Origin: *`. Live track switching uses `EDIT_TRACKS_INFO`.

### 3.1 Network & Firewall Requirements

| Direction | Protocol / Port | Purpose |
| :--- | :--- | :--- |
| LAN Multicast | UDP `5353` (`224.0.0.251`) | On-demand `_googlecast._tcp.local` mDNS discovery while Cast popover is open. |
| Outbound | TCP `8009` | `CASTV2` TLS control channel (self-signed receiver certificate accepted on LAN). |
| Inbound (LAN) | TCP `8090–8099` *(fallback `0`)* | Receiver HTTP `GET`/`HEAD` callbacks for `/cast/<token>/media` and `/cast/<token>/sub/<id>.vtt`. |

- Sender and receiver must share the same LAN subnet (AP isolation / VLAN filtering breaks mDNS and HTTP callbacks).
- On hosts with an active firewall (e.g. `ufw`), allow inbound LAN traffic to the Cast HTTP port range using your subnet CIDR:
  ```bash
  sudo ufw allow from 192.168.1.0/24 to any port 8090:8099 proto tcp
  ```
- Each HTTP session remains locked to both a 256-bit random URL token and the active Cast receiver's peer IP (`403 Forbidden` otherwise).

---

## 4. `kajo-player` Integration (`src/player/player_cast.{c,h}`)

- **Header Control:** Shared Cast `GtkMenuButton` inserted after `STATS` (label hidden at `col <= KAJO_COL_M`, icon visible at all tiers), shortcut **`C`**, and overflow menu entry `"Cast to Device…"`.
- **Seamless Local ↔ TV Handoff:** Starting a cast captures `libmpv` position, pauses local playback, connects TLS `:8009`, launches `CC1AD845`, swaps the stage to `KajoCastStageCard`, and loads at the captured offset. Stopping (`STOP CASTING & RESUME HERE` or `DISCONNECT`) captures the Cast position, sends `STOP`, restores the local video stage, seeks `libmpv`, and resumes.
- **Full Control Routing:** Play/Pause (`Space`/`K`), Seek (`Left`/`Right` immediate, scrubber drags debounced by **120 ms** with `in_seek_handler` / `in_vol_handler` re-entrancy guards so GTK4 `GtkRange::value-changed` never feedback-loops), Volume/Mute, Queue auto-advance on `idleReason: "FINISHED"`, `SUBS`/`AUDIO` popovers, drag-and-drop external subtitles, `STATS` telemetry OSD, and MPRIS2 all route to the active Cast session.
- **Pure Position Updates:** Pure `KAJO_CAST_DIRTY_POSITION` ticks call `player_window_refresh_position_ui()` so track popovers are not rebuilt every 250 ms.

---

## 5. Verification & Known Follow-Ups

- Unit + integration suite: `tests/test_cast.c` (`kajo:cast`), covering:
  - `CASTV2` `CastMessage` protobuf pack/unpack + 4-byte BE framing
  - mDNS TXT record parsing (`fn`, `md`, `id`, `ca`, `rs`)
  - `CastServer` HTTP `403` token/peer-IP checks, `200`, `206 Range`, `416`, CORS `text/vtt`, multi-chunk (`300 KB`) Direct Play + mid-file Range, and chunked `KajoCastByteStream` streaming
  - `kajo_cast_av` SRT/ASS → WebVTT conversion, synthetic WAV (`DIRECT PLAY`) and AC-3/MKV (`AUDIO REMUX` → valid `ftyp` fragmented MP4)
  - End-to-end `KajoCastSession` over loopback `GTlsServerConnection` mock Castv2 receiver (`CONNECT`, `LAUNCH`, `LOAD`, `PAUSE`, `SEEK`, `SET_VOLUME`, `EDIT_TRACKS_INFO`, `FINISHED` EOF, `STOP`)
- **Live Hardware Verified:** Confirmed LAN mDNS discovery, TLS `:8009` control channel, Direct Play MP4 streaming over firewall-allowed TCP `8090–8099`, and debounced seeking on a physical **Google TV Streamer**.
- **Known Follow-Up (Planned):** Third-party TV Cast receivers (e.g. **LG webOS** TVs advertising `_googlecast._tcp`) can play audio with a black screen when `cast_av_probe.c` sends progressive video codecs (`AV1`, `HEVC`, `VP9`, or 10-bit `H.264`) as `DIRECT PLAY`. Planned fix: receiver-aware codec policy + a `Force H.264 Compatibility` toggle in the Cast popover routing unsupported video through `cast_av_remux.c`.
- **Firewall Note:** Hosts running an active firewall (e.g. `ufw`) must allow inbound LAN TCP `8090:8099` from the Cast receiver(s) so they can fetch media and WebVTT callbacks.
