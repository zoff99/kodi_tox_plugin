# Tox Kodi video

<img src="https://raw.githubusercontent.com/zoff99/kodi_tox_plugin/refs/heads/master/docs/koditox_screen_001.png" alt="A Tox video call playing in Kodi, with the call details on screen" width="80%">

Tox Kodi video is a specialized Kodi video add-on that enables secure, peer-to-peer streaming of live video
over the encrypted Tox protocol.
It receives decentralized, encrypted audio/video calls and plays them directly on your TV through Kodi.

## Screenshots

| Add friend by QR code | Installed in Kodi |
|---|---|
| <img src="https://raw.githubusercontent.com/zoff99/kodi_tox_plugin/refs/heads/master/docs/koditox_screen_002.png" alt="Add-on menu with the Tox ID QR code"> | <img src="https://raw.githubusercontent.com/zoff99/kodi_tox_plugin/refs/heads/master/docs/koditox_screen_003.png" alt="KodiTox Video Engine in the Kodi add-on list"> |

The lines in the top left corner of the video show frame rate, bitrate, resolution,
connection type, caller name, network round trip time and the format of the incoming audio.<br>
On Linux (also Raspberry Pi) the first line ends with the CPU load of the whole system.<br>
`DELAY` is how far Kodi plays behind the incoming stream, it does not include the network.<br>
`BUF` is how full Kodi's playback buffer is, 1 percent is 80 ms.<br>
The screenshots were taken in Kodi with a test call that sends a drawn demo scene.

## Build Status

<img src="https://img.shields.io/badge/license-GPLv3%2B-blue.svg" alt="GPLv3+" /></a>&nbsp;[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/zoff99/kodi_tox_plugin)

## Usage

### System Requirements
- **Kodi on Linux x86_64** (desktop/server) or **Raspberry Pi ARM64**
- The plugin only supports these specific architectures due to native library dependencies
- The Kodi add-on **InputStream FFmpeg Direct** (`inputstream.ffmpegdirect`) must be installed and enabled.<br>
  Kodi installs it together with the plugin if it can. On some Linux distributions you have to
  install it first, as a separate system package.

### Required Tox Client
You need a Tox client that uses the H264-capable c-toxcore implementation and sends **H.264** video
(best choice, Kodi gets it unchanged).<br>
**H.265** works too, with sound and picture in sync, but the video is encoded to H.264 again,
which costs CPU.<br>
Clients that only send **VP8** work too, as best effort: the video is encoded to H.264 again,
which costs CPU, and sound and picture are not kept in sync.<br>
Recommended clients include:
- **[TRIfAma](https://github.com/zoff99/trifa_ma)**
- **[TRIfA](https://github.com/zoff99/ToxAndroidRefImpl)**
- **[TRIfA for Desktop](https://github.com/Zoxcore/trifa_material)**

### Installation Steps
1. Install the [plugin.video.koditox.zip](https://github.com/zoff99/kodi_tox_plugin/releases) on your Kodi system
2. Open the add-on and select **`Start Tox`** to start the Tox service
3. Scan the QR code (**`Show Hex QR`**) with your Tox client to add Kodi as a friend

### Watching a Call
1. **Start the video call on your Tox client first**
2. Then select **`Watch Tox Video Stream`** in Kodi

Kodi only receives audio and video, it never starts a call itself.
Playback stops when the last call ends.

### Group Video
Up to 9 friends can call at the same time, a 10th call is rejected.

- With one caller, the video is passed to Kodi unchanged
- With 2 to 4 callers, Kodi shows them in a 2x2 grid, with 5 to 9 callers in a 3x3 grid
- All boxes have the same size, each picture keeps its shape
- The group picture is 640x360 at 12 frames per second, to save CPU and bandwidth
- The voices of all callers are mixed together
- The OSD shows the names of all callers, a long list takes two lines
- Every name shows the video codec of that caller, `(H264)`, `(H265)` or `(VP8)`
- H264, H265 and VP8 callers can be in the same group

Playback restarts shortly when the picture changes between one caller and a group.
A new box can stay black for a few seconds, until the caller sends a key frame.

### Delay
Kodi keeps a buffer and plays a live stream about 1.5 to 2 seconds late.

- At the start Kodi often collects more than that, most of all when it has to wait for a key frame
- The add-on reads Kodi's buffer level and skips what is too much, in one jump a few seconds after the picture appears
- After the first 30 seconds nothing is skipped anymore, so there is no stutter later
- The settings are the `CATCHUP_` values at the top of `addon.py`

> **Note:** friend requests and calls are accepted automatically.
> Only share your Tox ID / QR code with people you trust.
>
> Every Tox ID works for **one** new friend. After that it changes (a new "nospam" value), and the
> next friend needs the new one. Friends you have already stay connected. Open "Show Hex QR" again
> to get the current QR code. Every new Tox ID is also written to `/tmp/koditox.log`.

## How it works

```
Tox client --(encrypted call)--> libkoditox --(MPEG-TS on udp://127.0.0.1:28890)--> Kodi
```

- The native library gets H.264 video and raw PCM audio from toxcore
- With one caller the video is copied as it is, it is **not** re-encoded
- H.265 and VP8 come from toxcore as decoded pictures (YUV), they are encoded to H.264
- With several callers the videos are decoded and encoded again as one picture
- The audio is encoded to AAC (48000 Hz stereo)
- Both go into one MPEG-TS stream, made with the statically linked FFmpeg libraries

| File | Content |
|---|---|
| `.localrun/koditox.c` | Tox service and toxcore callbacks |
| `.localrun/koditox_stream.c` | MPEG-TS stream and audio/video timing |
| `.localrun/koditox_grid.c` | group picture for several callers |
| `.localrun/koditox_mixer.c` | mixed audio for several callers |
| `.localrun/koditox_recode.c` | H.264 for callers that send H.265 or VP8 |
| `plugin.video.koditox/addon.py` | Kodi menu and playback |

## Audio/Video Sync

Audio and video are both placed using the record time of the sender, so they stay together
even if one of them arrives late.
Missing audio is filled with silence.

These settings are at the top of `.localrun/koditox_stream.c` (rebuild the library after a change):

| Setting | Default | Change it when |
|---|---|---|
| `AUDIO_OFFSET_MS` | 0 | lips and voice do not match: a positive value plays the audio later |
| `SHOW_DELAY_US` | 500000 | audio drops out: raise it. Too much delay: lower it, but keep it above `REANCHOR_US` (300000) |

## Building the native library

You need a Linux x86_64 machine with Docker and internet access.

```bash
# remove the leftovers of an earlier build, the scripts do not update old source checkouts
rm -rf .localrun/src .localrun/inst
./.localrun/compile_linux.sh    # for x86_64

rm -rf .localrun/src .localrun/inst
./.localrun/compile_raspi.sh    # for Raspberry Pi ARM64

./pkg.sh                        # creates plugin.video.koditox.zip
```

The compile scripts copy the new library to `plugin.video.koditox/resources/lib/`.<br>
The library needs a c-toxcore version that has `toxav_callback_video_receive_frame_h264_pts`
(commit `9f4954b8` or newer).

## Troubleshooting
- The native library writes its log to `/tmp/koditox.log`. It is emptied each time you start watching,
  unless `DEBUG_MODE = True` is set in `addon.py`
- Messages from the Python part are in the normal Kodi log, look for `plugin.video.koditox`

## 🚀 Featured Applications

Join a growing community of security-conscious people. Check out these featured applications:

*   **[TRIfA](https://github.com/zoff99/ToxAndroidRefImpl)**: The Tox flagship secure messenger for Android.
*   **[TRIfAma](https://github.com/zoff99/trifa_ma)**: The Tox flagship messenger - More Appeal, same Tox.
*   **[TRIfA for Desktop](https://github.com/Zoxcore/trifa_material)**: The feature rich Tox Desktop Messaging Client.
*   **[Tox Push Msgs](https://github.com/zoff99/tox_push_msg_app)**: The Companion App for TRIfA and TRIfA for Desktop to enable Push Messages.
*   **[ToxProxy](https://github.com/zoff99/ToxProxy)**: Offline message relay functionality for TRIfA and TRIfA for Desktop.
*   **[ToLoShare](https://github.com/zoff99/ToLoShare)**: A specialized Android application for secure, peer-to-peer real-time location sharing.
*   **[ToLoShare for Desktop](https://github.com/zoff99/ToLoShare_material)**: A cross-platform desktop application for secure peer-to-peer real-time location sharing.
*   **[ToFShare](https://github.com/zoff99/ToFShare)**: Secure decentralized file sharing for Android using the Tox protocol.
*   **[tox_videoplayer](https://github.com/zoff99/tox_videoplayer)**: A command-line application that streams video and audio content over the Tox network.
*   **[Tox Kodi video addon](https://github.com/zoff99/kodi_tox_plugin)**: Kodi add-on for streaming video from a Tox client.
*   **[EasyFill](https://github.com/zoff99/easyfill)**: Private, offline, one-click Firefox form filler.


<br>
Any use of this project's code by GitHub Copilot, past or present, is done
without our permission.  We do not consent to GitHub's use of this project's
code in Copilot.
<br>
No part of this work may be used or reproduced in any manner for the purpose of training artificial intelligence technologies or systems.
