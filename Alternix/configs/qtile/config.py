# Copyright (c) 2010 Aldo Cortesi
# Copyright (c) 2010, 2014 dequis
# Copyright (c) 2012 Randall Ma
# Copyright (c) 2012-2014 Tycho Andersen
# Copyright (c) 2012 Craig Barnes
# Copyright (c) 2013 horsik
# Copyright (c) 2013 Tao Sauvage
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

import subprocess
import os
from os.path import expanduser
from libqtile import bar, layout, qtile, widget, hook
from libqtile.config import Click, Drag, Group, Key, Match, Screen
from libqtile.lazy import lazy
from libqtile.utils import guess_terminal
from qtile_extras.popup import PopupGridLayout, PopupWidget, PopupImage, PopupText
from datetime import datetime
import threading
import time
# from pathlib import Path
# import configparser
#from float_snap import FloatSnap
from scroller import Scroller
import scrollerbar
import re


# Alternix battery detection: use the same sysfs rules as the ISO installer.
# Qtile's own battery reader assumes BAT* devices / charge-energy counters,
# which fails on tablets reporting only capacity or vendor-specific names.
from libqtile.widget.battery import BatteryState, BatteryStatus


def _alternix_read_supply(base, filename):
    try:
        with open(os.path.join(base, filename), encoding="utf-8") as supply_file:
            return supply_file.read().strip()
    except OSError:
        return ""


def _alternix_battery_snapshot(root="/sys/class/power_supply"):
    """Match the installer's power-supply classification and percentage fallback."""
    result = {"found": False, "percent": None, "status": "", "mains_online": False}
    try:
        supplies = sorted(os.listdir(root))
    except OSError:
        return result

    for name in supplies:
        base = os.path.join(root, name)
        if not os.path.isdir(base):
            continue
        kind = _alternix_read_supply(base, "type").lower()
        if not kind:
            for line in _alternix_read_supply(base, "uevent").splitlines():
                if line.startswith("POWER_SUPPLY_TYPE="):
                    kind = line.partition("=")[2].strip().lower()
                    break

        if kind == "mains":
            if _alternix_read_supply(base, "online") == "1":
                result["mains_online"] = True
            continue
        # USB / wireless online signals can mean peripherals, not wall power.
        if kind in ("usb", "wireless") or kind.startswith("usb_"):
            continue
        if _alternix_read_supply(base, "present") == "0":
            continue

        status = _alternix_read_supply(base, "status")
        raw_percent = _alternix_read_supply(base, "capacity")
        try:
            percent = int(raw_percent) if raw_percent.isascii() and raw_percent.isdecimal() else None
        except ValueError:
            percent = None
        if percent is not None and not 0 <= percent <= 100:
            percent = None

        has_counters = any(
            os.path.isfile(os.path.join(base, kind_name + "_now"))
            and os.path.isfile(os.path.join(base, kind_name + "_full"))
            for kind_name in ("energy", "charge")
        )
        lower_name = name.lower()
        battery_name = (
            "battery" in lower_name
            or (lower_name.startswith("bat") and len(lower_name) > 3
                and lower_name[3].isdigit())
            or ("fuel" in lower_name and "gauge" in lower_name)
        )
        is_battery = kind == "battery" or (
            kind in ("", "unknown")
            and ((percent is not None and bool(status))
                 or has_counters
                 or (battery_name and (percent is not None or bool(status))))
        )
        if not is_battery:
            continue
        result["found"] = True

        if percent is None:
            for counter in ("energy", "charge"):
                now = _alternix_read_supply(base, counter + "_now")
                full = _alternix_read_supply(base, counter + "_full")
                if not (now.isascii() and now.isdecimal()
                        and full.isascii() and full.isdecimal()):
                    continue
                full_value = int(full)
                if full_value > 0:
                    percent = min(100, int(int(now) * 100 / full_value + 0.5))
                    break

        # As in the installer, the lowest readable battery percentage wins.
        if percent is not None and (result["percent"] is None
                                    or percent < result["percent"]):
            result["percent"] = percent
            result["status"] = status
        elif not result["status"]:
            result["status"] = status

    if result["status"].lower() == "discharging":
        result["mains_online"] = False
    return result


class _AlternixBatteryReader:
    """Provide the standard Qtile BatteryStatus using installer's sysfs scan."""
    force_charge = False  # Keep Qtile's standard Battery commands compatible.

    def update_status(self):
        snapshot = _alternix_battery_snapshot()
        if snapshot["percent"] is None:
            raise RuntimeError("Battery percentage unavailable")
        states = {
            "charging": BatteryState.CHARGING,
            "discharging": BatteryState.DISCHARGING,
            "full": BatteryState.FULL,
            "not charging": BatteryState.NOT_CHARGING,
        }
        state = states.get(snapshot["status"].lower(), BatteryState.UNKNOWN)
        return BatteryStatus(
            state=state,
            percent=snapshot["percent"] / 100.0,
            power=0.0,  # The firmware may expose only capacity, no wattage.
            time=0,
            charge_start_threshold=0,
            charge_end_threshold=100,
        )


class _AlternixBattery(widget.Battery):
    @staticmethod
    def _load_battery(**config):
        return _AlternixBatteryReader()

    def poll(self):
        snapshot = _alternix_battery_snapshot()
        if not snapshot["found"]:
            return ""
        if snapshot["percent"] is None:
            return "--%"
        return super().poll()


class _AlternixBatteryIcon(widget.BatteryIcon):
    @staticmethod
    def _load_battery(**config):
        return _AlternixBatteryReader()

    def update(self):
        try:
            super().update()
        except (RuntimeError, ValueError, OSError):
            # Unreadable capacity should not crash the Qtile bar.
            if self.current_icon != "battery-missing":
                self.current_icon = "battery-missing"
                if self.images:
                    self.draw()


mod = "mod4"
terminal = guess_terminal()
bg = '28282899'
# @lazy.function

###############
## AutoStart ##
###############

@hook.subscribe.startup
def _osm_lockclean():
    subprocess.call(["/usr/local/bin/osm-launcher-lockclean"])

# Lock again after waking from sleep. Needs dbus-fast in the qtile venv
# to hear elogind's resume signal. osm-lockd only allows one copy, so
# it is safe if the screen was already locked before sleeping.
# No screen_change hook: that fires on every auto-rotate too.

@hook.subscribe.resume
def lock_on_resume():
    subprocess.Popen(["osm-lockd"])

@hook.subscribe.startup
def autostart():
    # Autostart Programs
    subprocess.Popen(['osm-paper-restore'])
    subprocess.Popen(['picom', '-b'])
    subprocess.Popen(['osm-lockd'])
    subprocess.Popen(['osm-powerd'])
    subprocess.Popen(['osm-widgets'])
    subprocess.Popen(['osm-notify'])
    subprocess.Popen(['osm-status'])
    subprocess.Popen(['osm-running'])
    subprocess.Popen(['osm-launcher', '--daemon'])
    subprocess.Popen(['osm-paper', '--daemon'])
    subprocess.Popen(['touchegg'])


@hook.subscribe.startup_complete
def _scrollbar():
    scrollerbar.install(qtile, height=16)
    subprocess.Popen([os.path.expanduser("~/.local/bin/alternix-touchscroll.py")])
def start_alternix_display_power():
    subprocess.Popen(["/usr/local/bin/osm-display-power"])
# def start_when_complete():

    # Function to update the time
    def update_time():
        clock_text.update(datetime.now().strftime("%H:%M:%S"))
        qtile.call_later(1, update_time)  # refresh every second

    update_time()

#############################
## Three Alternix desktops ##
#############################

# 1 = native Linux desktop, 2 = native Android Translation Layer apps, 3 = Wine/Proton.
# ATL starts each APK as an ordinary Linux process; no Android container or
# background desktop daemon is required when switching to group 2.
_group_launches = {"3": None}


def _desktop_size():
    """Usable output dimensions excluding Qtile's top and bottom bars."""
    screen = qtile.current_screen
    width = max(640, int(screen.width))
    reserved = sum(
        int(edge.size) for edge in (screen.top, screen.bottom)
        if edge is not None
    )
    height = max(480, int(screen.height) - reserved)
    return f"{width}x{height}"


def _start_group_desktop():
    name = getattr(qtile.current_group, "name", "")
    if name not in _group_launches:
        return
    previous = _group_launches[name]
    if previous is not None and previous.poll() is None:
        return  # this activation is still being handled
    env = os.environ.copy()
    env["ALTERNIX_DESKTOP_SIZE"] = _desktop_size()
    try:
        # Desktop 3 retains its existing Wine/Proton virtual desktop. Android
        # group 2 is demand-driven: ATL apps open directly when their launcher runs.
        if qtile.groups_map["3"].windows:
            return
        cmd = ["/usr/local/bin/alternix-exe", "--desktop"]
        _group_launches[name] = subprocess.Popen(
            cmd, env=env, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL, start_new_session=True,
        )
    except OSError as exc:
        print(f"Alternix desktop {name}: {exc}")


@hook.subscribe.setgroup
def _activate_group():
    _start_group_desktop()


@hook.subscribe.startup_complete
def _activate_initial_group():
    # Also handle a saved Qtile session which boots directly into desktop 3.
    _start_group_desktop()


def _wm_classes(client):
    try:
        return tuple(str(c).lower() for c in (client.get_wm_class() or ()))
    except (AttributeError, TypeError, ValueError):
        return ()


def _client_process_details(client):
    """Return process identity plus inherited Alternix launch markers."""
    try:
        pid = int(client.get_pid())
        if pid <= 0:
            return "", "", "", b""
        try:
            proc_exe = os.path.basename(os.readlink(f"/proc/{pid}/exe")).lower()
        except OSError:
            proc_exe = ""
        try:
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                cmdline = f.read().replace(b"\0", b" ").decode("utf-8", "ignore").lower()
        except OSError:
            cmdline = ""
        try:
            with open(f"/proc/{pid}/comm", encoding="utf-8") as f:
                comm = f.read().strip().lower()
        except OSError:
            comm = ""
        try:
            with open(f"/proc/{pid}/environ", "rb") as f:
                environment = f.read()
        except OSError:
            environment = b""
        return proc_exe, comm, cmdline, environment
    except (AttributeError, TypeError, ValueError):
        return "", "", "", b""


def _is_android_window(client):
    """Recognise ATL windows by WM_CLASS, process command and env marker."""
    classes = _wm_classes(client)
    if any("android-translation-layer" in c or c.startswith("atl-") for c in classes):
        return True

    proc_exe, comm, cmdline, environment = _client_process_details(client)
    if b"ALTERNIX_ANDROID_DESKTOP=2" in environment:
        return True
    if proc_exe == "android-translation-layer" or comm.startswith("android-trans"):
        return True
    if "android-translation-layer" in cmdline and ".apk" in cmdline:
        return True
    return False

def _is_osm_launcher_window(client):
    """Identify the OSM launcher by its X11 identity or owning process."""
    identity = " ".join(
        (*_wm_classes(client), str(getattr(client, "name", "") or "").lower())
    )
    if any(token in identity for token in ("osm-launcher", "osm_launcher", "osm launcher")):
        return True

    # Some GTK/Qt wrappers publish a generic WM_CLASS. Check the process as a
    # fallback so the rule still catches the launcher window in those builds.
    try:
        pid = int(client.get_pid())
        if pid <= 0:
            return False
        proc_exe = os.path.basename(os.readlink(f"/proc/{pid}/exe")).lower()
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            cmdline = f.read().replace(b"\0", b" ").decode("utf-8", "ignore").lower()
        with open(f"/proc/{pid}/comm", encoding="utf-8") as f:
            comm = f.read().strip().lower()
        process_identity = " ".join((proc_exe, comm, cmdline))
        return any(
            token in process_identity
            for token in ("osm-launcher", "osm_launcher", "osm launcher")
        )
    except (AttributeError, OSError, TypeError, ValueError):
        return False


def _force_osm_launcher_fullscreen(client):
    """Keep OSM Launcher fullscreen without fighting Qtile's float state.

    Qtile represents fullscreen windows using its floating-window state.
    Calling disable_floating() on a fullscreen client therefore exits
    fullscreen; immediately enabling fullscreen again causes visible flicker.
    Only request fullscreen when the client is not already fullscreen.
    """
    if not _is_osm_launcher_window(client):
        return False
    try:
        if not getattr(client, "fullscreen", False):
            client.enable_fullscreen()
        return True
    except (AttributeError, RuntimeError):
        # A client can disappear while Qtile is processing a hook.
        return False


def _toggle_fullscreen(qtile_obj):
    """Preserve the global fullscreen shortcut, except for locked OSM Launcher."""
    client = getattr(qtile_obj, "current_window", None)
    if client is None:
        return
    if _force_osm_launcher_fullscreen(client):
        return
    client.toggle_fullscreen()


def _toggle_floating(qtile_obj):
    """Do not allow OSM Launcher to be moved out of its fullscreen state."""
    client = getattr(qtile_obj, "current_window", None)
    if client is None:
        return
    if _force_osm_launcher_fullscreen(client):
        return
    client.toggle_floating()


@hook.subscribe.client_managed
@hook.subscribe.client_focus
def _keep_osm_launcher_fullscreen(client):
    # Run both when a window first enters Qtile and whenever it regains focus.
    # This also repairs the state if the application tries to withdraw its
    # fullscreen hint while the user is working elsewhere.
    _force_osm_launcher_fullscreen(client)


def _is_windows_window(client):
    classes = _wm_classes(client)
    if any(c.endswith(".exe") or c.startswith("wine") or
           c == "alternix-windows" for c in classes):
        return True
    if "alternix-windows" in str(getattr(client, "name", "")).lower():
        return True
    # Wine/Proton programs have many different WM_CLASS strings. Check the
    # real Linux process as a fallback instead of pinning just explorer.exe.
    try:
        pid = int(client.get_pid())
        if pid <= 0:
            return False
        proc_exe = os.path.basename(os.readlink(f"/proc/{pid}/exe")).lower()
        with open(f"/proc/{pid}/comm", encoding="utf-8") as f:
            comm = f.read().strip().lower()
        return (proc_exe.startswith(("wine", "proton")) or
                comm.endswith(".exe"))
    except (AttributeError, OSError, TypeError, ValueError):
        return False


@hook.subscribe.client_new
def _pin_desktop_windows(client):
    """Classify new application surfaces before Qtile places them."""
    try:
        wm_type = client.get_wm_type()
    except (AttributeError, TypeError):
        wm_type = None
    if wm_type in {"desktop", "dock", "notification", "splash", "tooltip",
                   "menu", "dropdown_menu", "popup_menu"}:
        return
    if _is_android_window(client):
        # Also catches ATL launched directly from a terminal or third-party
        # launcher: bring the Android desktop forward and keep the app there.
        client.togroup("2", switch_group=True)
        return
    target = "3" if _is_windows_window(client) else "1"
    client.togroup(target, switch_group=False)


###################
## System Graphs ##
###################

def show_graphs(qtile):
    screen = qtile.current_screen
    screen_width = screen.width
    screen_height = screen.height

    controls = [
        PopupWidget(
            widget=widget.CPUGraph(),
            row=0, col=0,
            row_span=2, col_span=6
        ),
        PopupWidget(
            widget=widget.NetGraph(),
            row=2, col=3,
            col_span=3
        ),
        PopupWidget(
            widget=widget.MemoryGraph(),
            row=2, col=0,
            col_span=3
        ),

        # Close button:
        # PopupImage(
        #     filename=expanduser("~/close_bar.png"),
        #     row=3, col=2,
        #     col_span=2,
        #     mouse_callbacks={"Button1": lambda: layout.hide()}
        # ),

    ]

    layout_popup = PopupGridLayout(
        qtile,
        rows=4,
        cols=6,
        height=screen_height // 3,
        width=screen_width,
        controls=controls,
        background="#000000",
        close_on_click=True
    )
    layout_popup.show(centered=False, x=0, y=65)

##########
## Keys ##
##########

keys = [
    # A list of available commands that can be bound to keys can be found
    # at https://docs.qtile.org/en/latest/manual/config/lazy.html
    # Switch between windows
#    Key([mod], "g", lazy.function(show_graphs)),
    Key([mod], "p", lazy.spawn("osm-power")),
    Key([mod], "a", lazy.spawn("osm-launcher")),
#    Key([mod], "l", lazy.spawn("osm-lockd")),
    Key([mod], "n", lazy.spawn("osm-rocker")),
    Key([mod], "Return", lazy.spawn(terminal), desc="Launch terminal"),
    Key([mod], "Tab", lazy.next_layout(), desc="Toggle between layouts"),
    Key([mod, "shift"], "c", lazy.window.kill(), desc="Kill focused window"),
    Key([mod], "f", lazy.function(_toggle_fullscreen), desc="Toggle fullscreen (except OSM Launcher)",),
    Key([mod], "t", lazy.function(_toggle_floating), desc="Toggle floating (except OSM Launcher)"),
    Key([mod, "control"], "r", lazy.reload_config(), desc="Reload the config"),
    #Key([mod, "control"], "q", lazy.shutdown(), desc="Shutdown Qtile"),
    Key([mod], "r", lazy.spawncmd(), desc="Spawn a command using a prompt widget"),

    Key([], "XF86AudioRaiseVolume", lazy.spawn("amixer -q set Master 5%+")),
    Key([], "XF86AudioLowerVolume", lazy.spawn("amixer -q set Master 5%-")),
    Key([], "XF86AudioMute", lazy.spawn("amixer -q set Master toggle")),

# Scrolling Layout:
#    Key([mod], "left", lazy.layout.left()),
#    Key([mod], "right", lazy.layout.right()),
    Key([mod, "shift"], "left", lazy.layout.shuffle_left()),
    Key([mod, "shift"], "right", lazy.layout.shuffle_right()),
    Key([mod], "Home", lazy.layout.first()),
    Key([mod], "End", lazy.layout.last()),
    Key([mod], "left", lazy.layout.scroll_left()),
    Key([mod], "right", lazy.layout.scroll_right()),
    Key([mod], "equal", lazy.layout.grow()),
    Key([mod], "minus", lazy.layout.shrink()),
    Key([mod], "c", lazy.layout.centre()),
]

# Add key bindings to switch VTs in Wayland.
# We can't check qtile.core.name in default config as it is loaded before qtile is started
# We therefore defer the check until the key binding is run by using .when(func=...)
for vt in range(1, 8):
    keys.append(
        Key(
            ["control", "mod1"],
            f"f{vt}",
            lazy.core.change_vt(vt).when(func=lambda: qtile.core.name == "wayland"),
            desc=f"Switch to VT{vt}",
        )
    )

groups = [
    Group("1", label="Linux"),
    Group("2", label="Android", layout="max", matches=[
        Match(func=_is_android_window),
    ]),
    Group("3", label="Windows", layout="max", matches=[
        Match(func=_is_windows_window),
    ]),
]

for i in groups:
    keys.extend(
        [
            # mod + group number = switch to group
            Key(
                [mod],
                i.name,
                lazy.group[i.name].toscreen(),
                desc=f"Switch to group {i.name}",
            ),
            # mod + shift + group number = switch to & move focused window to group
            Key(
                [mod, "shift"],
                i.name,
                lazy.window.togroup(i.name, switch_group=True),
                desc=f"Switch to & move focused window to group {i.name}",
            ),
        ]
    )


layouts = [
    layout.Max(border_width=0, margin=6),
    Scroller(
        border_width=3,
        border_focus="#2A2C32",
        border_normal="#494d6480",
        gap=10,
        edge_padding=10,
        column_widths=[0.34, 0.5, 0.67, 1.0],
        default_width=2,
        centre_focused=True,     # True = niri-style always-centred column
        unmap_offscreen=True,     # keeps picom off the Atom GPU's back
    ),
    # layout.Columns(border_focus_stack=["#d75f5f", "#8f3d3d"], border_width=8),
    #layout.RatioTile(margin=6),
    layout.MonadWide(border_width=0, margin=6),
    layout.MonadTall(border_width=0, margin=6),
    # commented out below due to osm-launcher rapid switching from fullscreen to floating window, resulting in a broken desktop - TO FIX..
    #FloatSnap(
    #    border_width=2,
    #    titlebar_height=25,
    #    joint_titlebar_height=20,
    #    snap_distance=10,
    #    snap_to_edges=True,
    #    snap_to_windows=True,
    #),
]

widget_defaults = dict(
    font="Comfortaa",
    fontsize=18,
    padding=3,
)
extension_defaults = widget_defaults.copy()

##################
## Screen Setup ##
##################

close_button = widget.TextBox(
    text="",  # start empty
    fontsize=25,
    mouse_callbacks={'Button1': lazy.window.kill()},
)

float_button = widget.TextBox(
    text="",
    fontsize=35,
    mouse_callbacks={'Button1': lazy.function(_toggle_floating)},
)

# --- Floating indicator glyphs (edit to taste) ---
FLOAT_OFF = "⎘"  # focused window is tiled
FLOAT_ON  = "⎗"  # focused window is floating

def _update_topbar_window_buttons(qtile_obj=None):
    """
    Updates close_button and float_button based on current group + focused window state.
    This updates the same TextBox objects placed in the bar widgets list.
    """
    q = qtile_obj or qtile
    g = getattr(q, "current_group", None)

    # No group or no windows => hide both buttons
    if not g or not getattr(g, "windows", None):
        close_button.update("")
        float_button.update("")
        return

    # At least one window exists in this group => show close button
    close_button.update(" ❌ ")

    # Show floating state for the currently focused window
    w = getattr(q, "current_window", None)
    if w and getattr(w, "floating", False):
        float_button.update(FLOAT_ON)
    else:
        float_button.update(FLOAT_OFF)

@hook.subscribe.client_managed
def _on_client_managed(window):
    _update_topbar_window_buttons(window.qtile)

@hook.subscribe.client_killed
def _on_client_killed(window):
    _update_topbar_window_buttons(window.qtile)

@hook.subscribe.client_focus
def _on_client_focus(window):
    _update_topbar_window_buttons(window.qtile)

@hook.subscribe.float_change
def _on_float_change():
    _update_topbar_window_buttons()

@hook.subscribe.setgroup
def _on_setgroup():
    _update_topbar_window_buttons()


screens = [
    # Main Screen:
    Screen(
        top=bar.Bar([
            widget.Spacer(length=15),
            # widget.Image(filename='~/.config/qtile/images/terminal.png', margin=2.5, mouse_callbacks={'Button1': lazy.spawn(terminal)}),
            widget.GroupBox(highlight_method='border', block_highlight_text_color='ffffff'),
            widget.Systray(),
            widget.Spacer(length=55),
            # widget.Prompt(),
            # widget.WindowName(),
            widget.Spacer(length=bar.STRETCH),
            widget.Clock(format="%H:%M", mouse_callbacks = {'Button1': lazy.spawn("osm-clock")}),
            # widget.Clock(format="%H:%M"),
            widget.Spacer(length=bar.STRETCH),
            _AlternixBattery(format='{percent:2.0%}'),
            _AlternixBatteryIcon(scale=1.5),
            widget.Spacer(length=15),
            widget.Volume(emoji=True),
            widget.CurrentLayout(mode='icon', scale=0.6),
            widget.Spacer(length=15),
            float_button,
            widget.Spacer(length=15),
            close_button,
            widget.Spacer(length=25),
            # widget.QuickExit(padding=8),
        ], size=35,
            # N,E,S,W compass directions for margin:
            margin=[0, 0, 0, 0], background=bg,
        ),
        bottom=bar.Bar(
            [
                widget.Spacer(length=15),
                widget.TaskList(
                    parse_text=no_text,
                    text_minimized="",
                    text_maximized="",
                    text_floating=""
                ),
                #widget.Spacer(length=bar.STRETCH),
                widget.Image(filename='~/.config/qtile/images/apps.png', margin=6,
                             mouse_callbacks={'Button1': lazy.spawn("osm-launcher")}),
                widget.Prompt(),
                widget.Spacer(length=bar.STRETCH),
                # AlternixOS on-screen keyboard toggle.
                widget.Image(filename='~/.config/qtile/images/keyboard.png', margin=6,
                             mouse_callbacks={'Button1': lazy.spawn("osm-keyboard --toggle")}),
                widget.Spacer(length=15),
            ], size=40, margin=[0, 0, 0, 0], background=bg,
        ),
        # x11_drag_polling_rate = 60,
    ),
]

# Drag floating layouts.
mouse = [
    Drag([mod], "Button1", lazy.window.set_position_floating(), start=lazy.window.get_position()),
    Drag([mod], "Button3", lazy.window.set_size_floating(), start=lazy.window.get_size()),
    Click([mod], "Button2", lazy.layout.centre()),
    Click([mod], "Button4", lazy.layout.left()),
    Click([mod], "Button5", lazy.layout.right()),

]

dgroups_key_binder = None
dgroups_app_rules = []  # type: list
follow_mouse_focus = False
bring_front_click = False
floats_kept_above = True
cursor_warp = False
floating_layout = layout.Floating(
    float_rules=[
        # Run the utility of `xprop` to see the wm class and name of an X client.
        *layout.Floating.default_float_rules,
        Match(wm_class="confirmreset"),  # gitk
        Match(wm_class="makebranch"),  # gitk
        Match(wm_class="maketag"),  # gitk
        Match(wm_class="ssh-askpass"),  # ssh-askpass
        Match(title="branchdialog"),  # gitk
        Match(title="pinentry"),  # GPG key password entry
    ]
)
auto_fullscreen = True
focus_on_window_activation = "smart"
reconfigure_screens = True

# Keep desktop-2 Android and desktop-3 Wine/Proton visible after returning
# from another group, even if they set minimize-on-focus-loss hints.
auto_minimize = False

# When using the Wayland backend, this can be used to configure input devices.
wl_input_rules = None

# xcursor theme (string or None) and size (integer) for Wayland backend
wl_xcursor_theme = None
wl_xcursor_size = 24

wmname = "LG3D"


# ── STALL WATCH — temporary diagnostic, remove once the cause is found ──
# If qtile's event loop stops for more than 3 seconds, every thread's
# stack is written to ~/.local/share/qtile/stall.log, showing exactly
# which line qtile is stuck on. Repeats every 5 seconds while stuck.
import faulthandler
_stall = {"beat": time.monotonic()}

def _stall_beat():
    _stall["beat"] = time.monotonic()
    qtile.call_later(0.5, _stall_beat)

def _stall_watch():
    path = os.path.expanduser("~/.local/share/qtile/stall.log")
    last_dump = 0.0
    while True:
        time.sleep(1)
        now = time.monotonic()
        lag = now - _stall["beat"]
        if lag > 3 and now - last_dump > 5:
            last_dump = now
            with open(path, "a") as f:
                f.write("\n=== qtile stuck for %.1fs at %s ===\n" % (lag, datetime.now()))
                f.flush()
                faulthandler.dump_traceback(file=f, all_threads=True)

@hook.subscribe.startup_complete
def _stall_start():
    _stall_beat()
    threading.Thread(target=_stall_watch, daemon=True).start()


# --- Alternix wallpaper refresh after XRandR/Qtile reconfiguration ---
# XRandR resizes the X root window when a tablet is rotated. The saved
# xwallpaper pixmap has the OLD size until it is painted again. Wait until
# Qtile finishes its RandR screen reconfiguration before restoring the
# wallpaper; --clear is handled by the existing osm-paper-restore utility.
# This is event-driven: no polling daemon and no second wallpaper program.
_osm_paper_refresh_timer = None


def _osm_paper_refresh_now():
    global _osm_paper_refresh_timer
    _osm_paper_refresh_timer = None
    try:
        subprocess.Popen(
            ["osm-paper-restore"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    except OSError:
        # Never let a missing desktop utility interrupt Qtile screen changes.
        pass


def _osm_paper_schedule_refresh():
    global _osm_paper_refresh_timer
    if _osm_paper_refresh_timer is not None:
        _osm_paper_refresh_timer.cancel()
    # Coalesce XRandR events briefly; the screens_reconfigured hook normally
    # means Qtile has already finished resizing. A long delay leaves a blank
    # portrait wallpaper area after the display becomes usable.
    _osm_paper_refresh_timer = qtile.call_later(0.12, _osm_paper_refresh_now)


@hook.subscribe.screen_change
def _osm_paper_screen_changed(event):
    # Qtile emits this BEFORE reconfigure_screens; this schedules a fallback
    # redraw for configurations where the post-reconfigure hook is not fired.
    _osm_paper_schedule_refresh()


@hook.subscribe.screens_reconfigured
def _osm_paper_screens_reconfigured():
    # Qtile emits this AFTER reconfigure_screens. Cancel the earlier timer and
    # repaint once at the final size/orientation (including inverted/180°).
    _osm_paper_schedule_refresh()
# --- End Alternix wallpaper refresh ---
