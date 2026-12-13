"""YouTube Music (through ytmusicapi) and plain YouTube (through yt-dlp).

Both sign in with the browser the person already uses: the helper reads that
browser's YouTube cookies, the way yt-dlp's --cookies-from-browser does. For
YouTube Music, pasted request headers work too. Where no browser runs (the
helper on the Kindle), a cookies.txt file pasted on the settings page works
for both."""
from __future__ import annotations

import json
import logging
import threading
from pathlib import Path

from ..config import home_dir, ytdlp_extra
from ..store import Track
from .base import RemoteList, Source, SourceError, big_thumb, seconds, split_video_title

log = logging.getLogger("sleeve.youtube")

BROWSERS = ["chrome", "firefox", "safari", "edge", "brave", "chromium", "opera", "vivaldi"]


def browser_cookie_header(browser: str, domain: str = "youtube.com") -> str:
    from yt_dlp.cookies import extract_cookies_from_browser
    try:
        jar = extract_cookies_from_browser(browser)
    except Exception as e:  # keychain refused, browser not installed, profile locked
        raise SourceError(f"Couldn't read {browser.title()}'s cookies: {e}") from e
    pairs = {}
    for c in jar:
        if c.domain.lstrip(".").endswith(domain):
            pairs[c.name] = c.value
    if "__Secure-3PAPISID" not in pairs and "SAPISID" not in pairs:
        raise SourceError(f"Not signed in to YouTube in {browser.title()}")
    pairs.setdefault("__Secure-3PAPISID", pairs.get("SAPISID", ""))
    return "; ".join(f"{k}={v}" for k, v in pairs.items())


def cookie_file(home=None):
    """A cookies.txt given on the settings page (the way to sign in where no
    browser runs, such as the Kindle), or None. home: that person's folder."""
    p = Path(home or home_dir()) / "cookies.txt"
    return p if p.is_file() else None


def file_cookie_header(path) -> str:
    from http.cookiejar import MozillaCookieJar
    jar = MozillaCookieJar()
    try:
        jar.load(str(path), ignore_discard=True, ignore_expires=True)
    except Exception as e:
        raise SourceError(f"That cookies file couldn't be read: {e}") from e
    pairs = {c.name: c.value for c in jar if c.domain.lstrip(".").endswith("youtube.com")}
    if "__Secure-3PAPISID" not in pairs and "SAPISID" not in pairs:
        raise SourceError("No YouTube sign-in in that file. Export it while signed in.")
    pairs.setdefault("__Secure-3PAPISID", pairs.get("SAPISID", ""))
    return "; ".join(f"{k}={v}" for k, v in pairs.items())


def track_id(video_id: str) -> str:
    return "yt_" + video_id


def _artists(item) -> tuple[str, str]:
    names = [a.get("name", "") for a in (item.get("artists") or []) if a.get("name")]
    if not names and item.get("author"):
        names = [item["author"]] if isinstance(item["author"], str) else [a.get("name", "") for a in item["author"]]
    return ", ".join(names), names[0] if names else ""


def ytm_track(item: dict, source: str = "ytmusic") -> Track | None:
    vid = item.get("videoId")
    if not vid or item.get("isAvailable") is False:
        return None
    artist, first = _artists(item)
    title = item.get("title") or ""
    album = (item.get("album") or {}).get("name") or ""
    if item.get("videoType") in ("MUSIC_VIDEO_TYPE_UGC", "MUSIC_VIDEO_TYPE_OMV") and not album:
        # a music video: tidy the title, and let it stand as its own single
        a2, t2 = split_video_title(title, first)
        if not artist:
            artist, first = a2, a2
        if a2.lower() == first.lower():
            title = t2
    thumbs = item.get("thumbnails") or item.get("thumbnail") or []
    cover = big_thumb(thumbs[-1]["url"]) if thumbs else ""
    year = item.get("year")
    return Track(
        id=track_id(vid), source=source, title=title, artist=artist, album=album or title,
        album_artist=first, year=int(year) if str(year or "").isdigit() else 0,
        duration=seconds(item.get("duration_seconds") or item.get("duration") or item.get("length")),
        cover_url=cover, audio_url=f"https://music.youtube.com/watch?v={vid}",
    )


class YouTubeMusic(Source):
    key = "ytmusic"
    name = "YouTube Music"

    def __init__(self, cfg: dict, home=None):
        self.cfg = cfg
        self.home = home
        self._api = None
        self._anon = None
        self.lock = threading.Lock()

    def connected(self) -> bool:
        return bool(self.cfg.get("browser") or self.cfg.get("headers") or cookie_file(self.home))

    def _headers(self) -> dict:
        from ytmusicapi.auth.browser import setup_browser
        from ytmusicapi.helpers import initialize_headers
        if self.cfg.get("headers"):
            try:
                return json.loads(setup_browser(headers_raw=self.cfg["headers"]))
            except Exception as e:
                raise SourceError(f"Those YouTube Music headers didn't work: {e}") from e
        h = initialize_headers()
        cookie = browser_cookie_header(self.cfg["browser"]) if self.cfg.get("browser") else file_cookie_header(cookie_file(self.home))
        h.update({"cookie": cookie, "x-goog-authuser": "0",
                  "authorization": "SAPISIDHASH 0"})   # ytmusicapi works the real value out per request
        return h

    def api(self):
        from ytmusicapi import YTMusic
        with self.lock:
            if not self.connected():
                if not self._anon:
                    self._anon = YTMusic()
                return self._anon
            if not self._api:
                self._api = YTMusic(auth=self._headers())
            return self._api

    def reset(self):
        with self.lock:
            self._api = None

    def check(self) -> str:
        """Signs in and says whose account it is."""
        info = self.api().get_account_info()
        return info.get("accountName") or "your account"

    def library(self) -> list[RemoteList]:
        if not self.connected():
            return []
        yt = self.api()
        out = []
        try:
            liked = yt.get_liked_songs(limit=10000)
        except Exception as e:
            raise SourceError(f"YouTube Music didn't hand over your liked songs: {e}") from e
        out.append(RemoteList("LM", "Liked on YouTube Music", "liked",
                              [t for t in map(ytm_track, liked.get("tracks", [])) if t]))
        for pl in yt.get_library_playlists(limit=None):
            pid = pl.get("playlistId")
            if not pid or pid in ("LM", "SE"):
                continue
            try:
                full = yt.get_playlist(pid, limit=None)
            except Exception as e:
                log.warning("playlist %s: %s", pl.get("title"), e)
                continue
            thumbs = pl.get("thumbnails") or []
            out.append(RemoteList(pid, pl.get("title") or "Playlist", "playlist",
                                  [t for t in map(ytm_track, full.get("tracks", [])) if t],
                                  big_thumb(thumbs[-1]["url"]) if thumbs else ""))
        return out

    def suggestions(self) -> list[RemoteList]:
        yt = self.api()
        out = []
        for row in yt.get_home(limit=8):
            title = row.get("title") or ""
            songs = [t for t in map(ytm_track, row.get("contents") or []) if t]
            if len(songs) >= 5:
                out.append(RemoteList("home_" + title, title, "suggestion", songs))
                continue
            # rows of mixes: open the first couple of mix playlists
            for item in (row.get("contents") or [])[:2]:
                pid = item.get("playlistId")
                if not pid or not pid.startswith(("RD", "VLRD")):
                    continue
                try:
                    wp = yt.get_watch_playlist(playlistId=pid.removeprefix("VL"), limit=50)
                except Exception as e:
                    log.warning("mix %s: %s", item.get("title"), e)
                    continue
                songs = [t for t in map(ytm_track, wp.get("tracks") or []) if t]
                if songs:
                    out.append(RemoteList("mix_" + pid, item.get("title") or title, "suggestion", songs))
        return out

    def search(self, query: str, limit: int = 20) -> list[Track]:
        res = self.api().search(query, filter="songs", limit=limit)
        return [t for t in map(ytm_track, res) if t][:limit]

    def radio(self, track: Track, limit: int = 50) -> list[Track]:
        vid = track.audio_url.rsplit("v=", 1)[-1] if "v=" in track.audio_url else ""
        if not vid:
            return []
        wp = self.api().get_watch_playlist(videoId=vid, radio=True, limit=limit)
        return [t for t in map(ytm_track, wp.get("tracks") or []) if t]


class YouTube(Source):
    """Plain YouTube: Liked videos and your playlists, read by yt-dlp."""
    key = "youtube"
    name = "YouTube"

    def __init__(self, cfg: dict, home=None):
        self.cfg = cfg
        self.home = home

    def connected(self) -> bool:
        return bool(self.cfg.get("browser") or cookie_file(self.home))

    def _flat(self, url: str) -> dict:
        import yt_dlp
        opts = {"extract_flat": "in_playlist", "quiet": True, "no_warnings": True, "skip_download": True,
                "lazy_playlist": False}
        if self.cfg.get("browser"):
            opts["cookiesfrombrowser"] = (self.cfg["browser"],)
        else:
            opts["cookiefile"] = str(cookie_file(self.home))
        try:
            opts.update(ytdlp_extra())
            with yt_dlp.YoutubeDL(opts) as y:
                return y.extract_info(url, download=False) or {}
        except Exception as e:
            raise SourceError(f"YouTube said no: {str(e).splitlines()[0]}") from e

    @staticmethod
    def _track(e: dict) -> Track | None:
        vid = e.get("id")
        if not vid or e.get("availability") in ("private", "needs_auth") or e.get("title") in ("[Private video]", "[Deleted video]"):
            return None
        artist, title = split_video_title(e.get("title") or "", e.get("channel") or e.get("uploader") or "")
        thumbs = e.get("thumbnails") or []
        return Track(id=track_id(vid), source="youtube", title=title, artist=artist, album=title, album_artist=artist,
                     duration=float(e.get("duration") or 0),
                     cover_url=f"https://i.ytimg.com/vi/{vid}/hqdefault.jpg" if not thumbs else thumbs[-1].get("url", ""),
                     audio_url=f"https://www.youtube.com/watch?v={vid}")

    def library(self) -> list[RemoteList]:
        if not self.connected():
            return []
        out = []
        liked = self._flat("https://www.youtube.com/playlist?list=LL")
        out.append(RemoteList("LL", "Liked on YouTube", "liked",
                              [t for t in map(self._track, liked.get("entries") or []) if t]))
        feed = self._flat("https://www.youtube.com/feed/playlists")
        for e in feed.get("entries") or []:
            pid = e.get("id") or ""
            if not pid or pid in ("LL", "WL"):
                continue
            try:
                pl = self._flat(f"https://www.youtube.com/playlist?list={pid}")
            except SourceError as err:
                log.warning("playlist %s: %s", e.get("title"), err)
                continue
            out.append(RemoteList(pid, e.get("title") or pl.get("title") or "Playlist", "playlist",
                                  [t for t in map(self._track, pl.get("entries") or []) if t]))
        return out

    def search(self, query: str, limit: int = 20) -> list[Track]:
        import yt_dlp
        with yt_dlp.YoutubeDL({"extract_flat": True, "quiet": True, "no_warnings": True, **ytdlp_extra()}) as y:
            info = y.extract_info(f"ytsearch{limit}:{query}", download=False) or {}
        return [t for t in map(self._track, info.get("entries") or []) if t]
