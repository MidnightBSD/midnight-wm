#!/usr/bin/env python3
"""Isolated Xvfb test for EWMH sticky state, extended window types, and compositor hints."""

from __future__ import annotations

import ctypes
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time


class X11Client:
    def __init__(self, display_name: str) -> None:
        self.lib = ctypes.CDLL("libX11.so.6")
        self.lib.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.lib.XOpenDisplay.restype = ctypes.c_void_p
        self.lib.XCloseDisplay.argtypes = [ctypes.c_void_p]
        self.lib.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
        self.lib.XDefaultRootWindow.restype = ctypes.c_ulong
        self.lib.XCreateSimpleWindow.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_uint,
            ctypes.c_uint,
            ctypes.c_uint,
            ctypes.c_ulong,
            ctypes.c_ulong,
        ]
        self.lib.XCreateSimpleWindow.restype = ctypes.c_ulong
        self.lib.XDestroyWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        self.lib.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        self.lib.XFlush.argtypes = [ctypes.c_void_p]
        self.lib.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
        self.lib.XInternAtom.restype = ctypes.c_ulong
        self.lib.XSetWMProtocols.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.c_int,
        ]
        self.lib.XChangeProperty.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.c_ulong,
            ctypes.c_ulong,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_void_p,
            ctypes.c_int,
        ]
        self.lib.XQueryTree.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.c_ulong),
            ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)),
            ctypes.POINTER(ctypes.c_uint),
        ]
        self.lib.XQueryTree.restype = ctypes.c_int
        self.lib.XFree.argtypes = [ctypes.c_void_p]

        class XClientMessageEvent(ctypes.Structure):
            _fields_ = [
                ("type", ctypes.c_int),
                ("serial", ctypes.c_ulong),
                ("send_event", ctypes.c_int),
                ("display", ctypes.c_void_p),
                ("window", ctypes.c_ulong),
                ("message_type", ctypes.c_ulong),
                ("format", ctypes.c_int),
                ("l", ctypes.c_long * 5),
            ]

        class XEvent(ctypes.Union):
            _fields_ = [("xclient", XClientMessageEvent), ("pad", ctypes.c_long * 24)]

        self.XEvent = XEvent
        self.lib.XSendEvent.argtypes = [
            ctypes.c_void_p,
            ctypes.c_ulong,
            ctypes.c_int,
            ctypes.c_long,
            ctypes.POINTER(XEvent),
        ]

        self.dpy = self.lib.XOpenDisplay(display_name.encode())
        if not self.dpy:
            raise RuntimeError(f"Failed to open display {display_name}")
        self.root = self.lib.XDefaultRootWindow(self.dpy)

    def close(self) -> None:
        if self.dpy:
            self.lib.XCloseDisplay(self.dpy)
            self.dpy = None

    def atom(self, name: str) -> int:
        return int(self.lib.XInternAtom(self.dpy, name.encode(), 0))

    def create_window(self, x: int = 40, y: int = 40, w: int = 240, h: int = 160) -> int:
        win = self.lib.XCreateSimpleWindow(self.dpy, self.root, x, y, w, h, 0, 0, 0)
        self.lib.XFlush(self.dpy)
        return int(win)

    def set_cardinal_prop(self, win: int, prop: str, value: int) -> None:
        self.set_cardinal_list_prop(win, prop, [value])

    def set_cardinal_list_prop(self, win: int, prop: str, values: list[int]) -> None:
        arr = (ctypes.c_ulong * len(values))(*values)
        self.lib.XChangeProperty(
            self.dpy,
            win,
            self.atom(prop),
            6,  # XA_CARDINAL
            32,
            0,  # PropModeReplace
            arr,
            len(values),
        )
        self.lib.XFlush(self.dpy)

    def set_atom_prop(self, win: int, prop: str, atom_name: str) -> None:
        val = ctypes.c_ulong(self.atom(atom_name))
        self.lib.XChangeProperty(
            self.dpy,
            win,
            self.atom(prop),
            4,  # XA_ATOM
            32,
            0,  # PropModeReplace
            ctypes.byref(val),
            1,
        )
        self.lib.XFlush(self.dpy)

    def set_utf8_prop(self, win: int, prop: str, text: str) -> None:
        data = text.encode("utf-8")
        self.lib.XChangeProperty(
            self.dpy,
            win,
            self.atom(prop),
            self.atom("UTF8_STRING"),
            8,
            0,
            data,
            len(data),
        )
        self.lib.XFlush(self.dpy)

    def set_string_prop(self, win: int, prop: str, text: str) -> None:
        data = text.encode("latin-1")
        self.lib.XChangeProperty(
            self.dpy,
            win,
            self.atom(prop),
            31,  # XA_STRING
            8,
            0,
            data,
            len(data),
        )
        self.lib.XFlush(self.dpy)

    def set_protocols(self, win: int, names: list[str]) -> None:
        arr = (ctypes.c_ulong * len(names))(*(self.atom(n) for n in names))
        self.lib.XSetWMProtocols(self.dpy, win, arr, len(names))
        self.lib.XFlush(self.dpy)

    def map_window(self, win: int) -> None:
        self.lib.XMapWindow(self.dpy, win)
        self.lib.XSync(self.dpy, 0)

    def destroy_window(self, win: int) -> None:
        self.lib.XDestroyWindow(self.dpy, win)
        self.lib.XSync(self.dpy, 0)

    def parent_of(self, win: int) -> int:
        root_ret = ctypes.c_ulong()
        parent_ret = ctypes.c_ulong()
        children_ret = ctypes.POINTER(ctypes.c_ulong)()
        nchildren = ctypes.c_uint()
        ok = self.lib.XQueryTree(
            self.dpy,
            win,
            ctypes.byref(root_ret),
            ctypes.byref(parent_ret),
            ctypes.byref(children_ret),
            ctypes.byref(nchildren),
        )
        if children_ret:
            self.lib.XFree(children_ret)
        if not ok:
            raise RuntimeError(f"XQueryTree failed for {hex(win)}")
        return int(parent_ret.value)

    def send_client_message(self, win: int, msg_type: str, data: list[int]) -> None:
        ev = self.XEvent()
        ev.xclient.type = 33  # ClientMessage
        ev.xclient.display = self.dpy
        ev.xclient.window = win
        ev.xclient.message_type = self.atom(msg_type)
        ev.xclient.format = 32
        for idx, val in enumerate(data[:5]):
            ev.xclient.l[idx] = val
        # SubstructureRedirectMask | SubstructureNotifyMask = (1<<20) | (1<<19)
        self.lib.XSendEvent(self.dpy, self.root, 0, (1 << 20) | (1 << 19), ctypes.byref(ev))
        self.lib.XSync(self.dpy, 0)


def xprop(env: dict[str, str], win: int | None = None) -> str:
    cmd = ["xprop"]
    if win is None:
        cmd.append("-root")
    else:
        cmd.extend(["-id", hex(win)])
    return subprocess.check_output(cmd, env=env, text=True)


def wait_until(predicate, timeout: float = 4.0, desc: str = "condition") -> None:
    deadline = time.monotonic() + timeout
    last_err = None
    while time.monotonic() < deadline:
        try:
            if predicate():
                return
        except Exception as exc:  # noqa: BLE001
            last_err = exc
        time.sleep(0.05)
    if last_err is not None:
        raise AssertionError(f"Timed out waiting for {desc}: {last_err}")
    raise AssertionError(f"Timed out waiting for {desc}")


def main() -> int:
    wm_bin = sys.argv[1] if len(sys.argv) > 1 else "./build/midnight-wm"
    if not os.path.exists(wm_bin):
        print(f"midnight-wm binary not found: {wm_bin}", file=sys.stderr)
        return 1

    tmp_dir = tempfile.mkdtemp(prefix="mwm-ewmh-hints-")
    xvfb = None
    wm = None
    x11 = None
    try:
        for sub in ("home", "config", "data", "runtime"):
            os.makedirs(os.path.join(tmp_dir, sub), exist_ok=True)
        os.chmod(os.path.join(tmp_dir, "runtime"), 0o700)

        display_num = 100 + (os.getpid() % 50)
        display = f":{display_num}"
        env = os.environ.copy()
        env["DISPLAY"] = display
        env["HOME"] = os.path.join(tmp_dir, "home")
        env["XDG_CONFIG_HOME"] = os.path.join(tmp_dir, "config")
        env["XDG_DATA_HOME"] = os.path.join(tmp_dir, "data")
        env["XDG_RUNTIME_DIR"] = os.path.join(tmp_dir, "runtime")

        xvfb = subprocess.Popen(
            ["Xvfb", display, "-screen", "0", "1280x720x24", "-nolisten", "tcp"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        sock_path = f"/tmp/.X11-unix/X{display_num}"
        wait_until(lambda: os.path.exists(sock_path), desc="Xvfb socket")

        wm = subprocess.Popen(
            [wm_bin],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            env=env,
        )

        # 1. Verify _NET_SUPPORTED includes all new atoms.
        expected_supported = [
            "_NET_WM_STATE_STICKY",
            "_NET_WM_ACTION_STICK",
            "_NET_WM_WINDOW_TYPE_DESKTOP",
            "_NET_WM_WINDOW_TYPE_NOTIFICATION",
            "_NET_WM_WINDOW_TYPE_TOOLTIP",
            "_NET_WM_WINDOW_TYPE_POPUP_MENU",
            "_NET_WM_WINDOW_TYPE_DROPDOWN_MENU",
            "_NET_WM_WINDOW_TYPE_COMBO",
            "_NET_WM_WINDOW_TYPE_DND",
            "_NET_WM_WINDOW_OPACITY",
            "_NET_WM_BYPASS_COMPOSITOR",
            "_NET_WM_OPAQUE_REGION",
            "_GTK_FRAME_EXTENTS",
            "_NET_WM_WINDOW_TYPE_NORMAL",
            "_NET_VIRTUAL_ROOTS",
            "_NET_DESKTOP_VIEWPORT",
            "_NET_WM_FULL_PLACEMENT",
            "_NET_WM_ICON_NAME",
            "_NET_WM_VISIBLE_ICON_NAME",
            "_NET_WM_PID",
        ]
        wait_until(
            lambda: all(atom in xprop(env) for atom in expected_supported)
            and "_NET_VIRTUAL_ROOTS(WINDOW)" in xprop(env)
            and "_NET_DESKTOP_VIEWPORT(CARDINAL)" in xprop(env),
            desc="_NET_SUPPORTED atoms and root properties",
        )

        x11 = X11Client(display)

        # 2. Create a normal client window with initial opacity & bypass_compositor.
        win = x11.create_window()
        initial_opacity = 0x80000000
        x11.set_cardinal_prop(win, "_NET_WM_WINDOW_OPACITY", initial_opacity)
        x11.set_cardinal_prop(win, "_NET_WM_BYPASS_COMPOSITOR", 1)
        x11.map_window(win)

        frame_id = 0

        def has_frame() -> bool:
            nonlocal frame_id
            p = x11.parent_of(win)
            if p != x11.root and p != 0:
                frame_id = p
                return True
            return False

        wait_until(has_frame, desc="client reparented into frame")

        wait_until(
            lambda: "_NET_WM_ACTION_STICK" in xprop(env, win)
            and "_NET_WM_WINDOW_OPACITY(CARDINAL) = 2147483648" in xprop(env, frame_id)
            and "_NET_WM_BYPASS_COMPOSITOR(CARDINAL) = 1" in xprop(env, frame_id),
            desc="initial allowed action and forwarded compositor hints on frame",
        )

        # 3. Live-update _NET_WM_WINDOW_OPACITY, _NET_WM_BYPASS_COMPOSITOR, and _NET_WM_OPAQUE_REGION.
        x11.set_cardinal_prop(win, "_NET_WM_WINDOW_OPACITY", 0x40000000)
        x11.set_cardinal_prop(win, "_NET_WM_BYPASS_COMPOSITOR", 2)
        x11.set_cardinal_list_prop(win, "_NET_WM_OPAQUE_REGION", [0, 0, 100, 80])
        wait_until(
            lambda: "_NET_WM_WINDOW_OPACITY(CARDINAL) = 1073741824" in xprop(env, frame_id)
            and "_NET_WM_BYPASS_COMPOSITOR(CARDINAL) = 2" in xprop(env, frame_id)
            and "_NET_WM_OPAQUE_REGION(CARDINAL) = 5, 28, 100, 80" in xprop(env, frame_id),
            desc="live compositor hint update on frame",
        )

        # 3b. _GTK_FRAME_EXTENTS adjusts maximized geometry.
        x11.set_cardinal_list_prop(win, "_GTK_FRAME_EXTENTS", [10, 10, 12, 14])
        max_horz = x11.atom("_NET_WM_STATE_MAXIMIZED_HORZ")
        max_vert = x11.atom("_NET_WM_STATE_MAXIMIZED_VERT")
        x11.send_client_message(win, "_NET_WM_STATE", [1, max_horz, max_vert, 1, 0])
        wait_until(
            lambda: "_NET_WM_STATE_MAXIMIZED_HORZ" in xprop(env, win)
            and "_NET_WM_STATE_MAXIMIZED_VERT" in xprop(env, win),
            desc="maximized with _GTK_FRAME_EXTENTS",
        )
        # Unmaximize so subsequent checks start clean.
        x11.send_client_message(win, "_NET_WM_STATE", [0, max_horz, max_vert, 1, 0])
        wait_until(
            lambda: "_NET_WM_STATE_MAXIMIZED_HORZ" not in xprop(env, win),
            desc="unmaximized after _GTK_FRAME_EXTENTS check",
        )

        # 4. Toggle _NET_WM_STATE_STICKY via _NET_WM_STATE ClientMessage.
        sticky_atom = x11.atom("_NET_WM_STATE_STICKY")
        x11.send_client_message(win, "_NET_WM_STATE", [1, sticky_atom, 0, 1, 0])
        wait_until(
            lambda: "_NET_WM_STATE_STICKY" in xprop(env, win)
            and "_NET_WM_DESKTOP(CARDINAL) = 4294967295" in xprop(env, win),
            desc="_NET_WM_STATE_STICKY added and _NET_WM_DESKTOP set to all_desktops",
        )

        # Remove _NET_WM_STATE_STICKY via _NET_WM_STATE ClientMessage.
        x11.send_client_message(win, "_NET_WM_STATE", [0, sticky_atom, 0, 1, 0])
        wait_until(
            lambda: "_NET_WM_STATE_STICKY" not in xprop(env, win)
            and "_NET_WM_DESKTOP(CARDINAL) = 0" in xprop(env, win),
            desc="_NET_WM_STATE_STICKY removed",
        )

        # 5. _NET_WM_WINDOW_TYPE_NOTIFICATION gets skip_taskbar/skip_pager/above.
        notif = x11.create_window(80, 80, 200, 60)
        x11.set_atom_prop(notif, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_NOTIFICATION")
        x11.map_window(notif)
        wait_until(
            lambda: all(
                s in xprop(env, notif)
                for s in (
                    "_NET_WM_STATE_SKIP_TASKBAR",
                    "_NET_WM_STATE_SKIP_PAGER",
                    "_NET_WM_STATE_ABOVE",
                )
            ),
            desc="_NET_WM_WINDOW_TYPE_NOTIFICATION states",
        )

        # 6. _NET_WM_WINDOW_TYPE_TOOLTIP is left unmanaged (stays parented to root).
        tooltip = x11.create_window(120, 120, 120, 30)
        x11.set_atom_prop(tooltip, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_TOOLTIP")
        x11.map_window(tooltip)
        time.sleep(0.25)
        assert x11.parent_of(tooltip) == x11.root, "tooltip should remain parented to root"

        # 7. Unresponsive _NET_WM_PING sets _NET_WM_VISIBLE_NAME & _NET_WM_VISIBLE_ICON_NAME,
        # and _NET_CLOSE_WINDOW force-quits via _NET_WM_PID + WM_CLIENT_MACHINE.
        hung_child = subprocess.Popen(
            [sys.executable, "-c", "import time; time.sleep(60)"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        hung_x11 = X11Client(display)
        try:
            hung = hung_x11.create_window(140, 140, 220, 120)
            hung_x11.set_utf8_prop(hung, "_NET_WM_NAME", "Hung App")
            hung_x11.set_utf8_prop(hung, "_NET_WM_ICON_NAME", "Hung")
            hung_x11.set_cardinal_prop(hung, "_NET_WM_PID", hung_child.pid)
            hung_x11.set_string_prop(hung, "WM_CLIENT_MACHINE", socket.gethostname())
            hung_x11.set_protocols(hung, ["WM_DELETE_WINDOW", "_NET_WM_PING"])
            hung_x11.map_window(hung)

            wait_until(
                lambda: "Hung App (Not responding)" in xprop(env, hung)
                and "Hung (Not responding)" in xprop(env, hung),
                timeout=8.0,
                desc="unresponsive _NET_WM_VISIBLE_NAME and _NET_WM_VISIBLE_ICON_NAME",
            )

            x11.send_client_message(hung, "_NET_CLOSE_WINDOW", [0, 1, 0, 0, 0])
            wait_until(
                lambda: hung_child.poll() is not None,
                timeout=4.0,
                desc="force quit of unresponsive client via _NET_WM_PID",
            )
        finally:
            hung_x11.dpy = None  # Killed by WM via xcb_kill_client
            if hung_child.poll() is None:
                hung_child.kill()
                hung_child.wait(timeout=2)

        x11.destroy_window(tooltip)
        x11.destroy_window(notif)
        x11.destroy_window(win)
        print("PASS: EWMH sticky, notification/tooltip types, opacity, bypass_compositor, icon_name, and pid force-quit verified")
        return 0
    finally:
        if x11 is not None:
            x11.close()
        if wm is not None:
            wm.terminate()
            try:
                wm.wait(timeout=3)
            except subprocess.TimeoutExpired:
                wm.kill()
        if xvfb is not None:
            xvfb.terminate()
            try:
                xvfb.wait(timeout=3)
            except subprocess.TimeoutExpired:
                xvfb.kill()
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
