"""HTTP on the local network, plus a UDP answer so Kindles can find the helper."""
from __future__ import annotations

import json
import logging
import os
import re
import socket
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qsl, urlsplit

from .api import Api, Reply
from .config import DISCOVERY_PORT, VERSION

log = logging.getLogger("sleeve.http")


def no_secrets(line: str) -> str:
    """Subsonic puts the sign-in in the address; it stays out of the log."""
    return re.sub(r"([?&](?:p|t|s|key|code|token|state)=)[^&\s\"]+", r"\1…", line)


class TooBig(Exception):
    pass


class BaseHandler(BaseHTTPRequestHandler):
    server_version = f"SleeveHelper/{VERSION}"
    protocol_version = "HTTP/1.1"
    timeout = 90                 # a connection that goes quiet doesn't hold its thread for ever

    def log_message(self, fmt, *args):
        log.debug("%s %s", self.address_string(), no_secrets(fmt % args))

    def _query(self) -> tuple[str, dict, dict]:
        u = urlsplit(self.path)
        q = dict(parse_qsl(u.query, keep_blank_values=True))
        body = {}
        size = self.headers.get("Content-Length") or "0"
        n = int(size) if size.isdigit() else -1
        if n < 0 or n > self.max_body(u.path) or self.headers.get("Transfer-Encoding"):
            # what's left unread would be taken for the next request
            self.close_connection = True
            raise TooBig
        if n:
            raw = self.rfile.read(n)
            ctype = self.headers.get("Content-Type", "")
            if "json" in ctype:
                try:
                    body = json.loads(raw or b"{}")
                except ValueError:
                    body = {}
                if not isinstance(body, dict):
                    body = {}
            else:
                body = dict(parse_qsl(raw.decode("utf-8", "replace"), keep_blank_values=True))
                q = {**body, **q}   # Subsonic apps may POST their parameters
        return u.path, q, body

    def max_body(self, path: str) -> int:
        return 8 << 20

    def cookie(self, name: str) -> str:
        for part in (self.headers.get("Cookie") or "").split(";"):
            k, _, v = part.strip().partition("=")
            if k == name:
                return v
        return ""

    def local(self) -> bool:
        return self.client_address[0] in ("127.0.0.1", "::1", "::ffff:127.0.0.1")

    def do_GET(self):
        self.route()

    def do_POST(self):
        self.route()

    def do_HEAD(self):
        self.route(head=True)

    def route(self, head=False):
        try:
            try:
                rep = self.dispatch(*self._query())
            except TooBig:
                rep = Reply(data=b"Too much at once", mime="text/plain", status=413)
            self.send(rep, head)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except Exception:
            log.exception("request %s", no_secrets(self.path))
            try:
                self.send(Reply(data=b"Something went wrong", mime="text/plain", status=500), head)
            except OSError:
                pass

    def send(self, rep: Reply, head: bool):
        if rep.status in (301, 302, 303):
            self.send_response(rep.status)
            if rep.cookie:
                self.send_header("Set-Cookie", rep.cookie)
            self.send_header("Location", rep.body)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if rep.file is not None:
            return self.send_file(rep.file, rep.mime, head)
        data = rep.data if rep.data is not None else json.dumps(rep.body, ensure_ascii=False).encode()
        self.send_response(rep.status)
        if rep.cookie:
            self.send_header("Set-Cookie", rep.cookie)
        self.send_header("Content-Type", rep.mime if rep.data is not None else "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        if self.close_connection:
            self.send_header("Connection", "close")
        self.end_headers()
        if not head:
            self.wfile.write(data)

    def end_headers(self):
        for k, v in self.extra_headers().items():
            self.send_header(k, v)
        super().end_headers()

    def extra_headers(self) -> dict:
        return {}

    def send_file(self, path: Path, mime: str, head: bool):
        size = path.stat().st_size
        start, end = 0, size - 1
        rng = self.headers.get("Range")
        m = re.match(r"bytes=(\d*)-(\d*)", rng or "")
        if m and size:
            if m.group(1):
                start = int(m.group(1))
                end = int(m.group(2)) if m.group(2) else size - 1
            elif m.group(2):
                start = max(0, size - int(m.group(2)))
            end = min(end, size - 1)
            if start > end:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        else:
            self.send_response(200)
        self.send_header("Content-Type", mime)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        if head:
            return
        with open(path, "rb") as f:
            f.seek(start)
            left = end - start + 1
            while left > 0:
                chunk = f.read(min(1 << 16, left))
                if not chunk:
                    break
                self.wfile.write(chunk)
                left -= len(chunk)


def make_handler(api: Api, web):
    """The personal helper: one library; settings open only on this computer."""
    class Handler(BaseHandler):
        def dispatch(self, path: str, q: dict, body: dict) -> Reply:
            if path.startswith("/rest/"):
                rep = api.handle_rest(path[6:], q)
            elif path.startswith("/sleeve/"):
                rep = api.handle_sleeve(path[8:].strip("/"), q, body)
            elif path == "/" or path.startswith("/settings"):
                host = (self.headers.get("Host") or "").split(":")[0].strip("[]")
                key = api.settings.get("phone_key") or ""
                if key and q.get("key") == key:
                    # the address shown on the Kindle: remember it in a cookie and drop it from the bar
                    # Lax: phones don't send a Strict one back after a link opened from the camera or another app
                    rep = Reply("/", status=303, cookie=f"sleeve_key={key}; Path=/; HttpOnly; SameSite=Lax")
                elif key and self.cookie("sleeve_key") == key:
                    if self.command == "POST" and (self.headers.get("Origin") or "") not in ("", f"http://{self.headers.get('Host')}"):
                        rep = Reply(data=b"Changes come only from the settings page.", mime="text/plain", status=403)
                    else:
                        rep = web.handle(self.command, path, q, body)
                elif not self.local() or host not in ("localhost", "127.0.0.1", "::1"):
                    # loopback only, and by name too, so a web page can't reach it by DNS rebinding
                    rep = Reply(data=b"This link has expired. On the Kindle, open Sign in by phone again and use the new link." if key
                                else b"Settings open only on the computer running Sleeve Helper.",
                                mime="text/plain; charset=utf-8", status=403)
                elif self.command == "POST" and not re.match(r"^https?://(localhost|127\.0\.0\.1|\[::1\])(:\d+)?$",
                                                             self.headers.get("Origin") or "http://localhost"):
                    rep = Reply(data=b"Changes come only from the settings page.", mime="text/plain", status=403)
                else:
                    rep = web.handle(self.command, path, q, body)
            else:
                rep = Reply(data=b"Not found", mime="text/plain", status=404)
            return rep

    return Handler


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    slots = None                 # hosting: a semaphore over open connections

    def process_request(self, request, client_address):
        if self.slots and not self.slots.acquire(blocking=False):
            self.shutdown_request(request)      # full: the proxy answers for us
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            if self.slots:
                self.slots.release()


def serve(api: Api, web, port: int, host: str = "0.0.0.0") -> Server:
    srv = Server((host, port), make_handler(api, web))
    threading.Thread(target=srv.serve_forever, daemon=True, name="http").start()
    return srv


def answer_discovery(settings, port: int):
    """Kindles broadcast 'SLEEVE-HELPER?' on the Wi-Fi; every helper answers with its name and port."""
    def loop():
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            if hasattr(socket, "SO_REUSEPORT"):
                try:
                    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
                except OSError:
                    pass
            s.bind(("", DISCOVERY_PORT))
        except OSError as e:
            log.warning("discovery off: %s", e)
            return
        while True:
            try:
                data, addr = s.recvfrom(512)
            except OSError:
                continue
            if data.strip().startswith(b"SLEEVE-HELPER?"):
                reply = json.dumps({"app": "sleeve-helper", "name": settings.display_name, "port": port,
                                    "version": VERSION, "id": settings["id"]}).encode()
                try:
                    s.sendto(reply, addr)
                except OSError:
                    pass
    threading.Thread(target=loop, daemon=True, name="discovery").start()
