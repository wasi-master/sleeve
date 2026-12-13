"""The way in from the internet. One owner, whose library is the helper's own.
With accounts switched on, other people can be invited; each gets their own
settings, library, sign-ins and songs under people/<uid>/."""
from __future__ import annotations

import json
import logging
import os
import re
import secrets
import shutil
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urlsplit

from .accounts import Accounts, Limiter
from .api import ApiError
from .config import Settings, friendly_host

log = logging.getLogger("sleeve.hub")

LINK_LETTERS = "BCDFGHJKLMNPQRSTVWXZ"      # no vowels (no words), nothing that reads as a digit
LINK_SECONDS = 600
LINK_MAX = 500


def check_public_url(url: str) -> str:
    u = urlsplit((url or "").strip().rstrip("/"))
    if u.scheme != "https" or not u.hostname or u.path or u.query or u.username:
        raise ValueError("The address has to look like https://music.example.com")
    return f"https://{u.netloc.lower()}"


@dataclass
class HostInfo:
    """What a person's own settings need to know about the server they're on."""
    public_url: str
    name: str
    quota_gb: float = 5.0


@dataclass
class Link:
    """A Kindle waiting for someone to approve its code."""
    code: str
    device: str
    started: float
    state: str = "waiting"                  # waiting, ok, denied
    reply: dict | None = None
    sent: float = 0.0


class Person:
    def __init__(self, uid: str, settings, parts):
        self.uid, self.settings = uid, settings
        self.store, self.sources, self.dl, self.syncer, self.api, self.web = parts

    def stop(self):
        self.syncer.stop()
        self.dl.stop()


class Hub:
    def __init__(self, home: Path, own: Person | None = None, workers: int | None = None):
        self.home = home
        self.own = own                      # the owner's library, when it is this helper's own
        self.conf_path = home / "host.json"
        self.conf = {"id": secrets.token_hex(8), "public_url": "", "name": "", "owner": "", "accounts": False,
                     "quota_gb": 5.0, "workers": 2}
        if self.conf_path.exists():
            self.conf.update(json.loads(self.conf_path.read_text("utf-8")))
        if own:
            self.conf["id"] = own.settings["id"]    # the same helper, whichever way a Kindle reaches it
        home.mkdir(parents=True, exist_ok=True)
        try:
            os.chmod(home, 0o700)           # sign-ins to people's music services are in here
        except OSError:
            pass
        self.accounts = Accounts(home / "accounts.db")
        self.slots = threading.BoundedSemaphore(int(workers or self.conf["workers"]))
        self.loaded: dict[str, Person] = {}
        self.links: dict[str, Link] = {}    # by poll token
        self.lock = threading.RLock()
        self.link_starts = Limiter(10, 600)
        self.link_tries = Limiter(20, 600)

    def configure(self, **changes):
        self.conf.update({k: v for k, v in changes.items() if v is not None})
        tmp = self.conf_path.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.conf, indent=2), "utf-8")
        os.replace(tmp, self.conf_path)

    @property
    def public_url(self) -> str:
        return self.conf["public_url"]

    @property
    def name(self) -> str:
        return self.conf["name"] or (self.own.settings.display_name if self.own else "") or urlsplit(self.public_url).hostname or friendly_host()

    # ---- people ----

    @property
    def many(self) -> bool:
        return bool(self.conf["accounts"])

    def allowed(self, uid: str) -> bool:
        return self.many or uid == self.conf["owner"]

    def let_others(self, on: bool):
        self.configure(accounts=on)
        if on:
            self.load_all()
        else:
            for uid in [u for u in self.loaded if not self.allowed(u)]:
                self.unload(uid)

    def claim(self, p: dict):
        """The first admin is the owner."""
        if p["admin"] and not self.accounts.person(self.conf["owner"]):
            self.configure(owner=p["uid"])

    def set_owner(self, password: str):
        """The owner's password, set on the computer itself. Also how a forgotten one is replaced."""
        if self.accounts.person(self.conf["owner"]):
            self.accounts.set_password(self.conf["owner"], password)
        else:
            self.claim(self.accounts.accept(self.accounts.invite("admin"), "Owner", password))

    def folder(self, uid: str) -> Path:
        if not re.fullmatch(r"[0-9a-f]{12}", uid):
            raise ValueError("uid")
        return self.home / "people" / uid

    def person(self, uid: str) -> Person:
        with self.lock:
            if self.own and uid == self.conf["owner"]:
                return self.own
            p = self.loaded.get(uid)
            if p:
                return p
            from .__main__ import build
            folder = self.folder(uid)
            folder.mkdir(parents=True, exist_ok=True)
            s = Settings(folder, host=HostInfo(self.public_url, self.name, float(self.conf["quota_gb"])))
            p = Person(uid, s, build(s, workers=1, slots=self.slots))
            self.loaded[uid] = p
            return p

    def load_all(self):
        """Everyone's scheduled sync runs whether or not they're connected."""
        for row in self.accounts.people():
            if not row["disabled"] and self.allowed(row["uid"]):
                try:
                    self.person(row["uid"])
                except Exception:           # one broken folder mustn't keep the rest out
                    log.exception("loading %s", row["uid"])

    def unload(self, uid: str):
        with self.lock:
            p = self.loaded.pop(uid, None)
        if p:
            p.stop()

    def remove(self, uid: str):
        folder = self.folder(uid)
        self.accounts.remove(uid)
        self.unload(uid)
        shutil.rmtree(folder, ignore_errors=True)

    def used_bytes(self, uid: str) -> int:
        total = 0
        for root, _, files in os.walk(self.folder(uid)):
            for f in files:
                try:
                    total += os.path.getsize(os.path.join(root, f))
                except OSError:
                    pass
        return total

    def for_device(self, user: str) -> Person | None:
        """k-<uid>-<random>: the Kindle's user name says whose library it wants."""
        m = re.fullmatch(r"k-([0-9a-f]{12})-[0-9a-f]{8}", user or "")
        if not m:
            return self.own                 # connected at home; its own password is still checked
        row = self.accounts.person(m.group(1))
        return self.person(row["uid"]) if row and not row["disabled"] and self.allowed(row["uid"]) else None

    # ---- connecting a Kindle: it shows a code, its owner approves it in a browser ----

    def link_start(self, device: str, ip: str) -> dict:
        now = time.time()
        with self.lock:
            self.links = {t: l for t, l in self.links.items()
                          if now - l.started < LINK_SECONDS and not (l.sent and now - l.sent > 60)}
            if not self.link_starts.hit(ip) or len(self.links) >= LINK_MAX:
                raise ApiError(41, "Too many tries. Wait a few minutes.", 429)
            taken = {l.code for l in self.links.values()}
            code = ""
            while not code or code in taken:
                code = "".join(secrets.choice(LINK_LETTERS) for _ in range(8))
            token = secrets.token_urlsafe(24)
            self.links[token] = Link(code, " ".join(device.split())[:60] or "A Kindle", now)
        shown = f"{code[:4]}-{code[4:]}"
        return {"code": shown, "poll": token, "expires": LINK_SECONDS, "interval": 3, "name": self.name,
                "page": f"{self.public_url}/link", "open": f"{self.public_url}/link?code={shown}"}

    def link_poll(self, token: str) -> dict:
        with self.lock:
            l = self.links.get(token or "")
            now = time.time()
            if not l or now - l.started >= LINK_SECONDS:
                return {"state": "expired"}
            if l.state == "ok":
                l.sent = l.sent or now      # good for another minute, in case this answer gets lost
                return {"state": "ok", **l.reply}
            return {"state": l.state}

    def link_find(self, uid: str, code: str) -> Link | None:
        """The Kindle waiting under this code. Wrong guesses count against the person."""
        code = re.sub(r"[^A-Z]", "", code.upper())
        if self.link_tries.full(uid):
            return None
        with self.lock:
            for l in self.links.values():
                if l.code == code and l.state == "waiting" and time.time() - l.started < LINK_SECONDS:
                    return l
        self.link_tries.hit(uid)
        return None

    def link_answer(self, uid: str, code: str, allow: bool) -> str | None:
        """Approves or refuses; returns the Kindle's name, or None when the code isn't waiting."""
        person = self.person(uid)
        with self.lock:
            l = self.link_find(uid, code)
            if not l:
                return None
            if not allow:
                l.state = "denied"
                return l.device
            user = f"k-{uid}-{secrets.token_hex(4)}"
            pw = secrets.token_urlsafe(24)
            person.store.add_device(user, pw, l.device)
            l.reply = {"user": user, "password": pw, "name": self.name}
            l.state = "ok"
        log.info("linked %s for %s", l.device, uid)
        return l.device


class FrontDoor:
    """Switches the way in from the internet on and off while the helper runs."""

    def __init__(self, hub: Hub, port: int = 4640, bind: str = "127.0.0.1", trust=()):
        self.hub, self.port, self.bind, self.trust = hub, port, bind, tuple(trust)
        self.server = None

    @property
    def on(self) -> bool:
        return self.server is not None

    def start(self):
        from .portal import serve_hosted
        self.stop()
        self.hub.load_all()
        self.server = serve_hosted(self.hub, self.port, self.bind, self.trust)
        log.info("open at %s, waiting for the proxy on %s:%d", self.hub.public_url, self.bind, self.port)

    def stop(self):
        if self.server:
            self.server.shutdown()
            self.server.server_close()
            self.server = None

    def turn_on(self, url: str, password: str = ""):
        """From the settings page. Raises ValueError or AccountError with a sentence to show."""
        url = check_public_url(url)
        if password or not self.hub.accounts.person(self.hub.conf["owner"]):
            self.hub.set_owner(password)
        self.hub.configure(public_url=url)
        self.start()

    def turn_off(self):
        self.stop()
        self.hub.configure(public_url="")
