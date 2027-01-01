#!/usr/bin/env python3
# Copyright (c) 2026 Lucas Holt
# SPDX-License-Identifier: BSD-2-Clause
"""Run Chat lifecycle checks with private storage, display and session bus."""
import contextlib
import http.server
import json
import threading
import time
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile

class StreamHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        self.send_response(404)
        self.end_headers()

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if self.path.endswith('/tokenize'):
            self.do_GET()
            return
        assert body['stream']
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream')
        self.end_headers()
        self.wfile.write(b'data: {"choices":[{"delta":{"content":"**Partial reply**"}}]}\n\n')
        # Never finish until GTK has actually displayed the preview.
        for _ in range(500):
            if (root / 'finish').exists():
                break
            time.sleep(.02)
        with contextlib.suppress(BrokenPipeError, ConnectionResetError):
            self.wfile.write(b'data: {"choices":[{"delta":{"content":" completed"}}]}\n\ndata: [DONE]\n\n')


with tempfile.TemporaryDirectory(prefix="midnight-chat-lifecycle-") as temporary:
    root = Path(temporary)
    environment = os.environ.copy()
    for key in ("DBUS_SESSION_BUS_ADDRESS", "DBUS_SESSION_BUS_PID", "SSH_AUTH_SOCK", "SSH_AGENT_PID"):
        environment.pop(key, None)
    for key, directory in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"),
                           ("XDG_CONFIG_DIRS", "system-config"), ("XDG_DATA_HOME", "data"),
                           ("XDG_CACHE_HOME", "cache"), ("XDG_STATE_HOME", "state"),
                           ("XDG_RUNTIME_DIR", "runtime")):
        (root / directory).mkdir(mode=0o700)
        environment[key] = str(root / directory)
    environment.update(G_DEBUG="fatal-criticals", NO_AT_BRIDGE="1")
    read_fd, write_fd = os.pipe()
    with (root / "xvfb.log").open("w") as log:
        server = subprocess.Popen(["Xvfb", "-displayfd", str(write_fd), "-screen", "0",
                                   "1280x720x24", "-nolisten", "tcp"],
                                  pass_fds=(write_fd,), stdout=log, stderr=subprocess.STDOUT)
        os.close(write_fd)
        try:
            with os.fdopen(read_fd) as stream:
                display = stream.readline().strip()
            if not display:
                raise RuntimeError("Xvfb failed to start")
            environment["DISPLAY"] = ":" + display
            fixture = http.server.ThreadingHTTPServer(('127.0.0.1', 0), StreamHandler)
            threading.Thread(target=fixture.serve_forever, daemon=True).start()
            process = subprocess.Popen(["dbus-run-session", "--", sys.argv[1],
                                        str(fixture.server_port), str(root / "finish")],
                                       env=environment, start_new_session=True)
            try:
                if process.wait(timeout=50):
                    raise RuntimeError("Chat lifecycle checks failed")
            finally:
                fixture.shutdown()
                fixture.server_close()
                with contextlib.suppress(ProcessLookupError):
                    os.killpg(process.pid, signal.SIGTERM)
                process.wait(timeout=5)
        finally:
            server.terminate()
            server.wait(timeout=5)
