"""What every music source gives the helper."""
from __future__ import annotations

import re
from dataclasses import dataclass, field

from ..store import Track


class SourceError(Exception):
    """A sentence fit to show the person, e.g. 'Sign in to YouTube Music again'."""


@dataclass
class RemoteList:
    """A list as a service has it: liked songs, a playlist, a home-feed row."""
    ext_id: str
    name: str
    kind: str                 # liked, playlist, suggestion
    tracks: list[Track] = field(default_factory=list)
    cover_url: str = ""


class Source:
    key = ""
    name = ""

    def connected(self) -> bool:
        return False

    def library(self) -> list[RemoteList]:
        """Liked songs first, then the person's playlists."""
        return []

    def suggestions(self) -> list[RemoteList]:
        return []

    def search(self, query: str, limit: int = 20) -> list[Track]:
        return []

    def radio(self, track: Track, limit: int = 50) -> list[Track]:
        return []


def seconds(text) -> float:
    """'4:30' or '1:02:03' to seconds."""
    if isinstance(text, (int, float)):
        return float(text)
    if not text:
        return 0.0
    total = 0.0
    for part in str(text).split(":"):
        try:
            total = total * 60 + float(part)
        except ValueError:
            return 0.0
    return total


_FEAT = re.compile(r"\s*[\(\[](official|lyric|lyrics|audio|video|music video|official video|official audio|"
                   r"official music video|hd|hq|4k|visualizer|visualiser)[^\)\]]*[\)\]]", re.I)


def split_video_title(title: str, channel: str) -> tuple[str, str]:
    """A plain YouTube video: 'Artist - Song (Official Video)' to (artist, song)."""
    clean = _FEAT.sub("", title).strip()
    for sep in (" - ", " – ", " — ", " | "):
        if sep in clean:
            a, s = clean.split(sep, 1)
            if a.strip() and s.strip():
                return a.strip(), s.strip()
    artist = re.sub(r"\s*-\s*Topic$", "", channel or "").replace("VEVO", "").strip()
    return artist, clean


def big_thumb(url: str, size: int = 544) -> str:
    """Google image URLs carry their size; ask for a bigger square one."""
    if not url:
        return ""
    m = re.search(r"=w\d+-h\d+", url)
    if m:
        return url[:m.start()] + f"=w{size}-h{size}" + re.sub(r"^=w\d+-h\d+", "", url[m.start():])
    return url
