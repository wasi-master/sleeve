"""Show the pairing code on the computer when a Kindle asks to connect.

A window where the platform offers one, because notifications are easy to
miss or may be turned off; the Linux fallback is a notification. On macOS
and Linux it closes by itself after two minutes; the Windows window stays
until dismissed. Nothing here blocks.
"""
from __future__ import annotations

import logging
import platform
import shutil
import subprocess

log = logging.getLogger("sleeve.notify")


def show_code(code: str, device: str, settings_url: str) -> None:
    title = "Sleeve Helper"
    text = f"{device} wants to connect.\n\nType this code on the Kindle:\n\n{code[:3]} {code[3:]}"
    system = platform.system()
    try:
        if system == "Darwin":
            esc = lambda s: s.replace("\\", "\\\\").replace('"', '\\"')
            script = (f'display dialog "{esc(text)}" with title "{esc(title)}" '
                      f'buttons {{"Open settings", "OK"}} default button "OK" giving up after 120')
            p = subprocess.Popen(["osascript", "-e", script], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            _open_if_asked(p, settings_url)
        elif system == "Windows":
            ps = ("Add-Type -AssemblyName PresentationFramework;"
                  f"[System.Windows.MessageBox]::Show('{text.replace(chr(39), chr(39) * 2)}', '{title}')")
            subprocess.Popen(["powershell", "-NoProfile", "-WindowStyle", "Hidden", "-Command", ps],
                             creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        elif shutil.which("zenity"):
            subprocess.Popen(["zenity", "--info", "--title", title, "--text", text, "--timeout", "120"])
        elif shutil.which("notify-send"):
            subprocess.Popen(["notify-send", "-t", "120000", title, text])
    except Exception as e:   # a missing window must never break pairing
        log.warning("couldn't show the code: %s", e)


def _open_if_asked(p: subprocess.Popen, url: str) -> None:
    import threading
    import webbrowser

    def wait():
        out = p.communicate()[0] or ""
        if "Open settings" in out:
            webbrowser.open(url)
    threading.Thread(target=wait, daemon=True).start()
