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

# Kodi plays a live stream late. When it is too far behind, the native library
# drops sound and video. Do not aim below 1 second: Kodi then runs out of data
# and stutters. The measured delay reads up to 0.5 seconds too high, so only
# act above MAX_DELAY_SECONDS.
MAX_DELAY_SECONDS = 1.8
TARGET_DELAY_SECONDS = 1.0
# drop at most this much at once, then wait before measuring again
MAX_SKIP_SECONDS = 3.0
SKIP_PAUSE_SECONDS = 5.0
# stop trying after this many skips, so a slow device does not stutter forever
MAX_SKIPS = 5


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


class StreamCatchUp:
    """Measures how far Kodi is behind the stream and lets the library skip."""

    def __init__(self, native_lib):
        # create this right before playback starts
        self.native_lib = native_lib
        self.next_check = 0.0
        self.skips = 0
        self.available = True
        # seconds Kodi is behind the stream, None while unknown
        self.delay = None

        try:
            native_lib.get_stream_position_ms.argtypes = []
            native_lib.get_stream_position_ms.restype = ctypes.c_int64
            native_lib.skip_stream.argtypes = [ctypes.c_int]
            native_lib.skip_stream.restype = None
            self.start_ms = native_lib.get_stream_position_ms()
        except AttributeError as e:
            xbmc.log(f"[plugin.video.koditox] Library too old to catch up: {e}", xbmc.LOGWARNING)
            self.available = False

    def check(self, player):
        """Call this regularly while the stream is playing."""
        try:
            self._skip_if_behind(player)
        except Exception as e:
            # catching up is optional, playback must go on without it
            xbmc.log(f"[plugin.video.koditox] Could not catch up: {e}", xbmc.LOGERROR)
            self.available = False

    def _measure_delay(self, player):
        """Returns how many seconds Kodi is behind, or None if unknown."""
        if xbmc.getCondVisibility("Player.Paused"):
            return None

        try:
            played_seconds = player.getTime()
        except RuntimeError:
            return None

        # Kodi reports nothing useful while it is still starting
        if played_seconds < 2.0:
            return None

        sent_ms = self.native_lib.get_stream_position_ms() - self.start_ms
        return sent_ms / 1000.0 - played_seconds

    def _skip_if_behind(self, player):
        if not self.available:
            return

        self.delay = self._measure_delay(player)

        if self.delay is None or self.skips >= MAX_SKIPS or time.monotonic() < self.next_check:
            return

        if self.delay <= MAX_DELAY_SECONDS:
            return

        skip = min(self.delay - TARGET_DELAY_SECONDS, MAX_SKIP_SECONDS)
        xbmc.log(f"[plugin.video.koditox] {self.delay:.1f}s behind, skipping {skip:.1f}s", xbmc.LOGINFO)
        self.native_lib.skip_stream(int(skip * 1000))
        self.skips += 1
        self.next_check = time.monotonic() + SKIP_PAUSE_SECONDS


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
        
        catch_up = StreamCatchUp(native_lib)
        tox_monitor.catch_up = catch_up
        xbmcplugin.setResolvedUrl(handle, True, list_item)

        xbmc.log("[plugin.video.koditox] Stream resolved. Entering script-keepalive block.", xbmc.LOGINFO)

        # Give Kodi up to 10 seconds to start playback, or break early if abort is requested
        monitor = xbmc.Monitor()
        timeout = 0
        while not tox_monitor.isPlaying() and not monitor.waitForAbort(1) and timeout < 10:
            timeout += 1



        # --- NEW CODE: Actively monitor process lifecycles to detect remote hangups ---
        while tox_monitor.is_running and tox_monitor.isPlaying() and not monitor.waitForAbort(1):
            catch_up.check(tox_monitor)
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
            tox_monitor.cleanup()
            tox_monitor = None


def native_stop_call(native_lib):
    """hangs up the tox av call in native code"""
    global current_caller
    global last_caller
    current_caller = None
    last_caller = None

    native_lib.stop_toxav_call.argtypes = []
    native_lib.stop_toxav_call.restype = None
    native_lib.stop_toxav_call()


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


class ToxVideoMonitor(xbmc.Player):
    def __init__(self, native_lib):
        super().__init__()
        self.native_lib = native_lib
        self.is_running = True
        self.osd = None
        self.poll_thread = None
        # set by play_video(), used to show the lag
        self.catch_up = None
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

    def onAVStarted(self):
        xbmc.log("[plugin.video.koditox] Video active. Initializing OSD and starting polling loop.", xbmc.LOGINFO)

        xbmc.sleep(500)

        try:
            self.osd = ToxOSDOverlay()
            self.osd.show()
            
            # Spawn the polling loop thread inside Python's safe territory
            if self.poll_thread is None:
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
            if self.osd is not None:
                    status_text = f"FPS: {toxav_incoming_fps.value} BR: {toxav_decoder_bitrate.value} RES: {toxav_video_width.value}x{toxav_video_height.value}"
                    self.osd.update_line1(status_text)                        
                    status_text = f"{native_string}"
                    self.osd.update_line2(status_text)

                    lag_text = "-"
                    if self.catch_up is not None and self.catch_up.delay is not None:
                        lag_text = f"{self.catch_up.delay:.1f} s"
                    status_text = (f"RTT: {toxav_network_roundtrip_ms.value} ms "
                                   f"BUF: {toxav_play_buffer_entries.value} LAG: {lag_text}")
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
        xbmc.log("[plugin.video.koditox] Stream playback stopped by user interaction.", xbmc.LOGINFO)
        native_stop_call(self.native_lib)
        self.cleanup()

    def onPlayBackEnded(self):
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
