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

# The native library sends one MPEG-TS stream (H264 + AAC) to this address.
# The port must match KODI_STREAM_PORT in koditox.c
TOX_STREAM_URL = "udp://127.0.0.1:28890?overrun_nonfatal=1&fifo_size=50000"

# Kodi plays a live stream late, because it keeps a buffer of sound and video.
# Kodi tells how full that buffer is (Player.CacheLevel). When it is fuller
# than needed, the native library skips the part that is too much, in one jump.
#
# all levels are in percent of Kodi's buffer, 1 percent is 80 ms
CACHE_LEVEL_MS = 80
# skip down to this level. Lower is not better: when the sound buffer runs
# low, Kodi plays 5 percent slower until the level is back at about 15 to 20
CATCHUP_TARGET_LEVEL = 15
# skip only when the buffer is fuller than this
CATCHUP_START_LEVEL = 20
# ... for this many seconds without a break
CATCHUP_STABLE_SECONDS = 3.0
# wait at least this long between two skips
CATCHUP_PAUSE_SECONDS = 10.0
# only skip in the first seconds of a playback, this is when Kodi collects too
# much. Later Kodi looks after its buffer itself: after a network problem it
# fills it to about 20 percent, and skipping that away only makes it fill again
CATCHUP_PHASE_SECONDS = 30.0
# time from Kodi's buffer to screen and speaker, added to the delay on the OSD.
# Measured on a Linux PC, other devices can differ a bit
OUTPUT_DELAY_MS = 450

# how often the CPU load on the OSD is measured (Linux only)
CPU_INTERVAL_SECONDS = 2.0

# a Tox ID has 76 hex digits, and a 0 at the end
TOX_ID_BUFFER_SIZE = 77

# room for the names of all callers (9 names of up to 31 bytes, with line breaks)
CALLER_NAMES_BUFFER_SIZE = 512
# a longer list of caller names is put on two OSD lines
CALLERS_LINE_MAX_CHARS = 60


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
        hex_string = hex_bytes.decode('utf-8')
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Native initialization error: {str(e)}", xbmc.LOGERROR)
        return "error_loading_native_lib"

    # Tox could not be created, then there is no Tox ID
    if hex_string.startswith("error"):
        return hex_string

    # the Tox ID changes after every new friend, init() only knows the one from
    # the start
    try:
        id_buffer = ctypes.create_string_buffer(TOX_ID_BUFFER_SIZE)
        native_lib.get_tox_id.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
        native_lib.get_tox_id.restype = ctypes.c_int
        if native_lib.get_tox_id(id_buffer, TOX_ID_BUFFER_SIZE) > 0:
            hex_string = id_buffer.value.decode('utf-8')
    except AttributeError:
        # an older library has no get_tox_id, there the Tox ID never changes
        pass
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Could not read the Tox ID: {e}", xbmc.LOGERROR)

    return hex_string

def get_profile_path():
    addon_profile_dir = xbmcaddon.Addon().getAddonInfo('profile')
    profile_path = xbmcvfs.translatePath(addon_profile_dir)
    if not os.path.exists(profile_path):
        os.makedirs(profile_path, exist_ok=True)
    return profile_path

def show_tox_error(error, profile_path):
    """Tells the user why there is no Tox."""
    xbmc.log(f"[plugin.video.koditox] Tox is not available: {error}", xbmc.LOGERROR)

    if error == "error_savedata_damaged":
        # the whole path is too long for the dialog
        savedata_path = os.path.join(profile_path, 'savedata.tox')
        xbmc.log(f"[plugin.video.koditox] Damaged file: {savedata_path}", xbmc.LOGERROR)
        text = ("The file savedata.tox is damaged.[CR]"
                "Restore a backup, or delete it to get a new Tox ID (all friends must add Kodi again).[CR]"
                "Folder: addon_data/plugin.video.koditox")
    else:
        text = "Tox can not start. See /tmp/koditox.log and kodi.log for the reason."
    xbmcgui.Dialog().ok("KodiTox", text)

def make_qr_image(hex_string, profile_path):
    """Draws the QR code of this Tox ID. Returns the image path."""
    qr = qrcode.QRCode(version=1, box_size=10, border=4)
    qr.add_data(hex_string)
    xbmc.log(f"[plugin.video.koditox] ToxID: {hex_string}", xbmc.LOGINFO)
    qr.make(fit=True)
    img = qr.make_image(fill_color="black", back_color="white")
    
    # Kodi remembers pictures by their name, so every Tox ID needs its own name.
    # The last 12 digits are the part that changes
    qr_image_name = f"qrcode_{hex_string[-12:]}.png"
    qr_image_path = os.path.join(profile_path, qr_image_name)
    img.save(qr_image_path)

    # remove the pictures of old Tox IDs
    try:
        for name in os.listdir(profile_path):
            if name.startswith('qrcode') and name.endswith('.png') and name != qr_image_name:
                os.remove(os.path.join(profile_path, name))
    except OSError as e:
        xbmc.log(f"[plugin.video.koditox] Could not remove an old QR code: {e}", xbmc.LOGWARNING)

    return qr_image_path

def show_qr(native_lib, profile_path):
    """Shows the QR code of the current Tox ID."""
    try:
        hex_string = get_native_hex_string(native_lib, profile_path)
        if hex_string.startswith("error"):
            show_tox_error(hex_string, profile_path)
            return

        qr_image_path = make_qr_image(hex_string, profile_path)
        xbmc.executebuiltin(f'ShowPicture("{qr_image_path}")')
    except Exception as e:
        xbmc.log(f"[plugin.video.koditox] Could not show the QR code: {e}", xbmc.LOGERROR)

def build_main_menu(handle, base_url, native_lib, profile_path):
    # this also creates the Tox ID at the very first start
    hex_string = get_native_hex_string(native_lib, profile_path)
    xbmc.log(f"[plugin.video.koditox] ToxID: {hex_string}", xbmc.LOGINFO)

    # no Tox ID and no QR code here: an open menu would keep the old ones after
    # a new friend was added
    qr_item = xbmcgui.ListItem(label="Show QR Code")
    qr_item.setArt({'icon': 'DefaultPicture.png', 'thumb': 'DefaultPicture.png'})
    qr_url = f"{base_url}?action=show_qr"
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
        hex_string = get_native_hex_string(native_lib, profile_path)
        if hex_string.startswith("error"):
            show_tox_error(hex_string, profile_path)
            return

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

# The native library calls this when the remote side ends the call.
# It runs on the toxav thread, so it must not call into Kodi here. It only
# wakes up play_video, which then stops the Kodi playback.
CALL_ENDED_CB = ctypes.CFUNCTYPE(None, ctypes.c_uint32)


@CALL_ENDED_CB
def on_remote_call_ended(friend_number):
    """Wakes up play_video when the remote side hangs up."""
    monitor = tox_monitor
    if monitor is not None:
        monitor.finished.set()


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


def wait_with_callbacks(event, timeout_seconds=None):
    """Waits until the event is set, and lets Kodi call us meanwhile.

    Kodi runs player callbacks like onAVStarted and onPlayBackStopped only
    while the script is inside a Kodi call such as waitForAbort. A plain
    event.wait() would block them all.
    """
    monitor = xbmc.Monitor()
    waited = 0.0

    while not event.is_set():
        if timeout_seconds is not None and waited >= timeout_seconds:
            break

        if monitor.waitForAbort(0.2):
            # Kodi is shutting down
            break

        waited += 0.2

    return event.is_set()


def play_video(handle, native_lib):
    global tox_monitor

    try:
        truncate_native_log()
        list_item = create_stream_list_item()

        # --- NEW CODE: Initialize the callback monitor & overlay UI ---
        if tox_monitor is not None:
            tox_monitor.cleanup()
        tox_monitor = ToxVideoMonitor(native_lib, list_item)
        # -------------------------------------------------------------

        xbmcplugin.setResolvedUrl(handle, True, list_item)

        xbmc.log("[plugin.video.koditox] Stream resolved. Entering script-keepalive block.", xbmc.LOGINFO)

        # Keep the script alive until the call ends. The player callbacks and
        # the native library set this event.
        if not wait_with_callbacks(tox_monitor.finished, 10) and not tox_monitor.isPlaying():
            xbmc.log("[plugin.video.koditox] Playback did not start within 10 seconds.", xbmc.LOGWARNING)
        else:
            wait_with_callbacks(tox_monitor.finished)

        # A remote hangup wakes us, but Kodi may still show the last picture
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
        x4, y4 = 15, 65
        # wide enough for long caller names
        label_w = 1200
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

        # --- LINE 4 GENERATION ---
        # only used when the caller names need two lines
        self.shadows_line4 = [
            xbmcgui.ControlLabel(x4-1, y4,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x4+1, y4,   label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x4,   y4-1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK),
            xbmcgui.ControlLabel(x4,   y4+1, label_w, label_h, "", font=chosen_font, textColor=COLOR_BLACK)
        ]
        for outline in self.shadows_line4:
            self.addControl(outline)

        self.label_line4 = xbmcgui.ControlLabel(x4, y4, label_w, label_h, "", font=chosen_font, textColor=COLOR_WHITE)
        self.addControl(self.label_line4)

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

    def update_line4(self, text):
        for outline in self.shadows_line4:
            outline.setLabel(text)
        self.label_line4.setLabel(text)


def format_caller_lines(names):
    """Returns the OSD lines for the caller names: one line, or two if long."""
    one_line = "CALLERS: " + ", ".join(names)
    if len(one_line) <= CALLERS_LINE_MAX_CHARS:
        return [one_line]

    # the first half of the names on the first line, the rest below
    half = (len(names) + 1) // 2
    first_line = "CALLERS: " + ", ".join(names[:half]) + ","
    second_line = ", ".join(names[half:])
    return [first_line, second_line]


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


def is_linux_system():
    """True on a Raspberry Pi or another Linux system, but not on Android."""
    # Android has a Linux kernel too, but apps may not read the CPU times
    if xbmc.getCondVisibility("System.Platform.Android"):
        return False

    return platform.system() == "Linux"


def read_cpu_times():
    """Returns (busy, total) CPU time of all cores together, since boot."""
    # the first line is the sum of all cores:
    # cpu  user nice system idle iowait irq softirq steal ...
    with open("/proc/stat", "r") as stat_file:
        fields = stat_file.readline().split()

    # the guest columns after "steal" are already part of "user" and "nice"
    times = [int(value) for value in fields[1:9]]
    total = sum(times)
    # idle and iowait are the time where the CPU had nothing to do
    idle = times[3] + times[4]
    return total - idle, total


class CpuMeter:
    """Measures the CPU load of the whole system, for the OSD."""

    def __init__(self):
        self.enabled = is_linux_system()
        self.last_times = None
        self.next_read = 0.0
        self.text = ""

    def read_text(self):
        """Returns for example "CPU: 23%", or "" while unknown.

        Call this regularly. It measures only every CPU_INTERVAL_SECONDS
        and returns the last value in between.
        """
        if not self.enabled or time.monotonic() < self.next_read:
            return self.text

        self.next_read = time.monotonic() + CPU_INTERVAL_SECONDS

        try:
            busy, total = read_cpu_times()

            # the load is the difference between two readings
            if self.last_times is not None:
                busy_since = busy - self.last_times[0]
                total_since = total - self.last_times[1]
                if total_since > 0:
                    percent = 100.0 * busy_since / total_since
                    percent = min(max(percent, 0.0), 100.0)
                    self.text = f"CPU: {percent:.0f}%"

            self.last_times = (busy, total)
        except Exception as e:
            # playback and the rest of the OSD must go on without it
            xbmc.log(f"[plugin.video.koditox] Could not read the CPU load: {e}", xbmc.LOGWARNING)
            self.enabled = False
            self.text = ""

        return self.text


class ToxVideoMonitor(xbmc.Player):
    def __init__(self, native_lib, list_item):
        super().__init__()
        self.native_lib = native_lib
        self.list_item = list_item
        self.is_running = True
        self.osd = None
        self.poll_thread = None
        # when the picture appeared
        self.av_started_at = None
        # since when Kodi's buffer is too full, and when we skipped last
        self.level_high_since = None
        self.last_catch_up = None
        # the video size Kodi was started with
        self.video_size = None
        # set when the playback is over, play_video waits for it
        self.finished = threading.Event()
        # set when Kodi starts a playback, a restart waits for it
        self.av_started = threading.Event()
        # true while we stop and start the playback for a new video size
        self.restarting = False
        # third and fourth OSD line as last shown, so they are only redrawn on a change
        self.shown_line3 = None
        self.shown_line4 = None
        # CPU load shown at the end of the first OSD line
        self.cpu_meter = CpuMeter()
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

        # let the native library report a remote hangup, so stopping the
        # playback does not need a polling loop. an older library has no
        # such function.
        try:
            self.native_lib.set_call_ended_callback.argtypes = [CALL_ENDED_CB]
            self.native_lib.set_call_ended_callback.restype = None
            self.native_lib.set_call_ended_callback(on_remote_call_ended)
        except AttributeError:
            xbmc.log("[plugin.video.koditox] Native library can not report a remote hangup.", xbmc.LOGWARNING)

    def read_caller_lines(self):
        """Returns the OSD lines with the names of 2 or more callers, else []."""
        try:
            names_buffer = ctypes.create_string_buffer(CALLER_NAMES_BUFFER_SIZE)
            self.native_lib.get_caller_names.argtypes = [ctypes.c_char_p, ctypes.c_uint32]
            self.native_lib.get_caller_names.restype = ctypes.c_int
            count = self.native_lib.get_caller_names(names_buffer, CALLER_NAMES_BUFFER_SIZE)
        except AttributeError:
            # an older library has no such function, it puts the names into
            # the second line itself
            return []

        if count < 2:
            return []

        text = names_buffer.value.decode('utf-8', errors='ignore')
        return format_caller_lines(text.split("\n"))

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

    def read_cache_level(self):
        """Returns how full Kodi's playback buffer is (0 to 100), or None."""
        try:
            return int(xbmc.getInfoLabel('Player.CacheLevel'))
        except ValueError:
            # Kodi has no number yet
            return None

    def read_delay_text(self):
        """Returns the delay and Kodi's buffer level, like "DELAY: 1.7 s BUF: 15%".

        The delay is how far Kodi plays behind the stream. Returns "" while
        Kodi has no buffer level yet.
        """
        level = self.read_cache_level()
        if level is None:
            return ""

        delay_ms = level * CACHE_LEVEL_MS + OUTPUT_DELAY_MS
        return f"DELAY: {delay_ms / 1000:.1f} s BUF: {level}%"

    def catch_up(self):
        """Call this about once per second. Skips what Kodi has buffered too much."""
        if self.av_started_at is None:
            return

        now = time.monotonic()
        if now - self.av_started_at > CATCHUP_PHASE_SECONDS:
            return

        level = self.read_cache_level()

        # the buffer must be too full for some time, not just for a moment
        if level is None or level <= CATCHUP_START_LEVEL:
            self.level_high_since = None
            return
        if self.level_high_since is None:
            self.level_high_since = now
        if now - self.level_high_since < CATCHUP_STABLE_SECONDS:
            return

        # give the last skip time to arrive in Kodi's buffer
        if self.last_catch_up is not None and now - self.last_catch_up < CATCHUP_PAUSE_SECONDS:
            return

        skip_ms = (level - CATCHUP_TARGET_LEVEL) * CACHE_LEVEL_MS
        self.last_catch_up = now
        self.level_high_since = None

        try:
            self.native_lib.skip_stream.argtypes = [ctypes.c_int]
            self.native_lib.skip_stream.restype = None
            self.native_lib.skip_stream(skip_ms)
            xbmc.log(f"[plugin.video.koditox] Buffer at {level}%, skipped {skip_ms} ms to catch up", xbmc.LOGINFO)
        except Exception as e:
            # an older library has no skip_stream, playback must go on anyway
            xbmc.log(f"[plugin.video.koditox] Could not skip: {e}", xbmc.LOGWARNING)

    def restart_playback(self):
        """Stops the stream and starts it again.

        Kodi can not follow a picture size change in a live stream. It keeps
        the video decoder that was made for the old size, so the screen stays
        black and only the audio plays. A new playback makes Kodi read the
        stream again and build a decoder for the new size.
        """
        # while this is true, the stop callback belongs to the restart and
        # must not end the call
        self.restarting = True
        try:
            # the new playback sets this again in onAVStarted
            self.av_started.clear()
            player = xbmc.Player()
            player.stop()

            # give Kodi time to close the old stream and its udp port
            xbmc.sleep(500)

            if not self.is_running:
                return

            player.play(TOX_STREAM_URL, self.list_item)

            # keep restarting set until the new playback is really up, a
            # stop of the old playback can arrive a little late
            if not self.av_started.wait(10):
                xbmc.log("[plugin.video.koditox] Restarted playback did not start.", xbmc.LOGWARNING)
                self.cleanup()
        except Exception as e:
            xbmc.log(f"[plugin.video.koditox] Could not restart the playback: {e}", xbmc.LOGERROR)
            # the old playback is gone and no new one runs
            self.cleanup()
        finally:
            self.restarting = False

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
        self.restart_playback()

    def onAVStarted(self):
        # a restart may be waiting for this, also wake it when we are
        # already cleaned up
        self.av_started.set()

        if not self.is_running:
            # a late start of a playback that was already stopped
            return

        self.av_started_at = time.monotonic()
        # every playback starts with a new buffer, also a restarted one
        self.level_high_since = None
        self.last_catch_up = None
        xbmc.log("[plugin.video.koditox] Video active. Initializing OSD and starting polling loop.", xbmc.LOGINFO)

        xbmc.sleep(500)

        if not self.is_running:
            # the playback was stopped while we waited
            return

        try:
            # Kodi can close the overlay when the stream stops for a
            # restart, so always show a fresh one
            if self.osd is not None:
                try:
                    self.osd.close()
                except Exception:
                    pass
                self.osd = None
            self.osd = ToxOSDOverlay()
            self.osd.show()
            self.shown_line3 = None
            self.shown_line4 = None

            # Spawn the polling loop thread inside Python's safe territory
            if self.poll_thread is None or not self.poll_thread.is_alive():
                self.poll_thread = threading.Thread(target=self._telemetry_poll_loop)
                self.poll_thread.daemon = True
                self.poll_thread.start()
        except Exception as e:
            xbmc.log(f"[plugin.video.koditox] Failed to open overlay layer: {e}", xbmc.LOGERROR)

    def _telemetry_poll_loop(self):
        xbmc.log("[plugin.video.koditox] Telemetry poll thread started.", xbmc.LOGINFO)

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

            self.catch_up()
            self.check_video_size(toxav_video_width.value, toxav_video_height.value)

            if self.osd is not None:
                try:
                    status_text = f"FPS: {toxav_incoming_fps.value} BR: {toxav_decoder_bitrate.value} RES: {toxav_video_width.value}x{toxav_video_height.value}"
                    cpu_text = self.cpu_meter.read_text()
                    if cpu_text:
                        status_text += f" {cpu_text}"
                    self.osd.update_line1(status_text)

                    # with several callers their names take one or two lines
                    lines = self.read_caller_lines()
                    if not lines:
                        lines = [f"{native_string}"]

                    # this loop runs about once per second
                    status_text = f"RTT: {toxav_network_roundtrip_ms.value} ms"
                    delay_text = self.read_delay_text()
                    if delay_text:
                        status_text += f" {delay_text}"
                    audio_text = self.read_audio_text()
                    if audio_text:
                        status_text += f" AUDIO: {audio_text}"
                    lines.append(status_text)

                    # lines 2 to 4, an unused fourth line stays empty
                    while len(lines) < 3:
                        lines.append("")
                    self.osd.update_line2(lines[0])
                    if lines[1] != self.shown_line3:
                        self.shown_line3 = lines[1]
                        self.osd.update_line3(lines[1])
                    if lines[2] != self.shown_line4:
                        self.shown_line4 = lines[2]
                        self.osd.update_line4(lines[2])
                except Exception as e:
                    # the overlay can be closed while a line is updated
                    xbmc.log(f"[plugin.video.koditox] Could not update the OSD: {e}", xbmc.LOGDEBUG)

            # sleep about one second, but wake up quickly when cleaned up
            for _ in range(10):
                if not self.is_running or self.kodi_monitor.abortRequested():
                    break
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

        # wake up play_video, which is blocked on this event
        self.finished.set()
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
    elif action == 'show_qr':
        show_qr(native_lib, profile_path)
    elif action == 'play_video':
        play_video(handle, native_lib)
    else:
        build_main_menu(handle, base_url, native_lib, profile_path)

if __name__ == '__main__':
    run()
