#!/usr/bin/env python3
# Copyright (c) 2026 Lucas Holt
# SPDX-License-Identifier: BSD-2-Clause
"""Isolated D-Bus protocol test for ScreenCast and RemoteDesktop portals."""
import os
import shutil
import subprocess
import sys
import tempfile
import time


def find_free_display():
    for d in range(50, 99):
        if not os.path.exists(f'/tmp/.X11-unix/X{d}'):
            return d
    raise RuntimeError('No free X display')


def main():
    binary = sys.argv[1]
    display = find_free_display()
    with tempfile.TemporaryDirectory(prefix='midnight-portal-media-') as root:
        runtime = os.path.join(root, 'runtime')
        os.makedirs(runtime, mode=0o700)
        consent_script = os.path.join(root, 'consent.sh')
        consent_flag = os.path.join(root, 'consent-mode')
        with open(consent_flag, 'w') as f:
            f.write('allow')
        with open(consent_script, 'w') as f:
            f.write(
                f'#!/bin/sh\n'
                f'cat >/dev/null\n'
                f'mode=$(cat "{consent_flag}")\n'
                f'if [ "$mode" = "deny" ]; then exit 1; fi\n'
                f'printf "monitor:0\\n"\n'
            )
        os.chmod(consent_script, 0o700)

        env = os.environ.copy()
        env['DISPLAY'] = f':{display}'
        env['XDG_RUNTIME_DIR'] = runtime

        xvfb = subprocess.Popen(
            ['Xvfb', f':{display}', '-screen', '0', '1280x720x24'],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
        pw = None
        proc = None
        try:
            for _ in range(50):
                if os.path.exists(f'/tmp/.X11-unix/X{display}'):
                    break
                time.sleep(0.1)

            has_pw = '0'
            if shutil.which('pipewire'):
                pw = subprocess.Popen(['pipewire'], env=env,
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                time.sleep(0.3)
                if pw.poll() is None:
                    has_pw = '1'

            dbus = subprocess.Popen(
                ['dbus-daemon', '--session', '--nofork', '--print-address=1'],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, env=env)
            try:
                bus_addr = dbus.stdout.readline().strip()
                assert bus_addr.startswith('unix:'), f'Unexpected bus address: {bus_addr}'
                env['DBUS_SESSION_BUS_ADDRESS'] = bus_addr

                proc = subprocess.Popen(
                    [binary, consent_script],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
                ready = proc.stdout.readline().strip()
                assert ready == 'READY', f'Backend did not become ready: {ready}'

                subprocess.run(
                    [binary, '--client', consent_flag, has_pw, str(proc.pid)],
                    env=env, check=True, timeout=20)
            finally:
                if proc is not None and proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)
                dbus.terminate()
                dbus.wait(timeout=5)
        finally:
            if pw is not None and pw.poll() is None:
                pw.terminate()
                pw.wait(timeout=5)
            xvfb.terminate()
            xvfb.wait(timeout=5)


if __name__ == '__main__':
    main()
