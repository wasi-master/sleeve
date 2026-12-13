"""Deezer, Qobuz and Tidal: favourites and playlists.

None of them gives apps audio, so every song is found on YouTube Music when
it's first needed, the same as Spotify (jobs.py, match.py).

- Deezer: its public API and your profile link. Favourites and public
  playlists only, so a private profile shows nothing.
- Qobuz: its web API, signed in with the token from play.qobuz.com (or an
  email and password, sent only to Qobuz). The app id comes from Qobuz's own
  web player, the way streamrip finds it.
- Tidal: tidalapi, signed in on any device at link.tidal.com, so it works
  for the helper on a Kindle too.
"""
from __future__ import annotations

import hashlib
import logging
import re
import threading
import time
from urllib.parse import urlsplit

from ..store import Track
from .base import RemoteList, Source, SourceError

log = logging.getLogger("sleeve.others")


def plain_track(prefix: str, ext_id, title: str, artist: str, album: str = "", duration: float = 0,
                cover: str = "", year=0, track_no=0, disc_no=0, source: str = "") -> Track | None:
    if not title or not ext_id:
        return None
    y = str(year or "")[:4]
    return Track(id=f"{prefix}_{ext_id}", source=source, title=title, artist=artist or "", album=album or title,
                 album_artist=(artist or "").split(",")[0].strip(), year=int(y) if y.isdigit() else 0,
                 track_no=track_no or 0, disc_no=disc_no or 0, duration=float(duration or 0), cover_url=cover or "",
                 audio_url="", match_score=0)


def _get(url: str, params=None, headers=None) -> dict:
    import requests
    for attempt in range(4):
        r = requests.get(url, params=params, headers=headers, timeout=30)
        if r.status_code == 429:
            time.sleep(2 + attempt * 3)
            continue
        return r
    return r


# ---------------------------------------------------------------- Deezer

def deezer_user_id(text: str) -> str:
    text = (text or "").strip()
    if text.isdigit():
        return text
    m = re.search(r"deezer\.com/(?:[a-z]{2}/)?profile/(\d+)", text)
    if m:
        return m.group(1)
    link = urlsplit(text if "://" in text else "https://" + text)
    if link.hostname in ("deezer.page.link", "link.deezer.com"):   # share links redirect to the profile
        import requests
        try:
            final = requests.get(f"https://{link.hostname}{link.path}", timeout=15, allow_redirects=True).url
        except Exception as e:
            raise SourceError(f"Couldn't open that Deezer link: {e}") from e
        m = re.search(r"profile/(\d+)", final)
        if m:
            return m.group(1)
    raise SourceError("That isn't a Deezer profile link (deezer.com/profile/123456789)")


class Deezer(Source):
    key = "deezer"
    name = "Deezer"
    API = "https://api.deezer.com"

    def __init__(self, cfg: dict):
        self.cfg = cfg

    def connected(self) -> bool:
        return bool(self.cfg.get("user_id"))

    def _pages(self, path: str):
        url, params = self.API + path, {"limit": 100}
        while url:
            r = _get(url, params)
            d = r.json() if r.ok else {}
            if "error" in d:
                msg = (d["error"] or {}).get("message", "")
                raise SourceError(f"Deezer: {msg or 'refused'}. Is your profile public?")
            yield from d.get("data") or []
            url, params = d.get("next"), None

    def check(self) -> str:
        r = _get(f"{self.API}/user/{self.cfg['user_id']}")
        d = r.json() if r.ok else {}
        if "error" in d or not d.get("name"):
            raise SourceError("Deezer doesn't know that profile")
        return d["name"]

    def library(self) -> list[RemoteList]:
        uid = self.cfg["user_id"]
        out = [RemoteList("fav", "Favourites on Deezer", "liked",
                          [t for t in map(deezer_track, self._pages(f"/user/{uid}/tracks")) if t])]
        for pl in self._pages(f"/user/{uid}/playlists"):
            if pl.get("is_loved_track"):
                continue   # the same as the favourites above
            tracks = [t for t in map(deezer_track, self._pages(f"/playlist/{pl['id']}/tracks")) if t]
            out.append(RemoteList(str(pl["id"]), pl.get("title") or "Playlist", "playlist", tracks,
                                  cover_url=pl.get("picture_xl") or pl.get("picture_big") or ""))
        return out


def deezer_track(t: dict) -> Track | None:
    if t.get("type", "track") != "track":
        return None
    al = t.get("album") or {}
    return plain_track("dz", t.get("id"), t.get("title_short") or t.get("title", ""), (t.get("artist") or {}).get("name", ""),
                       al.get("title", ""), t.get("duration", 0), al.get("cover_xl") or al.get("cover_big") or "",
                       source="deezer")


# ---------------------------------------------------------------- Qobuz

_APP = {}


def qobuz_app_id(cached: str = "") -> str:
    """Qobuz's web player carries the app id its API wants. Its script is about 8 MB
    and slow to send, so read only until the id turns up, and keep it."""
    if cached:
        _APP.setdefault("id", cached)
    if _APP.get("id"):
        return _APP["id"]
    import requests
    found = None
    try:
        page = requests.get("https://play.qobuz.com/login", timeout=20).text
        m = re.search(r'<script src="(/resources/[^"]+/bundle\.js)"', page)
        if m:
            with requests.get("https://play.qobuz.com" + m.group(1), timeout=30, stream=True) as r:
                tail = ""
                for chunk in r.iter_content(1 << 16, decode_unicode=False):
                    text = tail + chunk.decode("utf-8", "replace")
                    found = re.search(r'production:\{api:\{appId:"(\d{9})"', text) or re.search(r'appId:"(\d{9})"', text)
                    if found:
                        break
                    tail = text[-200:]
    except Exception as e:
        raise SourceError(f"Couldn't reach Qobuz: {e}") from e
    if not found:
        raise SourceError("Qobuz changed its sign-in. Update the helper.")
    _APP["id"] = found.group(1)
    return _APP["id"]


class Qobuz(Source):
    key = "qobuz"
    name = "Qobuz"
    API = "https://www.qobuz.com/api.json/0.2"

    def __init__(self, cfg: dict, save=None):
        self.cfg = cfg
        self.save = save or (lambda **kw: None)

    def connected(self) -> bool:
        return bool(self.cfg.get("token"))

    def app_id(self) -> str:
        aid = qobuz_app_id(self.cfg.get("app_id", ""))
        if aid != self.cfg.get("app_id"):
            self.cfg["app_id"] = aid
            self.save(app_id=aid)
        return aid

    def _call(self, path: str, **params) -> dict:
        h = {"X-App-Id": self.app_id(), "X-User-Auth-Token": self.cfg.get("token", "")}
        r = _get(f"{self.API}/{path}", params, h)
        if r.status_code in (401, 403):
            raise SourceError("Qobuz signed you out. Sign in again.")
        if not r.ok:
            raise SourceError(f"Qobuz answered {r.status_code}")
        return r.json()

    def sign_in(self, email: str, password: str) -> str:
        r = _get(f"{self.API}/user/login", {"email": email, "password": hashlib.md5(password.encode()).hexdigest(),
                                             "app_id": self.app_id()})
        d = r.json() if r.ok else {}
        if not d.get("user_auth_token"):
            raise SourceError("Qobuz didn't accept that email and password")
        self.cfg.update(token=d["user_auth_token"], enabled=True)
        self.save(token=d["user_auth_token"], enabled=True)
        return (d.get("user") or {}).get("display_name") or email

    def check(self) -> str:
        d = self._call("user/get")
        return d.get("display_name") or d.get("login") or "your account"

    def _all(self, path: str, key: str, **params):
        offset = 0
        while True:
            d = self._call(path, limit=500, offset=offset, **params)
            box = d.get(key) or {}
            items = box.get("items") or []
            yield from items
            offset += len(items)
            if not items or offset >= box.get("total", 0):
                return

    def library(self) -> list[RemoteList]:
        out = [RemoteList("fav", "Favourites on Qobuz", "liked",
                          [t for t in map(qobuz_track, self._all("favorite/getUserFavorites", "tracks", type="tracks")) if t])]
        for pl in self._all("playlist/getUserPlaylists", "playlists"):
            tracks = [t for t in map(qobuz_track, self._all("playlist/get", "tracks", playlist_id=pl["id"], extra="tracks")) if t]
            imgs = pl.get("images300") or pl.get("images") or []
            out.append(RemoteList(str(pl["id"]), pl.get("name") or "Playlist", "playlist", tracks,
                                  cover_url=imgs[0] if imgs else ""))
        return out


def qobuz_track(t: dict) -> Track | None:
    al = t.get("album") or {}
    artist = (t.get("performer") or {}).get("name") or (al.get("artist") or {}).get("name", "")
    title = t.get("title", "")
    if t.get("version"):
        title = f"{title} ({t['version']})"
    img = al.get("image") or {}
    return plain_track("qb", t.get("id"), title, artist, al.get("title", ""), t.get("duration", 0),
                       img.get("large") or img.get("small") or "", al.get("release_date_original", ""),
                       t.get("track_number"), t.get("media_number"), source="qobuz")


# ---------------------------------------------------------------- Tidal

class Tidal(Source):
    key = "tidal"
    name = "Tidal"

    def __init__(self, cfg: dict, save=None):
        self.cfg = cfg
        self.save = save or (lambda **kw: None)
        self._session = None
        self.pending = None          # (link, expires_at) while a sign-in waits on the person
        self.lock = threading.Lock()

    def connected(self) -> bool:
        return bool((self.cfg.get("token") or {}).get("access_token"))

    def session(self):
        import tidalapi
        with self.lock:
            if self._session:
                return self._session
            tok = self.cfg.get("token") or {}
            s = tidalapi.Session()
            try:
                ok = s.load_oauth_session(tok.get("token_type", "Bearer"), tok.get("access_token", ""),
                                          tok.get("refresh_token"), tok.get("expiry_time"))
            except Exception as e:
                raise SourceError(f"Tidal: {e}") from e
            if not ok or not s.check_login():
                raise SourceError("Tidal signed you out. Sign in again.")
            self._keep(s)
            self._session = s
            return s

    def _keep(self, s):
        tok = {"token_type": s.token_type, "access_token": s.access_token, "refresh_token": s.refresh_token,
               "expiry_time": s.expiry_time.isoformat() if s.expiry_time else None}
        if tok != self.cfg.get("token"):
            self.cfg["token"] = tok
            self.save(token=tok, enabled=True)

    def start_sign_in(self) -> str:
        """Starts a device sign-in and returns the link to open; it completes in the background."""
        import tidalapi
        s = tidalapi.Session()
        login, future = s.login_oauth()
        link = login.verification_uri_complete
        if not link.startswith("http"):
            link = "https://" + link
        self.pending = (link, time.time() + (login.expires_in or 300))

        def wait():
            try:
                future.result()
                if s.check_login():
                    self.cfg["enabled"] = True
                    self._keep(s)
                    with self.lock:
                        self._session = s
                    if getattr(self, "on_signed_in", None):
                        self.on_signed_in()
            except Exception as e:
                log.warning("tidal sign-in: %s", e)
            finally:
                self.pending = None
        threading.Thread(target=wait, daemon=True, name="tidal-login").start()
        return link

    def reset(self):
        with self.lock:
            self._session = None

    def library(self) -> list[RemoteList]:
        s = self.session()
        fav = s.user.favorites
        liked, offset = [], 0
        while True:
            page = fav.tracks(limit=100, offset=offset)
            liked += page
            offset += len(page)
            if len(page) < 100:
                break
        out = [RemoteList("fav", "Favourites on Tidal", "liked", [t for t in map(tidal_track, liked) if t])]
        for pl in s.user.playlist_and_favorite_playlists():
            try:
                items = pl.tracks()
            except Exception as e:
                log.warning("tidal playlist %s: %s", getattr(pl, "name", "?"), e)
                continue
            cover = ""
            try:
                cover = pl.image(640) if getattr(pl, "square_picture", None) or getattr(pl, "picture", None) else ""
            except Exception:
                pass
            out.append(RemoteList(str(pl.id), pl.name or "Playlist", "playlist",
                                  [t for t in map(tidal_track, items) if t], cover_url=cover))
        self._keep(s)
        return out


def tidal_track(t) -> Track | None:
    try:
        al = t.album
        cover = ""
        try:
            cover = al.image(640) if al and getattr(al, "cover", None) else ""
        except Exception:
            pass
        artists = ", ".join(a.name for a in (t.artists or []) if getattr(a, "name", None)) or (t.artist.name if t.artist else "")
        title = t.name + (f" ({t.version})" if getattr(t, "version", None) else "")
        return plain_track("td", t.id, title, artists, al.name if al else "", t.duration or 0, cover,
                           getattr(al, "year", 0) if al else 0, t.track_num, t.volume_num, source="tidal")
    except Exception as e:
        log.debug("tidal track: %s", e)
        return None
