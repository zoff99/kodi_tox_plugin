# Tox Kodi video

<img src="https://raw.githubusercontent.com/zoff99/kodi_tox_plugin/refs/heads/master/docs/koditox_screen_001.png" width="40%">&nbsp;<img src="https://raw.githubusercontent.com/zoff99/kodi_tox_plugin/refs/heads/master/docs/koditox_screen_002.png" width="40%">

Tox Kodi video is a specialized Kodi video add-on that enables secure, peer-to-peer streaming of live video
over the encrypted Tox protocol.
It can receive decentralized, encrypted video calls and streams them directly on your TV through Kodi. 

## Build Status

<img src="https://img.shields.io/badge/license-GPLv3%2B-blue.svg" alt="GPLv3+" /></a>&nbsp;[![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/zoff99/kodi_tox_plugin)

## Usage

### System Requirements
- **Kodi on Linux x86_64** (desktop/server) or **Raspberry Pi ARM64**
- The plugin only supports these specific architectures due to native library dependencies

### Required Tox Client
You need a Tox client that uses the H264-capable c-toxcore implementation.<br>
Recommended clients include:
- **[TRIfA](https://github.com/zoff99/ToxAndroidRefImpl)**
- **[TRIfA for Desktop](https://github.com/Zoxcore/trifa_material)**

### Installation Steps
1. Install the [plugin.video.koditox.zip](https://github.com/zoff99/kodi_tox_plugin/releases) on your Kodi system
2. Navigate to the addon and select **`Start Tox`** to initialize the Tox service
3. Scan the displayed QR code using your Tox client to connect it to Kodi

### Important Usage Note
**You must start the video call on your Tox client first**, then select **`Watch Tox Video Stream`** with the correct FPS in Kodi.<br>
The Kodi addon only receives video streams, it does not initiate calls.

## Audio Streaming Status
Audio streaming is currently working in Kodi Tox plugin.<br>
But sometimes it is lips sync with video, and sometimes it is not.
Needs further research to find the issue and fix it.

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
