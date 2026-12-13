"""Finding a song from another service (Spotify, Deezer, Qobuz, Tidal, an
export file) on YouTube Music.

Search YouTube Music's songs for "artist title", then score each result on
title, artist and length. The best one wins if it scores well enough; the
score is kept and returned to Sleeve clients in the song's sleeve.match
extension.
"""
from __future__ import annotations

import logging
import re
import unicodedata
from difflib import SequenceMatcher

from .store import Track

log = logging.getLogger("sleeve.match")

GOOD = 0.62          # below this, no match: better a missing song than a wrong one

_NOISE = re.compile(r"\s*[\(\[\-–][^\)\]]*\b(remaster(ed)?|mono|stereo|version|edit|mix|live|feat\.?|ft\.?|with)\b[^\)\]]*[\)\]]?",
                    re.I)


def _norm(s: str) -> str:
    s = unicodedata.normalize("NFKD", s or "").lower()
    s = "".join(c for c in s if not unicodedata.combining(c))
    s = _NOISE.sub("", s)
    return re.sub(r"[^\w]+", " ", s).strip()


def _sim(a: str, b: str) -> float:
    a, b = _norm(a), _norm(b)
    if not a or not b:
        return 0.0
    if a == b:
        return 1.0
    return SequenceMatcher(None, a, b).ratio()


def score(want: Track, got: Track) -> float:
    title = _sim(want.title, got.title)
    wa = {_norm(x) for x in re.split(r",|&| x |feat\.?", want.artist or "") if _norm(x)}
    ga = _norm(got.artist)
    artist = max([1.0 if a and a in ga else _sim(a, got.artist) for a in wa] or [0.0])
    s = 0.55 * title + 0.35 * artist
    if want.duration and got.duration:
        d = abs(want.duration - got.duration)
        s += 0.10 if d <= 3 else 0.05 if d <= 7 else -0.25 if d > 20 else 0
    else:
        s += 0.05
    return round(s, 3)


def find(ytm, want: Track) -> tuple[str, float]:
    """The YouTube Music address for this song and how sure the match is, or ("", score)."""
    query = f"{want.artist.split(',')[0]} {want.title}".strip()
    try:
        results = ytm.search(query, limit=5)
    except Exception as e:
        log.warning("match search %r: %s", query, e)
        raise
    best, best_score = None, 0.0
    for r in results:
        sc = score(want, r)
        if sc > best_score:
            best, best_score = r, sc
    if best and best_score >= GOOD:
        return best.audio_url, best_score
    return "", best_score
