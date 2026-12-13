"""Downloads: yt-dlp fetches the audio. When SponsorBlock is on and ffmpeg
is available, a YouTube song's music_offtopic segments are cut out with
ffmpeg; otherwise the segment times are written to a .skip file for Sleeve
to skip during playback. The file is tagged, then moved into the music
folder (mirrored library songs) or the helper's cache (everything else).

Three priorities in one heap: a song someone is waiting to hear first, then
prefetch, then the background mirror. Every stage is reported, because
cutting can take a while and the Kindle shows what is happening."""
from __future__ import annotations

import contextlib
import heapq
import itertools
import logging
import os
import re
import shutil
import tempfile
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urlsplit

import requests

from .config import ytdlp_extra
from .fmp4 import defragment, is_fragmented
from .store import Store, Track

log = logging.getLogger("sleeve.jobs")

NOW, SOON, LATER = 0, 1, 2          # someone is playing it, prefetch, mirror


@dataclass
class Live:
    stage: str = "queued"           # queued, starting, matching, checking, downloading, cutting, converting, tagging, ready, failed, none
    pct: float = 0.0
    error: str = ""
    started: float = 0.0
    ended: float = 0.0              # when it failed: asking again soon gets the same answer


RETRY_AFTER = 300                   # seconds before a failed song is tried again


def sponsor_segments(video_id: str, categories) -> list[tuple[float, float]]:
    """SponsorBlock's segments for a video (start, end in seconds), or [] when it has none."""
    import json
    import requests
    if not video_id:
        return []
    try:
        r = requests.get("https://sponsor.ajay.app/api/skipSegments",
                         params={"videoID": video_id, "categories": json.dumps(sorted(categories))}, timeout=15)
        if r.status_code == 404:
            return []
        r.raise_for_status()
        out = []
        for seg in r.json():
            if seg.get("actionType", "skip") == "skip":
                a, b = seg["segment"]
                if b - a >= 1:
                    out.append((float(a), float(b)))
        return sorted(out)
    except Exception as e:
        log.warning("sponsorblock %s: %s", video_id, e)
        return []


def write_skip(audio: Path, segments) -> None:
    """<file>.skip beside the audio: one "start end" line per part to skip."""
    side = Path(str(audio) + ".skip")
    if not segments:
        side.unlink(missing_ok=True)
        return
    side.write_text("".join(f"{a:.2f} {b:.2f}\n" for a, b in segments))


def read_skip(audio: str | Path) -> list[list[float]]:
    try:
        lines = Path(str(audio) + ".skip").read_text().split("\n")
    except OSError:
        return []
    out = []
    for line in lines:
        parts = line.split()
        if len(parts) == 2:
            out.append([float(parts[0]), float(parts[1])])
    return out


def find_ffmpeg() -> str | None:
    p = shutil.which("ffmpeg")
    if p:
        return p
    try:
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None


def known_audio_host(url: str) -> bool:
    """yt-dlp opens any address; the helper only ever means these."""
    u = urlsplit(url)
    host = u.hostname or ""
    return u.scheme == "https" and any(host == d or host.endswith("." + d)
                                       for d in ("youtube.com", "youtu.be", "soundcloud.com"))


def clean_name(s: str, fallback: str) -> str:
    """Names that work on every file system, FAT included."""
    s = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", s or "").strip(" .")
    return (s[:100].rstrip(" .") or fallback)


class Downloader:
    def __init__(self, store: Store, settings, workers: int = 2, slots=None):
        self.slots = slots or contextlib.nullcontext()   # hosting: downloads at once, over everybody
        self.store = store
        self.settings = settings
        self.live: dict[str, Live] = {}
        self.heap: list = []
        self.queued: dict[str, int] = {}
        self.seq = itertools.count()
        self.cv = threading.Condition()
        self.ffmpeg = find_ffmpeg()
        self.tmp = Path(settings.home) / "tmp"
        shutil.rmtree(self.tmp, ignore_errors=True)
        self.tmp.mkdir(parents=True, exist_ok=True)
        self.done = 0
        self.failed = 0
        self.stopping = False
        self.last_background = 0.0
        if not self.ffmpeg:
            log.warning("no ffmpeg: non-music parts won't be cut, and only m4a/mp3 audio can be kept")
        for i in range(workers):
            threading.Thread(target=self._worker, args=(i,), daemon=True, name=f"download-{i}").start()

    # ---- queue ----

    def want(self, tid: str, priority: int = LATER) -> Live:
        """Queue a song unless it is ready or already coming. Raising priority moves it up."""
        t = self.store.track(tid)
        if not t:
            return Live("failed", error="The helper doesn't know that song")
        if t.state == "ready" and t.file and Path(t.file).exists():
            return Live("ready", 100)
        with self.cv:
            live = self.live.get(tid)
            if live and live.stage not in ("queued", "failed"):
                return live            # on its way
            if live and live.stage == "failed" and time.time() - live.ended < RETRY_AFTER:
                return live            # don't hammer YouTube: the Kindle shows the error instead
            if tid in self.queued and self.queued[tid] <= priority:
                return self.live[tid]
            self.queued[tid] = priority
            heapq.heappush(self.heap, (priority, next(self.seq), tid))
            self.live[tid] = Live("queued")
            if priority > NOW:
                self.store.set_state(tid, "queued")
            self.cv.notify()
            return self.live[tid]

    def status(self, tid: str) -> tuple[Live, int]:
        """The song's stage, and how many are ahead of it."""
        with self.cv:
            live = self.live.get(tid)
            if live and live.stage == "queued":
                mine = self.queued.get(tid, LATER)
                ahead = sum(1 for p, _, t in self.heap if t in self.queued and t != tid and p <= mine)
                return live, ahead
            if live:
                return live, 0
        t = self.store.track(tid)
        if t and t.state == "ready" and t.file and Path(t.file).exists():
            return Live("ready", 100), 0
        if t and t.state == "failed":
            return Live("failed", error=t.error), 0
        return Live("none"), 0

    def summary(self) -> dict:
        with self.cv:
            active = [(tid, l) for tid, l in self.live.items() if l.stage not in ("queued", "ready", "failed")]
            waiting = sum(1 for t in self.queued)
        cur = []
        for tid, l in active:
            t = self.store.track(tid)
            cur.append({"id": tid, "title": t.title if t else tid, "artist": t.artist if t else "",
                        "stage": l.stage, "pct": round(l.pct)})
        return {"active": cur, "waiting": waiting, "done": self.done, "failed": self.failed,
                "ffmpeg": bool(self.ffmpeg)}

    def drop_background(self) -> None:
        with self.cv:
            self.heap = [e for e in self.heap if e[0] < LATER]
            heapq.heapify(self.heap)
            for tid, p in list(self.queued.items()):
                if p >= LATER:
                    del self.queued[tid]
                    self.live.pop(tid, None)
                    self.store.set_state(tid, "none")

    def stop(self) -> None:
        with self.cv:
            self.stopping = True
            self.heap, self.queued = [], {}
            self.cv.notify_all()

    # ---- work ----

    def _next(self) -> tuple[int, str] | None:
        with self.cv:
            while not self.stopping:
                while self.heap:
                    p, _, tid = heapq.heappop(self.heap)
                    if self.queued.get(tid) == p:
                        del self.queued[tid]
                        return p, tid
                self.cv.wait()
        return None

    def _worker(self, n: int):
        while not self.stopping:
            got = self._next()
            if not got:
                return
            prio, tid = got
            if prio >= LATER:
                # the mirror goes gently; a song someone wants to hear doesn't wait
                gap = float(self.settings.get("pause_between_downloads", 4))
                wait = self.last_background + gap - time.time()
                if wait > 0:
                    time.sleep(wait)
                self.last_background = time.time()
            live = self.live.setdefault(tid, Live())
            live.stage, live.pct, live.error, live.started = "waiting", 0, "", time.time()
            try:
                with self.slots:
                    live.stage = "starting"
                    self._fetch(tid, live)
                live.stage, live.pct = "ready", 100
                self.done += 1
                self.trim(tid)
            except Exception as e:   # one bad song mustn't stop the rest
                msg = friendly_error(e)
                log.warning("%s: %s", tid, e)
                live.stage, live.error, live.ended = "failed", msg, time.time()
                self.store.set_state(tid, "failed", msg)
                self.failed += 1
            finally:
                # finished entries linger five minutes so pollers see the outcome
                threading.Timer(RETRY_AFTER, lambda t=tid: self._forget(t)).start()

    def trim(self, keep: str = "") -> None:
        """Hosting: each person's songs stay within their share of the disk, the longest unplayed going first."""
        host = getattr(self.settings, "host", None)
        if not host:
            return
        songs = []
        for t in self.store.tracks("state='ready' AND file<>''"):
            try:
                st = Path(t.file).stat()
            except OSError:
                continue
            songs.append((st.st_mtime, st.st_size, t))
        total = sum(s[1] for s in songs)
        for _, size, t in sorted(songs, key=lambda s: s[0]):
            if total <= host.quota_gb * (1 << 30):
                return
            if t.id == keep:
                continue
            Path(t.file).unlink(missing_ok=True)
            Path(t.file + ".skip").unlink(missing_ok=True)
            self.store.set_state(t.id, "none", file="", size=0)
            total -= size

    def _forget(self, tid: str):
        with self.cv:
            l = self.live.get(tid)
            if l and l.stage in ("ready", "failed") and tid not in self.queued:
                del self.live[tid]

    def _fetch(self, tid: str, live: Live):
        import yt_dlp
        t = self.store.track(tid)
        if not t:
            raise RuntimeError("song vanished")
        if not t.audio_url and getattr(self, "ytm", None):
            # no audio of its own (Spotify, Deezer, Qobuz, Tidal, an export): find it on YouTube Music first
            from .match import find
            live.stage = "matching"
            url, sc = find(self.ytm, t)
            self.store.set_state(tid, "none", audio_url=url, match_score=sc)
            if not url:
                raise RuntimeError("Couldn't find this song on YouTube Music")
            t.audio_url = url
        if not t.audio_url:
            raise RuntimeError("no audio source")
        if not known_audio_host(t.audio_url):
            raise RuntimeError("Can't download from that address")
        self.store.set_state(tid, "downloading")
        work = Path(tempfile.mkdtemp(prefix="song-", dir=self.tmp))
        try:
            def on_progress(d):
                if d.get("status") == "downloading":
                    total = d.get("total_bytes") or d.get("total_bytes_estimate") or 0
                    live.stage = "downloading"
                    live.pct = 100.0 * d.get("downloaded_bytes", 0) / total if total else live.pct
                elif d.get("status") == "finished":
                    live.pct = 100

            def on_post(d):
                name = d.get("postprocessor", "")
                if d.get("status") == "started" and name == "SponsorBlock":
                    live.stage = "checking"          # asking SponsorBlock where the non-music parts are
                elif d.get("status") == "started" and name == "ModifyChapters":
                    live.stage, live.pct = "cutting", 0
                    self.store.set_state(tid, "cutting")
                elif d.get("status") == "started" and name.startswith("FFmpeg"):
                    live.stage = "converting"

            opts = {
                "format": "140/bestaudio[ext=m4a]/bestaudio[ext=mp3]/bestaudio" if self.ffmpeg else
                          "140/bestaudio[ext=m4a]/bestaudio[ext=mp3]",
                "outtmpl": str(work / "audio.%(ext)s"),
                "quiet": True, "no_warnings": True, "noprogress": True,
                "progress_hooks": [on_progress], "postprocessor_hooks": [on_post],
                "retries": 3, "fragment_retries": 3, "socket_timeout": 30,
                "postprocessors": [],
            }
            if self.ffmpeg:
                opts["ffmpeg_location"] = self.ffmpeg
            from .sources.youtube import cookie_file
            if self.settings.get("cookies_for_downloads"):
                b = self.settings.source("youtube").get("browser") or self.settings.source("ytmusic").get("browser")
                if b:
                    opts["cookiesfrombrowser"] = (b,)
                elif cookie_file(self.settings.home):
                    opts["cookiefile"] = str(cookie_file(self.settings.home))
            cut = (self.settings.get("sponsorblock") and self.ffmpeg and "youtube.com" in t.audio_url)
            if cut:
                cats = set(self.settings.get("sponsorblock_categories") or ["music_offtopic"])
                opts["postprocessors"] += [
                    {"key": "SponsorBlock", "categories": cats, "when": "after_filter"},
                    {"key": "ModifyChapters", "remove_sponsor_segments": cats, "force_keyframes": False},
                ]
            opts.update(ytdlp_extra())
            with yt_dlp.YoutubeDL(opts) as y:
                info = y.extract_info(t.audio_url, download=True)
            files = [p for p in work.iterdir() if p.is_file() and not p.name.endswith((".part", ".ytdl", ".json"))]
            if not files:
                raise RuntimeError("yt-dlp gave no audio file")
            src = max(files, key=lambda p: p.stat().st_size)
            if src.suffix.lower() not in (".m4a", ".mp3", ".opus", ".ogg"):
                src = self._to_opus(src, live)
            if src.suffix.lower() == ".m4a" and is_fragmented(str(src)):
                live.stage = "converting"     # YouTube's DASH m4a, which ffmpeg would have fixed
                defragment(str(src))
            skip = []
            if not cut and self.settings.get("sponsorblock") and "youtube.com" in t.audio_url and info:
                live.stage = "checking"       # no ffmpeg to cut: the Kindle skips these parts instead
                skip = sponsor_segments(info.get("id") or "",
                                        self.settings.get("sponsorblock_categories") or ["music_offtopic"])
            live.stage = "tagging"
            if not t.duration and info:
                t.duration = float(info.get("duration") or 0)
            tag_file(src, t, self._cover_bytes(t))
            dest = self.final_path(t, src.suffix.lower())
            dest.parent.mkdir(parents=True, exist_ok=True)
            old = Path(t.file) if t.file else None
            shutil.move(str(src), dest)
            if old and old != dest and old.exists():
                old.unlink(missing_ok=True)
                Path(str(old) + ".skip").unlink(missing_ok=True)
            write_skip(dest, skip)
            self.store.set_state(tid, "ready", file=str(dest), suffix=dest.suffix[1:], size=dest.stat().st_size)
            log.info("ready: %s - %s", t.artist, t.title)
        finally:
            shutil.rmtree(work, ignore_errors=True)

    def _to_opus(self, src: Path, live: Live) -> Path:
        """WebM/Opus into an Ogg container Sleeve reads; other codecs re-encode to Opus."""
        import subprocess
        if not self.ffmpeg:
            raise RuntimeError("Requested format is not available")
        live.stage = "converting"
        out = src.with_suffix(".opus")
        for args in (["-c:a", "copy"], ["-c:a", "libopus", "-b:a", "128k"]):
            r = subprocess.run([self.ffmpeg, "-y", "-loglevel", "error", "-i", str(src), "-vn", *args, str(out)],
                               capture_output=True)
            if r.returncode == 0 and out.exists() and out.stat().st_size > 0:
                return out
        raise RuntimeError("ffmpeg couldn't convert the audio: " + r.stderr.decode(errors="replace")[:200])

    def final_path(self, t: Track, ext: str) -> Path:
        root = self.settings.music_dir if t.in_library and self.settings.get("mirror") else Path(self.settings.home) / "cache"
        artist = clean_name(t.album_artist or t.artist, "Unknown artist")
        album = clean_name(t.album or t.title, "Unknown album")
        num = f"{t.track_no:02d} " if t.track_no else ""
        return root / artist / album / f"{num}{clean_name(t.title, t.id)}{ext}"

    def _cover_bytes(self, t: Track) -> bytes | None:
        if not t.cover_url:
            return None
        cache = covers_dir(self.settings) / f"{t.album_id}.jpg"
        if cache.exists():
            return cache.read_bytes()
        try:
            r = requests.get(t.cover_url, timeout=20)
            if r.ok and r.content[:3] == b"\xff\xd8\xff":
                cache.parent.mkdir(parents=True, exist_ok=True)
                cache.write_bytes(r.content)
                return r.content
        except requests.RequestException:
            pass
        return None


def covers_dir(settings) -> Path:
    return Path(settings.home) / "covers"


def friendly_error(e: Exception) -> str:
    s = str(e)
    if "Sign in to confirm" in s or "bot" in s.lower():
        return "YouTube wants a sign-in. Try later, or sign in to YouTube in the helper's settings."
    if "Video unavailable" in s or "not available" in s:
        return "This song isn't available on YouTube any more"
    if "Requested format is not available" in s:
        return "No audio format Sleeve can play without ffmpeg"
    if "HTTP Error 429" in s:
        return "YouTube is limiting downloads. Trying again later."
    first = s.splitlines()[0] if s else type(e).__name__
    return re.sub(r"^ERROR:\s*(\[[^\]]+\]\s*)?", "", first)[:200]


def tag_file(path: Path, t: Track, cover: bytes | None):
    """Title, artist, album and cover, so the file stands on its own anywhere."""
    from mutagen import File as MFile
    ext = path.suffix.lower()
    try:
        if ext == ".m4a":
            from mutagen.mp4 import MP4, MP4Cover
            f = MP4(path)
            f["\xa9nam"] = t.title
            f["\xa9ART"] = t.artist
            f["\xa9alb"] = t.album or t.title
            f["aART"] = t.album_artist or t.artist
            if t.year:
                f["\xa9day"] = str(t.year)
            if t.track_no:
                f["trkn"] = [(t.track_no, 0)]
            if cover:
                f["covr"] = [MP4Cover(cover, imageformat=MP4Cover.FORMAT_JPEG)]
            f.save()
        elif ext == ".mp3":
            from mutagen.id3 import APIC, ID3, TALB, TDRC, TIT2, TPE1, TPE2, TRCK, ID3NoHeaderError
            try:
                f = ID3(path)
            except ID3NoHeaderError:
                f = ID3()
            f.add(TIT2(encoding=3, text=t.title)); f.add(TPE1(encoding=3, text=t.artist))
            f.add(TALB(encoding=3, text=t.album or t.title)); f.add(TPE2(encoding=3, text=t.album_artist or t.artist))
            if t.year:
                f.add(TDRC(encoding=3, text=str(t.year)))
            if t.track_no:
                f.add(TRCK(encoding=3, text=str(t.track_no)))
            if cover:
                f.add(APIC(encoding=3, mime="image/jpeg", type=3, desc="Cover", data=cover))
            f.save(path)
        elif ext in (".opus", ".ogg"):
            import base64
            from mutagen.flac import Picture
            f = MFile(path)
            f["title"] = t.title; f["artist"] = t.artist
            f["album"] = t.album or t.title; f["albumartist"] = t.album_artist or t.artist
            if t.year:
                f["date"] = str(t.year)
            if t.track_no:
                f["tracknumber"] = str(t.track_no)
            if cover:
                pic = Picture(); pic.data = cover; pic.type = 3; pic.mime = "image/jpeg"
                f["metadata_block_picture"] = base64.b64encode(pic.write()).decode()
            f.save()
    except Exception as e:  # a tag failure still leaves a playable file
        log.warning("tags for %s: %s", path.name, e)
