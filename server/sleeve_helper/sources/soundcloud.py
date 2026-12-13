"""SoundCloud: your likes and playlists, read and downloaded by yt-dlp.

The audio comes from SoundCloud itself, so nothing is matched. Public likes
and playlists need only your profile address; private ones need the
oauth_token cookie from a signed-in browser.
"""
from __future__ import annotations

import logging
import re

from ..config import ytdlp_extra
from ..store import Track
from .base import RemoteList, Source, SourceError, split_video_title

log = logging.getLogger("sleeve.soundcloud")


def profile_url(text: str) -> str:
    text = (text or "").strip().rstrip("/")
    if not text:
        return ""
    if "soundcloud.com/" not in text:
        text = "https://soundcloud.com/" + text.lstrip("@")
    m = re.match(r"(?:https?://)?(?:www\.|m\.)?soundcloud\.com/([^/?#]+)", text)
    if not m:
        raise SourceError("Enter a profile link like soundcloud.com/your-name")
    return "https://soundcloud.com/" + m.group(1)


class SoundCloud(Source):
    key = "soundcloud"
    name = "SoundCloud"

    def __init__(self, cfg: dict):
        self.cfg = cfg

    def connected(self) -> bool:
        return bool(self.cfg.get("user_url"))

    def _opts(self, flat=True) -> dict:
        o = {"quiet": True, "no_warnings": True, "skip_download": True, **ytdlp_extra()}
        if flat:
            o["extract_flat"] = "in_playlist"
        if self.cfg.get("oauth_token"):
            o["username"], o["password"] = "oauth", self.cfg["oauth_token"]
        return o

    def _info(self, url: str, flat=True) -> dict:
        import yt_dlp
        try:
            with yt_dlp.YoutubeDL(self._opts(flat)) as y:
                return y.extract_info(url, download=False) or {}
        except Exception as e:
            msg = str(e)
            if "404" in msg:
                raise SourceError("SoundCloud can't find that profile, or its likes are private") from e
            raise SourceError(f"SoundCloud: {msg.splitlines()[0][:160]}") from e

    def library(self) -> list[RemoteList]:
        base = profile_url(self.cfg.get("user_url", ""))
        if not base:
            return []
        likes = self._info(base + "/likes")
        out = [RemoteList("likes", "Liked on SoundCloud", "liked",
                          [t for t in map(sc_track, likes.get("entries") or []) if t])]
        sets = self._info(base + "/sets")
        for e in sets.get("entries") or []:
            url = e.get("url") or e.get("webpage_url")
            if not url:
                continue
            try:
                full = self._info(url)
            except SourceError as err:
                log.warning("playlist %s: %s", url, err)
                continue
            out.append(RemoteList(str(full.get("id") or url), full.get("title") or e.get("title") or "Playlist",
                                  "playlist", [t for t in map(sc_track, full.get("entries") or []) if t]))
        return out

    def search(self, query: str, limit: int = 20) -> list[Track]:
        info = self._info(f"scsearch{limit}:{query}")
        return [t for t in map(sc_track, info.get("entries") or []) if t]


def sc_track(e: dict) -> Track | None:
    url = e.get("webpage_url") or e.get("url") or ""
    if not url or "soundcloud.com" not in url or "/sets/" in url:
        return None
    tid = str(e.get("id") or re.sub(r"\W+", "_", url.split("soundcloud.com/", 1)[1]))
    uploader = e.get("uploader") or ""
    title = e.get("title") or url.rsplit("/", 1)[-1].replace("-", " ")
    artist, song = split_video_title(title, uploader) if " - " in title else (uploader, title)
    thumbs = e.get("thumbnails") or []
    cover = e.get("thumbnail") or (thumbs[-1].get("url") if thumbs else "")
    cover = re.sub(r"-(large|t\d+x\d+)\.", "-t500x500.", cover or "")
    return Track(id="sc_" + tid, source="soundcloud", title=song, artist=artist, album=song, album_artist=artist,
                 duration=float(e.get("duration") or 0), cover_url=cover, audio_url=url)
