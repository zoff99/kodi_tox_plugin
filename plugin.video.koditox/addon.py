import sys
import os
import ctypes
import urllib.parse
import xbmc
import xbmcvfs
import xbmcaddon
import xbmcgui
import xbmcplugin
import qrcode
import time
import platform
import threading

## export ASAN_OPTIONS="halt_on_error=false,detect_leaks=0"
## export LD_LIBRARY_PATH=/storage/:$LD_LIBRARY_PATH
## LD_PRELOAD=/storage/libasan.so.8.0.0 /usr/lib/kodi/kodi.bin --standalone -fs --audio-backend=alsa+pulseaudio

## break toxav/codecs/h264/codec.c:809


## #####################
##
##
DEBUG_MODE = False
##
##
## #####################

current_caller = None
last_caller = None

# The native library sends one MPEG-TS stream (H264 + AAC) to this address.
# The port must match KODI_STREAM_PORT in koditox.c
TOX_STREAM_URL = "udp://127.0.0.1:28890?overrun_nonfatal=1&fifo_size=50000"

# Kodi plays a live stream late. Shortly after playback has started, the native
# library drops this much sound and video, once. 0 turns it off. Too high a
# value only makes Kodi run out of data and pause briefly.
STARTUP_SKIP_SECONDS = 1.5
STARTUP_SKIP_WAIT_SECONDS = 3.0


def load_native_library():

    addon_dir = os.path.dirname(os.path.abspath(__file__))
    xbmc.log(f"[plugin.video.koditox] trying to load native library")

    if sys.platform.startswith('win'):
        xbmc.log("[plugin.video.koditox] Detected Environment: Windows", xbmc.LOGINFO)
        lib_name = "koditox.dll"
    elif sys.platform.startswith('darwin'):
        machine = platform.machine().lower()
        if "arm" in machine or "aarch64" in machine:
            xbmc.log("[plugin.video.koditox] Detected Environment: MacOS arm64", xbmc.LOGINFO)
            lib_name = "koditox_arm64.dylib"
        xbmc.log("[plugin.video.koditox] Detected Environment: MacOS x86_64", xbmc.LOGINFO)
        lib_name = "koditox.dylib"
    elif sys.platform.startswith('linux'):
        machine = platform.machine().lower()
        # Check for Raspberry Pi 64-bit / Android 64-bit ARM
        if "aarch64" in machine or "arm64" in machine:
            xbmc.log("[plugin.video.koditox] Detected Environment: Linux ARM 64-bit (Raspberry Pi)", xbmc.LOGINFO)
            lib_name = "libkoditox_arm64.so"
        # Check for standard Intel/AMD Linux computers
        elif "x86_64" in machine or "amd64" in machine:
            xbmc.log("[plugin.video.koditox] Detected Environment: Linux Desktop/Server x86_64", xbmc.LOGINFO)
            lib_name = "libkoditox_x86_64.so"
        # Fallback for older 32-bit Raspberry Pi setups
        elif "arm" in machine:
            xbmc.log("[plugin.video.koditox] Detected Environment: Linux ARM 32-bit (Legacy RPi)", xbmc.LOGINFO)
            lib_name="libkoditox_arm32.so"

    lib_path = os.path.join(addon_dir, 'resources', 'lib', lib_name)
    xbmc.log(f"[Koditox Native] Target path evaluated to: {lib_path}", xbmc.LOGINFO)

    if not os.path.exists(lib_path):
        xbmc.log(f"[Koditox Native] CRITICAL: Binary file missing at path!", xbmc.LOGFATAL)
        return None

    try:
        # On Linux/CoreELEC, RTLD_GLOBAL helps resolve deep internal symbols
        my_c_library = ctypes.CDLL(lib_path, ctypes.RTLD_GLOBAL)
        xbmc.log("[Koditox Native] SUCCESS: Library loaded cleanly.", xbmc.LOGINFO)
        return my_c_library

    except OSError as os_err:
        error_msg = str(os_err)
        xbmc.log(f"[Koditox Native] OS ERROR DETECTED: {error_msg}", xbmc.LOGERROR)
        
        # Architecture detection check
        if "wrong elf class" in error_msg.lower():
            xbmc.log("[Koditox Native] DIAGNOSIS: Architecture Mismatch! The binary binary architecture "
                     "does not match your device processor (e.g., trying to run x86 on ARM).", xbmc.LOGFATAL)
        
        # Missing system library check
        elif "cannot open shared object file" in error_msg.lower():
            xbmc.log("[Koditox Native] DIAGNOSIS: Missing System Dependencies! This binary requires a system "
                     "library file (.so) that your operating system image does not include.", xbmc.LOGFATAL)
            
        return None


def get_native_hex_string(native_lib, profile_dir_path):
    try:
        native_lib.init.restype = ctypes.c_char_p
        native_lib.init.argtypes = [ctypes.c_char_p]

        profile_dir_bytes = profile_dir_path.encode('utf-8')
        hex_bytes = native_lib.init(profile_dir_bytes)
        return hex_bytes.decode('utf-8')
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Native initialization error: {str(e)}", xbmc.LOGERROR)
        return "error_loading_native_lib"

def get_profile_path():
    addon_profile_dir = xbmcaddon.Addon().getAddonInfo('profile')
    profile_path = xbmcvfs.translatePath(addon_profile_dir)
    if not os.path.exists(profile_path):
        os.makedirs(profile_path, exist_ok=True)
    return profile_path

def build_main_menu(handle, base_url, native_lib, profile_path):
    hex_string = get_native_hex_string(native_lib, profile_path)
    
    qr = qrcode.QRCode(version=1, box_size=10, border=4)
    qr.add_data(hex_string)
    xbmc.log(f"[plugin.video.koditox] ToxID: {hex_string}", xbmc.LOGINFO)
    qr.make(fit=True)
    img = qr.make_image(fill_color="black", back_color="white")
    
    qr_image_path = os.path.join(profile_path, 'qrcode.png')
    img.save(qr_image_path)
    
    qr_item = xbmcgui.ListItem(label=f"Show Hex QR: {hex_string}")
    qr_item.setArt({'thumb': qr_image_path, 'icon': qr_image_path, 'poster': qr_image_path})
    qr_url = f"executebuiltin(ShowPicture({qr_image_path}))"
    xbmcplugin.addDirectoryItem(handle, url=qr_url, listitem=qr_item, isFolder=False)
    
    start_item = xbmcgui.ListItem(label="Start Tox")
    start_url = f"{base_url}?action=start"
    xbmcplugin.addDirectoryItem(handle, url=start_url, listitem=start_item, isFolder=False)

    video_item = xbmcgui.ListItem(label="Watch Tox Video Stream")
    video_tag = video_item.getVideoInfoTag()
    video_tag.setTitle("Tox Live Stream")
    video_tag.setGenres(["Live Communication"])
    video_tag.setPlot("Shows the video and audio of the incoming Tox call.")
    video_tag.setMediaType("video")
    video_item.setProperty('IsPlayable', 'true')
    video_url = f"{base_url}?action=play_video"
    xbmcplugin.addDirectoryItem(handle, url=video_url, listitem=video_item, isFolder=False)

    stop_item = xbmcgui.ListItem(label="Stop Tox")
    stop_url = f"{base_url}?action=stop"
    xbmcplugin.addDirectoryItem(handle, url=stop_url, listitem=stop_item, isFolder=False)
    
    xbmcplugin.endOfDirectory(handle)

def start_tox(native_lib, profile_path):
    try:
        get_native_hex_string(native_lib, profile_path)
        
        native_lib.start_tox_service.restype = ctypes.c_int
        status = native_lib.start_tox_service()
        
        msg = "Tox loop started." if status >= 0 else "Thread initialization failed."
        xbmcgui.Dialog().notification("KodiTox", msg, xbmcgui.NOTIFICATION_INFO, 3000)
    except Exception as e:
        xbmcgui.Dialog().notification("KodiTox", "Crash while running thread.", xbmcgui.NOTIFICATION_ERROR, 3000)
        xbmc.log(f"[plugin.video.koditox] Thread function failure: {str(e)}", xbmc.LOGERROR)

def stop_tox(native_lib):
    try:
        native_lib.stop_tox_service.restype = ctypes.c_int
        native_lib.stop_tox_service()
        xbmcgui.Dialog().notification("KodiTox", "Loop stopped and Tox destroyed.", xbmcgui.NOTIFICATION_INFO, 3000)
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Cleanup function failure: {str(e)}", xbmc.LOGERROR)

tox_monitor = None


def truncate_native_log():
    """Empties the native log file, so it does not grow forever."""
    if DEBUG_MODE:
        return

    try:
        with open("/tmp/koditox.log", "w"):
            pass
    except OSError as e:
        xbmc.log(f"[plugin.video.koditox] Could not truncate native log: {e}", xbmc.LOGDEBUG)


def create_stream_list_item():
    """Describes the live stream of the native library to Kodi."""
    stream_url = TOX_STREAM_URL
    xbmc.log(f"[plugin.video.koditox] Connecting to native stream: {stream_url}", xbmc.LOGINFO)

    list_item = xbmcgui.ListItem("Tox Video Call")
    list_item.setPath(stream_url)

    video_tag = list_item.getVideoInfoTag()
    video_tag.setTitle("Tox Live Stream")
    video_tag.setMediaType("video")

    list_item.setProperty('IsPlayable', 'true')
    list_item.setProperty('mimetype', 'video/mp2t')
    list_item.setProperty('isLive', 'true')

    list_item.setProperty('inputstream', 'inputstream.ffmpegdirect')
    list_item.setProperty('inputstream.ffmpegdirect.stream_mode', 'default')
    list_item.setProperty('inputstream.ffmpegdirect.is_realtime_stream', 'true')
    list_item.setProperty('inputstream.ffmpegdirect.mimic_targetduration', '0')
    list_item.setProperty('inputstream.ffmpegdirect.open_mode', 'ffmpeg')
    list_item.setProperty('inputstream.ffmpegdirect.has_audio', 'true')

    list_item.setProperty('force_direct_rendering', 'true')
    list_item.setProperty('realtime', 'true')
    return list_item


def wait_for_playback(tox_monitor):
    """Waits up to 10 seconds until Kodi plays the stream."""
    monitor = xbmc.Monitor()
    waited = 0
    while waited < 10 and not tox_monitor.isPlaying() and not monitor.waitForAbort(1):
        waited += 1


def restart_playback(list_item, tox_monitor):
    """Stops the stream and starts it again.

    Kodi can not follow a picture size change in a live stream. It keeps the
    video decoder that was made for the old size, so the screen stays black
    and only the audio plays. A new playback makes Kodi read the stream again
    and build a decoder for the new size.
    """
    # while this is true, the stop callback belongs to the restart and
    # must not end the call
    tox_monitor.restarting = True
    try:
        player = xbmc.Player()
        player.stop()

        # give Kodi time to close the old stream and its udp port
        xbmc.sleep(500)

        player.play(TOX_STREAM_URL, list_item)
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Could not restart the playback: {e}", xbmc.LOGERROR)
    finally:
        tox_monitor.restarting = False


def play_video(handle, native_lib):
    global tox_monitor

    try:
        truncate_native_log()
        list_item = create_stream_list_item()

        # --- NEW CODE: Initialize the callback monitor & overlay UI ---
        if tox_monitor is not None:
            tox_monitor.cleanup()
        tox_monitor = ToxVideoMonitor(native_lib)
        # -------------------------------------------------------------

        xbmcplugin.setResolvedUrl(handle, True, list_item)

        xbmc.log("[plugin.video.koditox] Stream resolved. Entering script-keepalive block.", xbmc.LOGINFO)

        wait_for_playback(tox_monitor)

        monitor = xbmc.Monitor()



        # --- NEW CODE: Actively monitor process lifecycles to detect remote hangups ---
        while tox_monitor.is_running and tox_monitor.isPlaying() and not monitor.waitForAbort(1):
            tox_monitor.skip_startup_delay()

            if tox_monitor.restart_needed:
                # the sender changed the picture size: play the stream again,
                # so Kodi builds a new video decoder for it
                tox_monitor.restart_needed = False
                restart_playback(list_item, tox_monitor)
                wait_for_playback(tox_monitor)

            xbmc.sleep(500)

        # If the remote side stopped the call, explicitly tell the player to stop before hitting finally
        if tox_monitor.isPlayingVideo():
            xbmc.Player().stop()

        xbmc.log("[plugin.video.koditox] Playback ended. Releasing keepalive block.", xbmc.LOGINFO)


    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Setup execution failure: {str(e)}", xbmc.LOGERROR)

    finally:
        # the finally block always runs when the stream stops
        xbmc.log("[plugin.video.koditox] Exiting main script context.", xbmc.LOGINFO)
        if tox_monitor:
            # stopping the playback here also ends the toxav call, this is
            # only a no-op when the remote side already ended it
            native_stop_call(native_lib)
            tox_monitor.cleanup()
            tox_monitor = None


def native_stop_call(native_lib):
    """hangs up the tox av call in native code"""
    global current_caller
    global last_caller
    current_caller = None
    last_caller = None

    try:
        native_lib.stop_toxav_call.argtypes = []
        native_lib.stop_toxav_call.restype = None
        native_lib.stop_toxav_call()
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Could not end the call: {e}", xbmc.LOGERROR)


import xbmc
import xbmcgui

class ToxOSDOverlay(xbmcgui.WindowDialog):
    def __init__(self):
        super().__init__()
        
        # Color configuration
        COLOR_WHITE = '0xFFFFFFFF'
        COLOR_BLACK = '0xFF000000'
        
        # Coordinates (Slightly more padding to prevent text-clipping)
        x1, y1 = 15, 20  
        x2, y2 = 15, 35  
        x3, y3 = 15, 50
        label_w = 600
        label_h = 20
        chosen_font = 'font10' 
        
        # --- LINE 1 GENERATION ---
        # 4 cardinal directions at exactly 1-pixel thickness for a clean boundary
        self.shadows_line1 = [
            xbmcgui.ControlLabel(x1-1, y1,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK), # Left
            xbmcgui.ControlLabel(x1+1, y1,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK), # Right
            xbmcgui.ControlLabel(x1,   y1-1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK), # Up
            xbmcgui.ControlLabel(x1,   y1+1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK)  # Down
        ]
        for outline in self.shadows_line1:
            self.addControl(outline)
            
        self.label_line1 = xbmcgui.ControlLabel(x1, y1, label_w, label_h, "", font=chosen_font, textColor=COLOR_WHITE)
        self.addControl(self.label_line1)
        
        # --- LINE 2 GENERATION ---
        self.shadows_line2 = [
            xbmcgui.ControlLabel(x2-1, y2,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x2+1, y2,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x2,   y2-1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x2,   y2+1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK)
        ]
        for outline in self.shadows_line2:
            self.addControl(outline)
            
        self.label_line2 = xbmcgui.ControlLabel(x2, y2, label_w, label_h, "", font=chosen_font, textColor=COLOR_WHITE)
        self.addControl(self.label_line2)
        
        # --- LINE 3 GENERATION ---
        self.shadows_line3 = [
            xbmcgui.ControlLabel(x3-1, y3,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x3+1, y3,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x3,   y3-1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x3,   y3+1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK)
        ]
        for outline in self.shadows_line3:
            self.addControl(outline)

        self.label_line3 = xbmcgui.ControlLabel(x3, y3, label_w, label_h, "", font=chosen_font, textColor=COLOR_WHITE)
        self.addControl(self.label_line3)

    def update_line1(self, text):
        for outline in self.shadows_line1:
            outline.setLabel(text)
        self.label_line1.setLabel(text)

    def update_line2(self, text):
        for outline in self.shadows_line2:
            outline.setLabel(text)
        self.label_line2.setLabel(text)

    def update_line3(self, text):
        for outline in self.shadows_line3:
            outline.setLabel(text)
        self.label_line3.setLabel(text)


def format_audio_text(channels, sampling_rate):
    """Returns for example "Stereo 48 kHz", or "" while unknown."""
    if channels == 0 or sampling_rate == 0:
        return ""

    if channels == 1:
        layout = "Mono"
    elif channels == 2:
        layout = "Stereo"
    else:
        layout = f"{channels} channels"

    return f"{layout} {sampling_rate / 1000:g} kHz"


class ToxVideoMonitor(xbmc.Player):
    def __init__(self, native_lib):
        super().__init__()
        self.native_lib = native_lib
        self.is_running = True
        self.osd = None
        self.poll_thread = None
        # when the picture appeared, and whether we skipped already
        self.av_started_at = None
        self.startup_skip_done = False
        # the video size Kodi was started with, and whether it changed
        self.video_size = None
        self.restart_needed = False
        # true while we stop and start the playback for a new video size
        self.restarting = False
        # third OSD line as last shown, so it is only redrawn on a change
        self.shown_line3 = None
        self.kodi_monitor = xbmc.Monitor()
        
        # Configure the ctypes function signature for the polling bridge
        self.native_lib.get_latest_telemetry.argtypes = [
            ctypes.POINTER(ctypes.c_uint32), # Pointer to friend_number
            ctypes.POINTER(ctypes.c_int64),
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.POINTER(ctypes.c_int64),
            ctypes.POINTER(ctypes.c_int32),
            ctypes.POINTER(ctypes.c_int64),
            ctypes.c_void_p
        ]

        self.native_lib.get_latest_telemetry.restype = ctypes.c_int # Returns 0 or 1

        self.native_lib.get_current_caller.argtypes = []
        self.native_lib.get_current_caller.restype = ctypes.c_int64

    def read_audio_text(self):
        """Asks the native library for the format of the incoming audio."""
        try:
            channels = ctypes.c_uint32(0)
            sampling_rate = ctypes.c_uint32(0)
            self.native_lib.get_audio_format(ctypes.byref(channels), ctypes.byref(sampling_rate))
            return format_audio_text(channels.value, sampling_rate.value)
        except AttributeError:
            # an older library can not tell
            return ""

    def skip_startup_delay(self):
        """Call this regularly. It skips only once per playback."""
        if self.startup_skip_done or self.av_started_at is None:
            return

        if time.monotonic() - self.av_started_at < STARTUP_SKIP_WAIT_SECONDS:
            return

        self.startup_skip_done = True

        if STARTUP_SKIP_SECONDS <= 0:
            return

        try:
            self.native_lib.skip_stream.argtypes = [ctypes.c_int]
            self.native_lib.skip_stream.restype = None
            self.native_lib.skip_stream(int(STARTUP_SKIP_SECONDS * 1000))
            xbmc.log(f"[plugin.video.koditox] Skipped {STARTUP_SKIP_SECONDS}s of startup delay", xbmc.LOGINFO)
        except Exception as e:
            # an older library has no skip_stream, playback must go on anyway
            xbmc.log(f"[plugin.video.koditox] Could not skip: {e}", xbmc.LOGWARNING)

    def check_video_size(self, width, height):
        """Remembers the video size and asks for a restart when it changes.

        The native library reads the size from every SPS it sends, so a
        change means the sender turned the camera. Kodi can not follow
        that, the playback has to be started again (see restart_playback).
        """
        if width == 0 or height == 0:
            return

        size = (width, height)

        if self.video_size is None:
            # the size the stream was started with
            self.video_size = size
            return

        if size == self.video_size:
            return

        xbmc.log(f"[plugin.video.koditox] Video size changed to "
                 f"{width}x{height}, restarting the playback", xbmc.LOGINFO)
        self.video_size = size
        self.restart_needed = True

    def onAVStarted(self):
        self.av_started_at = time.monotonic()
        # every playback gets its own startup skip, also a restarted one
        self.startup_skip_done = False
        xbmc.log("[plugin.video.koditox] Video active. Initializing OSD and starting polling loop.", xbmc.LOGINFO)

        xbmc.sleep(500)

        try:
            # after a restart the old overlay is still open, so keep using it
            if self.osd is None:
                self.osd = ToxOSDOverlay()
                self.osd.show()
                self.shown_line3 = None

            # Spawn the polling loop thread inside Python's safe territory
            if self.poll_thread is None or not self.poll_thread.is_alive():
                self.poll_thread = threading.Thread(target=self._telemetry_poll_loop)
                self.poll_thread.daemon = True
                self.poll_thread.start()
        except Exception as e:
            xbmc.log(f"[plugin.video.koditox] Failed to open overlay layer: {e}", xbmc.LOGERROR)

    def _telemetry_poll_loop(self):
        xbmc.log("[plugin.video.koditox] Telemetry poll thread started.", xbmc.LOGINFO)

        global current_caller
        global last_caller

        # Create ctypes container variables to receive values from C
        friend_number = ctypes.c_uint32(0)
        toxav_decoder_bitrate = ctypes.c_int64(0)
        toxav_video_width = ctypes.c_uint32(0)
        toxav_video_height = ctypes.c_uint32(0)
        toxav_network_roundtrip_ms = ctypes.c_int64(0)
        toxav_play_buffer_entries = ctypes.c_int32(0)
        toxav_incoming_fps = ctypes.c_int64(0)
        string_buffer = ctypes.create_string_buffer(200)

        while self.is_running and not self.kodi_monitor.abortRequested():
            # Call into the C function passing references to our variables
            new_data_available = self.native_lib.get_latest_telemetry(
                ctypes.byref(friend_number),
                ctypes.byref(toxav_decoder_bitrate),
                ctypes.byref(toxav_video_width),
                ctypes.byref(toxav_video_height),
                ctypes.byref(toxav_network_roundtrip_ms),
                ctypes.byref(toxav_play_buffer_entries),
                ctypes.byref(toxav_incoming_fps),
                ctypes.cast(string_buffer, ctypes.c_void_p)
            )
            
            # If the C layer returned 1, update the visible text layout
            ## xbmc.log(f"[plugin.video.koditox] Polled new metrics", xbmc.LOGINFO)
            native_string = string_buffer.value.decode('utf-8', errors='ignore')

            self.check_video_size(toxav_video_width.value, toxav_video_height.value)

            if self.osd is not None:
                    status_text = f"FPS: {toxav_incoming_fps.value} BR: {toxav_decoder_bitrate.value} RES: {toxav_video_width.value}x{toxav_video_height.value}"
                    self.osd.update_line1(status_text)                        
                    status_text = f"{native_string}"
                    self.osd.update_line2(status_text)

                    # this loop runs about once per second
                    status_text = f"RTT: {toxav_network_roundtrip_ms.value} ms"
                    audio_text = self.read_audio_text()
                    if audio_text:
                        status_text += f" AUDIO: {audio_text}"
                    if status_text != self.shown_line3:
                        self.shown_line3 = status_text
                        self.osd.update_line3(status_text)

            # Thread-safe breakable sleep pattern split into small intervals
            for _ in range(10):
                if not self.is_running or self.kodi_monitor.abortRequested():
                    break
                current_caller = self.native_lib.get_current_caller()
                if current_caller != last_caller:
                    if last_caller != None:
                        xbmc.log("[plugin.video.koditox] Caller changed, hangup call", xbmc.LOGINFO)
                        self.cleanup()
                    last_caller = current_caller
                xbmc.sleep(100)

    def onPlayBackStopped(self):
        if self.restarting:
            # we stopped the stream ourselves to follow a new video size,
            # the call goes on and the new playback uses this monitor again
            xbmc.log("[plugin.video.koditox] Playback stopped for a restart.", xbmc.LOGINFO)
            return

        xbmc.log("[plugin.video.koditox] Stream playback stopped by user interaction.", xbmc.LOGINFO)
        native_stop_call(self.native_lib)
        self.cleanup()

    def onPlayBackEnded(self):
        if self.restarting:
            # same as above, Kodi may report our restart as an ended stream
            xbmc.log("[plugin.video.koditox] Playback ended for a restart.", xbmc.LOGINFO)
            return

        xbmc.log("[plugin.video.koditox] Stream playback ended by remote stream closure.", xbmc.LOGINFO)
        native_stop_call(self.native_lib)
        self.cleanup()

    def cleanup(self):
        xbmc.log("[plugin.video.koditox] Cleaning up monitor and killing poll loop.", xbmc.LOGINFO)
        self.is_running = False
        
        if self.osd:
            try:
                self.osd.close()
            except Exception:
                pass
        self.osd = None

        if self.poll_thread and self.poll_thread.is_alive():
            try:
                self.poll_thread.join(timeout=1.0)
            except Exception:
                pass
        xbmc.log("[plugin.video.koditox] Cleanup complete.", xbmc.LOGINFO)



def run():
    base_url = sys.argv[0]
    handle = int(sys.argv[1])
    query_string = sys.argv[2]
    
    try:
        native_lib = load_native_library()
    except Exception as e:
        xbmcgui.Dialog().notification("KodiTox", "Missing runtime libraries.", xbmcgui.NOTIFICATION_ERROR, 3000)
        return

    profile_path = get_profile_path()
    params = dict(urllib.parse.parse_qsl(query_string.lstrip('?')))
    action = params.get('action')
    
    if action == 'start':
        start_tox(native_lib, profile_path)
    elif action == 'stop':
        stop_tox(native_lib)
    elif action == 'play_video':
        play_video(handle, native_lib)
    else:
        build_main_menu(handle, base_url, native_lib, profile_path)

if __name__ == '__main__':
    run()
