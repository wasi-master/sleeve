"""Where the helper keeps its files, and its settings."""
from __future__ import annotations

import copy
import json
import os
import platform
import secrets
import socket
import threading
from pathlib import Path

VERSION = "0.3.0"
DEFAULT_PORT = 4540
DISCOVERY_PORT = 4541


def home_dir() -> Path:
    env = os.environ.get("SLEEVE_HELPER_HOME")
    if env:
        return Path(env)
    system = platform.system()
    if system == "Darwin":
        return Path.home() / "Library" / "Application Support" / "Sleeve Helper"
    if system == "Windows":
        return Path(os.environ.get("APPDATA", Path.home())) / "Sleeve Helper"
    return Path(os.environ.get("XDG_DATA_HOME", Path.home() / ".local" / "share")) / "sleeve-helper"


def default_music_dir() -> Path:
    return Path.home() / "Music" / "Sleeve"


DEFAULTS = {
    "name": "",                     # shown on the Kindle; empty means the computer's name
    "port": DEFAULT_PORT,
    "music_dir": "",                # empty means default_music_dir()
    # keep every library song downloaded in music_dir (not on the Kindle itself: too slow, too much battery)
    "mirror": os.environ.get("SLEEVE_HELPER_LOCAL") != "1",
    "remove_unliked": True,         # delete the mirrored file when a song leaves every library list
    "sponsorblock": True,           # cut the non-music parts of music videos
    "sponsorblock_categories": ["music_offtopic"],
    "online_search": True,          # search also returns songs that aren't in your library
    "sync_hours": 6,                # 0 turns scheduled sync off
    "suggestions": True,            # YouTube Music home feed and radios as playlists
    "pause_between_downloads": 4,   # seconds, so YouTube doesn't slow us down
    "youtube_all": False,           # with YouTube Music on, plain YouTube adds non-music likes and playlists too
    "cookies_for_downloads": os.environ.get("SLEEVE_HELPER_LOCAL") == "1", # use the browser login for downloads too (age-restricted songs)
    "sources": {
        "ytmusic": {"enabled": False, "browser": "", "headers": ""},
        "youtube": {"enabled": False, "browser": ""},
        "spotify": {"enabled": False, "client_id": "", "token": {}, "export_file": ""},
        "soundcloud": {"enabled": False, "user_url": "", "oauth_token": ""},
        "deezer": {"enabled": False, "user_id": ""},
        "qobuz": {"enabled": False, "token": "", "app_id": ""},
        "tidal": {"enabled": False, "token": {}},
    },
}


def _merge(base: dict, over: dict) -> dict:
    out = dict(base)
    for k, v in over.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = _merge(out[k], v)
        else:
            out[k] = v
    return out


class Settings:
    """settings.json, read once and written on every change."""

    away_url = ""                   # https:// address it also answers on (hub.FrontDoor)

    def __init__(self, home: Path, host=None):
        self.home = home
        self.host = host            # hub.HostInfo for somebody invited to another person's helper
        self.path = home / "settings.json"
        self.lock = threading.RLock()
        data = {}
        if self.path.exists():
            try:
                data = json.loads(self.path.read_text("utf-8"))
            except (OSError, ValueError):
                data = {}
        self.data = _merge(copy.deepcopy(DEFAULTS), data)   # sources change in place; a shared default would mix people up
        if not self.data.get("pair_code"):
            self.data["pair_code"] = new_pair_code()
        if not self.data.get("id"):
            self.data["id"] = secrets.token_hex(8)   # how a Kindle knows this helper when its address changes
        if host:   # the server's disk and browsers aren't this person's to use
            self.data.update(mirror=False, music_dir="", name="", cookies_for_downloads=True)
        self.save()

    def __getitem__(self, key):
        with self.lock:
            return self.data[key]

    def get(self, key, default=None):
        with self.lock:
            return self.data.get(key, default)

    def source(self, key: str) -> dict:
        with self.lock:
            return self.data["sources"][key]

    def update(self, **changes):
        with self.lock:
            self.data = _merge(self.data, changes)
            self.save()

    def update_source(self, key: str, **changes):
        with self.lock:
            # in place, so each source keeps seeing its own settings; a value given replaces
            # the old one whole (an empty token signs out)
            self.data["sources"].setdefault(key, {}).update(changes)
            self.save()

    def save(self):
        with self.lock:
            self.home.mkdir(parents=True, exist_ok=True)
            tmp = self.path.with_suffix(".tmp")
            tmp.write_text(json.dumps(self.data, indent=2), "utf-8")
            try:
                os.chmod(tmp, 0o600)   # holds sign-in tokens
            except OSError:
                pass
            os.replace(tmp, self.path)

    @property
    def display_name(self) -> str:
        return self.host.name if self.host else self.get("name") or friendly_host()

    @property
    def music_dir(self) -> Path:
        if self.host:
            return self.home / "cache"
        return Path(self.get("music_dir") or default_music_dir()).expanduser()


def new_pair_code() -> str:
    return f"{secrets.randbelow(1_000_000):06d}"


def friendly_host() -> str:
    name = socket.gethostname().split(".")[0]
    return name.replace("-", " ") or "Sleeve Helper"


def lan_addresses() -> list[str]:
    """This computer's addresses on the local network, best guess first."""
    out = []
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("10.255.255.255", 1))   # no packet is sent
        out.append(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip not in out and not ip.startswith("127."):
                out.append(ip)
    except OSError:
        pass
    return out or ["127.0.0.1"]


def ytdlp_extra() -> dict:
    """yt-dlp options this machine needs. On the Kindle there is no Deno:
    SLEEVE_HELPER_JS="quickjs:/path/to/qjs" points yt-dlp at QuickJS."""
    js = os.environ.get("SLEEVE_HELPER_JS", "")
    if not js:
        return {}
    name, _, path = js.partition(":")
    return {"js_runtimes": {name.lower(): {"path": path} if path else {}}}
