"""Pulls each service's library into the store, on a schedule or when asked,
then queues the mirror."""
from __future__ import annotations

import logging
import threading
import time
from pathlib import Path

from .jobs import LATER, Downloader
from .sources.base import Source, SourceError
from .store import Playlist, Store

log = logging.getLogger("sleeve.sync")


RETRY = 600   # seconds between looks at whether a sync is due, and after one that read nothing


class Syncer:
    def __init__(self, store: Store, settings, downloader: Downloader, sources: dict[str, Source]):
        self.store = store
        self.settings = settings
        self.dl = downloader
        self.sources = sources
        self.ev = threading.Event()
        self.running = False
        self.text = ""
        self.errors: dict[str, str] = {}
        self.lock = threading.Lock()
        self.stopping = False
        threading.Thread(target=self._loop, daemon=True, name="sync").start()

    def start(self) -> bool:
        """Sync now. False if one is already running."""
        if self.running:
            return False
        self.ev.set()
        return True

    def stop(self):
        self.stopping = True
        self.ev.set()

    def status(self) -> dict:
        return {"running": self.running, "text": self.text, "last": float(self.store.get("last_sync", "0") or 0),
                "errors": dict(self.errors)}

    def _loop(self):
        tried = float("-inf")   # a sync that reads nothing leaves last_sync alone: without this it would start again at once
        while not self.stopping:
            hours = float(self.settings.get("sync_hours") or 0)
            last = float(self.store.get("last_sync", "0") or 0)
            due = hours > 0 and time.time() - last > hours * 3600 and time.monotonic() - tried >= RETRY
            if not due:
                self.ev.wait(timeout=RETRY if hours > 0 else None)
            self.ev.clear()
            if self.stopping:
                return
            try:
                self.run()
            except Exception:
                log.exception("sync failed")
            tried = time.monotonic()

    def run(self):
        with self.lock:
            self.running = True
            try:
                self._run()
            finally:
                self.running = False
                self.text = ""

    def _run(self):
        any_ok = False
        for key, src in self.sources.items():
            cfg = self.settings.source(key)
            if self.stopping:
                return
            if not cfg.get("enabled") or not src.connected():
                continue
            if key == "youtube" and not self.settings.get("youtube_all") and self._music_from_ytmusic():
                # YouTube Music already brings the liked videos and playlists that are music;
                # plain YouTube would add every other liked video and playlist (lessons, shorts…)
                for kind in ("liked", "playlist", "suggestion"):
                    self.store.drop_playlists(key, kind, set())
                continue
            self.text = f"Reading {src.name}"
            try:
                lists = src.library()
                self._save(key, lists, ("liked", "playlist"))
                self.errors.pop(key, None)
                any_ok = True
                log.info("%s: %d lists, %d songs", src.name, len(lists), sum(len(l.tracks) for l in lists))
            except SourceError as e:
                self.errors[key] = str(e)
                log.warning("%s: %s", src.name, e)
                continue          # keep what we had: a lapsed sign-in mustn't empty the library
            except Exception as e:
                self.errors[key] = f"Something went wrong: {e}"
                log.exception("%s", src.name)
                continue
            if self.settings.get("suggestions"):
                self.text = f"Reading {src.name} suggestions"
                try:
                    self._save(key, src.suggestions(), ("suggestion",))
                except Exception as e:
                    log.warning("%s suggestions: %s", src.name, e)
        gone = self.store.refresh_library_flags()
        if gone and self.settings.get("remove_unliked"):
            for t in gone:
                if t.file and Path(t.file).is_relative_to(self.settings.music_dir):
                    Path(t.file).unlink(missing_ok=True)
                    self.store.set_state(t.id, "none", file="")
            log.info("removed %d songs that left your library", len(gone))
        if any_ok:
            self.store.put("last_sync", time.time())
        self.queue_mirror()

    def _music_from_ytmusic(self) -> bool:
        src = self.sources.get("ytmusic")
        return bool(src and self.settings.source("ytmusic").get("enabled") and src.connected())

    def _save(self, key: str, lists, kinds):
        keep = {k: set() for k in kinds}
        for pos, rl in enumerate(lists):
            for t in rl.tracks:
                self.store.upsert_track(t)
            pid = f"pl_{key}_{rl.ext_id}"
            keep.setdefault(rl.kind, set()).add(pid)
            self.store.save_playlist(Playlist(id=pid, source=key, name=rl.name, kind=rl.kind, position=pos,
                                              cover_url=rl.cover_url or (rl.tracks[0].cover_url if rl.tracks else ""),
                                              track_ids=[t.id for t in rl.tracks]))
        for kind in kinds:
            self.store.drop_playlists(key, kind, keep.get(kind, set()))

    def queue_mirror(self):
        self.dl.drop_background()   # songs that left the library mustn't stay queued
        if not self.settings.get("mirror"):
            return
        n = 0
        for t in self.store.tracks("in_library=1 AND state NOT IN ('ready','failed')", order="added_at"):
            self.dl.want(t.id, LATER)
            n += 1
        # a ready song whose file was deleted by hand comes back too
        for t in self.store.tracks("in_library=1 AND state='ready'"):
            if not t.file or not Path(t.file).exists():
                self.store.set_state(t.id, "none", file="")
                self.dl.want(t.id, LATER)
                n += 1
        if n:
            log.info("mirror: %d songs to download", n)
