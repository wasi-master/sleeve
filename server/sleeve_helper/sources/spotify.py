"""Spotify: liked songs and your own playlists.

Spotify gives no audio to apps, so each song is matched on YouTube Music
when it's first needed (see match.py). Two ways in:

1. Your own Spotify app (the Web API). Since February 2026 the app's owner
   needs Premium and your account must be on the app's user list; while
   Premium lapses, sync pauses and the last copy stays. Contents come back
   only for playlists you own or collaborate on.
2. A Spotify data export (Account → Privacy → Download your data). Free, no
   Premium, but Spotify takes a few days to send it. The helper reads
   YourLibrary.json and Playlist*.json from the folder or zip.
"""
from __future__ import annotations

import base64
import hashlib
import json
import logging
import re
import secrets
import time
import zipfile
from pathlib import Path
from urllib.parse import urlencode

from ..store import Track
from .base import RemoteList, Source, SourceError

log = logging.getLogger("sleeve.spotify")

API = "https://api.spotify.com/v1"
AUTH = "https://accounts.spotify.com/authorize"
TOKEN = "https://accounts.spotify.com/api/token"
SCOPES = "user-library-read playlist-read-private playlist-read-collaborative"


def track_id(spotify_id: str) -> str:
    return "sp_" + spotify_id


class Spotify(Source):
    key = "spotify"
    name = "Spotify"

    def __init__(self, cfg: dict, save=None):
        self.cfg = cfg
        self.save = save or (lambda **kw: None)   # writes token changes back to settings
        self._verifier = ""

    def connected(self) -> bool:
        return bool((self.cfg.get("client_id") and (self.cfg.get("token") or {}).get("refresh_token"))
                    or self.cfg.get("export_file"))

    # ---- signing in (authorization code with PKCE: no client secret needed) ----

    def auth_url(self, client_id: str, redirect_uri: str) -> str:
        self._verifier = secrets.token_urlsafe(64)[:100]
        challenge = base64.urlsafe_b64encode(hashlib.sha256(self._verifier.encode()).digest()).rstrip(b"=").decode()
        self._pending = (client_id, redirect_uri)
        self._state = secrets.token_urlsafe(16)
        return AUTH + "?" + urlencode({"client_id": client_id, "response_type": "code", "redirect_uri": redirect_uri,
                                       "code_challenge_method": "S256", "code_challenge": challenge,
                                       "scope": SCOPES, "state": self._state})

    def finish_auth(self, code: str, state: str = "") -> str:
        import requests
        client_id, redirect_uri = getattr(self, "_pending", ("", ""))
        if not client_id or not self._verifier:
            raise SourceError("Start the Spotify sign-in again from the settings page")
        if not secrets.compare_digest(state.encode(), self._state.encode()):   # not the sign-in started here
            raise SourceError("That Spotify sign-in wasn't started here. Start it again from the settings page.")
        r = requests.post(TOKEN, data={"grant_type": "authorization_code", "code": code, "redirect_uri": redirect_uri,
                                       "client_id": client_id, "code_verifier": self._verifier}, timeout=20)
        if r.status_code != 200:
            raise SourceError(f"Spotify didn't accept the sign-in: {r.text[:200]}")
        tok = r.json()
        tok["expires_at"] = time.time() + tok.get("expires_in", 3600) - 60
        self.cfg.update(client_id=client_id, token=tok, enabled=True)
        self.save(client_id=client_id, token=tok, enabled=True)
        return self.me()

    def _token(self) -> str:
        import requests
        tok = self.cfg.get("token") or {}
        if tok.get("access_token") and tok.get("expires_at", 0) > time.time():
            return tok["access_token"]
        r = requests.post(TOKEN, data={"grant_type": "refresh_token", "refresh_token": tok.get("refresh_token", ""),
                                       "client_id": self.cfg.get("client_id", "")}, timeout=20)
        if r.status_code != 200:
            raise SourceError("Spotify signed you out. Sign in again.")
        new = r.json()
        tok = {**tok, **new, "expires_at": time.time() + new.get("expires_in", 3600) - 60}
        self.cfg["token"] = tok
        self.save(token=tok)
        return tok["access_token"]

    def _get(self, path: str, **params) -> dict:
        import requests
        url = path if path.startswith("http") else API + path
        for attempt in range(4):
            r = requests.get(url, params=params or None, headers={"Authorization": "Bearer " + self._token()}, timeout=30)
            if r.status_code == 429:
                time.sleep(min(30, int(r.headers.get("Retry-After", "2")) + 1))
                continue
            if r.status_code == 403:
                raise SourceError("Spotify refused: your Spotify app needs its owner on Premium, "
                                  "and your account on its user list (Spotify's developer dashboard → User Management).")
            if r.status_code == 401:
                raise SourceError("Spotify signed you out. Sign in again.")
            r.raise_for_status()
            return r.json()
        raise SourceError("Spotify is limiting requests. Trying again later.")

    def _pages(self, path: str, **params):
        page = self._get(path, **params)
        while page:
            yield from page.get("items") or []
            page = self._get(page["next"]) if page.get("next") else None

    def me(self) -> str:
        d = self._get("/me")
        return d.get("display_name") or d.get("id") or "your account"

    # ---- reading the library ----

    def library(self) -> list[RemoteList]:
        token_ok = self.cfg.get("client_id") and (self.cfg.get("token") or {}).get("refresh_token")
        if token_ok:
            return self._api_library()
        if self.cfg.get("export_file"):
            return self._export_library(Path(self.cfg["export_file"]))
        return []

    def _api_library(self) -> list[RemoteList]:
        liked = [t for t in (api_track(i.get("track") or i.get("item")) for i in self._pages("/me/tracks", limit=50)) if t]
        out = [RemoteList("liked", "Liked on Spotify", "liked", liked)]
        me = self._get("/me").get("id")
        for pl in self._pages("/me/playlists", limit=50):
            if not pl or (pl.get("owner") or {}).get("id") != me and not pl.get("collaborative"):
                continue   # Spotify no longer gives apps the contents of other people's playlists
            items = [api_track(i.get("item") or i.get("track")) for i in self._pages(f"/playlists/{pl['id']}/items", limit=50)]
            imgs = pl.get("images") or []
            out.append(RemoteList(pl["id"], pl.get("name") or "Playlist", "playlist", [t for t in items if t],
                                  cover_url=imgs[0]["url"] if imgs else ""))
        return out

    def _export_library(self, path: Path) -> list[RemoteList]:
        files = read_export(path)
        lib = files.get("YourLibrary.json") or {}
        liked = [t for t in (export_track(x.get("artist"), x.get("track"), x.get("album"), x.get("uri"))
                             for x in lib.get("tracks") or []) if t]
        out = [RemoteList("liked", "Liked on Spotify", "liked", liked)]
        for name, data in sorted(files.items()):
            if not name.startswith("Playlist"):
                continue
            for pl in data.get("playlists") or []:
                tracks = []
                for it in pl.get("items") or []:
                    tr = it.get("track") or {}
                    t = export_track(tr.get("artistName"), tr.get("trackName"), tr.get("albumName"), tr.get("trackUri"))
                    if t:
                        tracks.append(t)
                pid = "x_" + hashlib.sha1(pl.get("name", "").encode()).hexdigest()[:10]
                out.append(RemoteList(pid, pl.get("name") or "Playlist", "playlist", tracks))
        return out


def api_track(t: dict | None) -> Track | None:
    if not t or t.get("type", "track") != "track" or not t.get("id") or t.get("is_local"):
        return None
    album = t.get("album") or {}
    artists = [a.get("name", "") for a in t.get("artists") or [] if a.get("name")]
    imgs = album.get("images") or []
    year = (album.get("release_date") or "")[:4]
    return Track(id=track_id(t["id"]), source="spotify", title=t.get("name", ""), artist=", ".join(artists),
                 album=album.get("name", "") or t.get("name", ""), album_artist=artists[0] if artists else "",
                 year=int(year) if year.isdigit() else 0, track_no=t.get("track_number") or 0,
                 disc_no=t.get("disc_number") or 0, duration=(t.get("duration_ms") or 0) / 1000,
                 cover_url=imgs[0]["url"] if imgs else "", audio_url="", match_score=0)


def export_track(artist, title, album, uri) -> Track | None:
    if not title:
        return None
    sid = str(uri or "").rsplit(":", 1)[-1]
    if not re.fullmatch(r"[0-9A-Za-z]{1,40}", sid):   # ids end up in file names, and this file could say anything
        sid = hashlib.sha1(f"{artist}|{title}".encode()).hexdigest()[:22]
    return Track(id=track_id(sid), source="spotify", title=title, artist=artist or "", album=album or title,
                 album_artist=(artist or "").split(",")[0], audio_url="", match_score=0)


def read_export(path: Path) -> dict:
    """The JSON files of a Spotify data export, from its zip or unpacked folder."""
    out = {}
    try:
        if path.is_dir():
            for f in path.rglob("*.json"):
                if f.name == "YourLibrary.json" or f.name.startswith("Playlist"):
                    out[f.name] = json.loads(f.read_text(encoding="utf-8"))
        elif zipfile.is_zipfile(path):
            with zipfile.ZipFile(path) as z:
                for n in z.namelist():
                    base = n.rsplit("/", 1)[-1]
                    if base == "YourLibrary.json" or (base.startswith("Playlist") and base.endswith(".json")):
                        out[base] = json.loads(z.read(n).decode("utf-8"))
        elif path.suffix == ".json":
            out[path.name] = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, zipfile.BadZipFile) as e:
        raise SourceError(f"Couldn't read the Spotify export: {e}") from e
    if not out:
        raise SourceError("No YourLibrary.json or playlists in that file")
    return out
