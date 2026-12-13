"""The helper's library: songs, playlists and paired devices, in SQLite."""
from __future__ import annotations

import hashlib
import sqlite3
import threading
import time
from dataclasses import dataclass, field, asdict
from pathlib import Path

SCHEMA = """
CREATE TABLE IF NOT EXISTS tracks (
    id TEXT PRIMARY KEY,          -- yt_<videoId>, sc_<id>, sp_<id>, dz_<id>, qb_<id>, td_<id>
    source TEXT NOT NULL,         -- ytmusic, youtube, spotify, soundcloud, deezer, qobuz, tidal
    title TEXT NOT NULL DEFAULT '',
    artist TEXT NOT NULL DEFAULT '',
    album TEXT NOT NULL DEFAULT '',
    album_artist TEXT NOT NULL DEFAULT '',
    year INTEGER NOT NULL DEFAULT 0,
    track_no INTEGER NOT NULL DEFAULT 0,
    disc_no INTEGER NOT NULL DEFAULT 0,
    duration REAL NOT NULL DEFAULT 0,
    cover_url TEXT NOT NULL DEFAULT '',
    audio_url TEXT NOT NULL DEFAULT '',  -- what yt-dlp downloads: a YouTube or SoundCloud page
    match_score REAL NOT NULL DEFAULT 1, -- below 0.62 (match.GOOD): no YouTube match was accepted
    in_library INTEGER NOT NULL DEFAULT 0,
    file TEXT NOT NULL DEFAULT '',       -- the downloaded file, once it is ready
    suffix TEXT NOT NULL DEFAULT 'm4a',
    size INTEGER NOT NULL DEFAULT 0,
    state TEXT NOT NULL DEFAULT 'none',  -- none, queued, downloading, cutting, ready, failed
    error TEXT NOT NULL DEFAULT '',
    added_at REAL NOT NULL DEFAULT 0,
    updated_at REAL NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS tracks_lib ON tracks(in_library);
CREATE TABLE IF NOT EXISTS playlists (
    id TEXT PRIMARY KEY,          -- pl_<source>_<id>
    source TEXT NOT NULL,
    name TEXT NOT NULL,
    kind TEXT NOT NULL,           -- liked, playlist, suggestion, search
    position INTEGER NOT NULL DEFAULT 0,
    cover_url TEXT NOT NULL DEFAULT '',
    updated_at REAL NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS playlist_items (
    playlist_id TEXT NOT NULL,
    pos INTEGER NOT NULL,
    track_id TEXT NOT NULL,
    PRIMARY KEY (playlist_id, pos)
);
CREATE TABLE IF NOT EXISTS devices (
    user TEXT PRIMARY KEY,
    password TEXT NOT NULL,
    name TEXT NOT NULL DEFAULT '',
    created_at REAL NOT NULL,
    last_seen REAL NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS kv (key TEXT PRIMARY KEY, value TEXT NOT NULL);
"""

LIBRARY_KINDS = ("liked", "playlist")


@dataclass
class Track:
    id: str
    source: str
    title: str = ""
    artist: str = ""
    album: str = ""
    album_artist: str = ""
    year: int = 0
    track_no: int = 0
    disc_no: int = 0
    duration: float = 0
    cover_url: str = ""
    audio_url: str = ""
    match_score: float = 1
    in_library: int = 0
    file: str = ""
    suffix: str = "m4a"
    size: int = 0
    state: str = "none"
    error: str = ""
    added_at: float = 0
    updated_at: float = 0

    @property
    def album_id(self) -> str:
        return album_id(self.album or self.title, self.album_artist or self.artist)


@dataclass
class Playlist:
    id: str
    source: str
    name: str
    kind: str
    position: int = 0
    cover_url: str = ""
    updated_at: float = 0
    track_ids: list = field(default_factory=list)


def album_id(album: str, artist: str) -> str:
    h = hashlib.sha1(f"{album.strip().lower()}\x1f{artist.strip().lower()}".encode()).hexdigest()
    return "al_" + h[:16]


# Metadata columns a source may refresh; file state stays with the downloader.
META_COLS = ("source", "title", "artist", "album", "album_artist", "year", "track_no", "disc_no", "duration",
             "cover_url", "audio_url", "match_score")


class Store:
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(str(path), check_same_thread=False, isolation_level=None)
        self.db.row_factory = sqlite3.Row
        self.lock = threading.RLock()
        with self.lock:
            self.db.execute("PRAGMA journal_mode=WAL")
            self.db.executescript(SCHEMA)
            try:
                path.chmod(0o600)      # the paired Kindles' passwords are in here
            except OSError:
                pass
            # a crash mid-download leaves states that no worker owns any more
            self.db.execute("UPDATE tracks SET state='none' WHERE state IN ('queued','downloading','cutting')")

    def q(self, sql: str, args=()) -> list[sqlite3.Row]:
        with self.lock:
            return self.db.execute(sql, args).fetchall()

    def x(self, sql: str, args=()):
        with self.lock:
            self.db.execute(sql, args)

    # ---- tracks ----

    def upsert_track(self, t: Track) -> None:
        now = time.time()
        with self.lock:
            row = self.db.execute("SELECT id FROM tracks WHERE id=?", (t.id,)).fetchone()
            if row:
                # a song matched on YouTube Music keeps its match when its service lists it again
                cols = [c for c in META_COLS if t.audio_url or c not in ("audio_url", "match_score")]
                sets = ", ".join(f"{c}=?" for c in cols)
                self.db.execute(f"UPDATE tracks SET {sets}, updated_at=? WHERE id=?",
                                [getattr(t, c) for c in cols] + [now, t.id])
            else:
                d = asdict(t)
                d["added_at"] = d["updated_at"] = now
                cols = ", ".join(d)
                self.db.execute(f"INSERT INTO tracks ({cols}) VALUES ({', '.join('?' * len(d))})", list(d.values()))

    def track(self, tid: str) -> Track | None:
        rows = self.q("SELECT * FROM tracks WHERE id=?", (tid,))
        return Track(**dict(rows[0])) if rows else None

    def tracks(self, where: str = "1", args=(), order: str = "title COLLATE NOCASE", limit: int = -1,
               offset: int = 0) -> list[Track]:
        rows = self.q(f"SELECT * FROM tracks WHERE {where} ORDER BY {order} LIMIT ? OFFSET ?", (*args, limit, offset))
        return [Track(**dict(r)) for r in rows]

    def set_state(self, tid: str, state: str, error: str = "", **extra) -> None:
        cols = {"state": state, "error": error, "updated_at": time.time(), **extra}
        sets = ", ".join(f"{c}=?" for c in cols)
        self.x(f"UPDATE tracks SET {sets} WHERE id=?", (*cols.values(), tid))

    def refresh_library_flags(self) -> list[Track]:
        """in_library follows playlist membership. Returns the songs that just left the library."""
        with self.lock:
            kinds = ",".join(f"'{k}'" for k in LIBRARY_KINDS)
            lib = f"SELECT DISTINCT i.track_id FROM playlist_items i JOIN playlists p ON p.id=i.playlist_id WHERE p.kind IN ({kinds})"
            gone = self.tracks(f"in_library=1 AND id NOT IN ({lib})")
            self.db.execute(f"UPDATE tracks SET in_library=0 WHERE in_library=1 AND id NOT IN ({lib})")
            self.db.execute(f"UPDATE tracks SET in_library=1 WHERE in_library=0 AND id IN ({lib})")
            return gone

    # ---- playlists ----

    def save_playlist(self, p: Playlist) -> None:
        with self.lock:
            self.db.execute("BEGIN")
            try:
                self.db.execute(
                    "INSERT INTO playlists (id, source, name, kind, position, cover_url, updated_at) VALUES (?,?,?,?,?,?,?) "
                    "ON CONFLICT(id) DO UPDATE SET name=excluded.name, kind=excluded.kind, position=excluded.position, "
                    "cover_url=excluded.cover_url, updated_at=excluded.updated_at",
                    (p.id, p.source, p.name, p.kind, p.position, p.cover_url, time.time()))
                self.db.execute("DELETE FROM playlist_items WHERE playlist_id=?", (p.id,))
                seen = set()
                pos = 0
                for tid in p.track_ids:
                    if tid in seen:
                        continue
                    seen.add(tid)
                    self.db.execute("INSERT INTO playlist_items VALUES (?,?,?)", (p.id, pos, tid))
                    pos += 1
                self.db.execute("COMMIT")
            except Exception:
                self.db.execute("ROLLBACK")
                raise

    def drop_playlists(self, source: str, kind: str, keep_ids: set[str]) -> None:
        with self.lock:
            for r in self.db.execute("SELECT id FROM playlists WHERE source=? AND kind=?", (source, kind)).fetchall():
                if r["id"] not in keep_ids:
                    self.db.execute("DELETE FROM playlist_items WHERE playlist_id=?", (r["id"],))
                    self.db.execute("DELETE FROM playlists WHERE id=?", (r["id"],))

    def playlists(self, kinds=None) -> list[Playlist]:
        if kinds:
            rows = self.q(f"SELECT * FROM playlists WHERE kind IN ({','.join('?' * len(kinds))}) ORDER BY kind='liked' DESC, "
                          "kind='suggestion', position, name COLLATE NOCASE", tuple(kinds))
        else:
            rows = self.q("SELECT * FROM playlists ORDER BY position, name COLLATE NOCASE")
        return [Playlist(**dict(r)) for r in rows]

    def playlist(self, pid: str) -> Playlist | None:
        rows = self.q("SELECT * FROM playlists WHERE id=?", (pid,))
        if not rows:
            return None
        p = Playlist(**dict(rows[0]))
        p.track_ids = [r["track_id"] for r in self.q("SELECT track_id FROM playlist_items WHERE playlist_id=? ORDER BY pos", (pid,))]
        return p

    def playlist_tracks(self, pid: str) -> list[Track]:
        rows = self.q("SELECT t.* FROM playlist_items i JOIN tracks t ON t.id=i.track_id WHERE i.playlist_id=? ORDER BY i.pos", (pid,))
        return [Track(**dict(r)) for r in rows]

    # ---- devices ----

    def add_device(self, user: str, password: str, name: str) -> None:
        self.x("INSERT OR REPLACE INTO devices (user, password, name, created_at) VALUES (?,?,?,?)",
               (user, password, name, time.time()))

    def device(self, user: str):
        rows = self.q("SELECT * FROM devices WHERE user=?", (user,))
        return dict(rows[0]) if rows else None

    def devices(self) -> list[dict]:
        return [dict(r) for r in self.q("SELECT * FROM devices ORDER BY created_at")]

    def remove_device(self, user: str) -> None:
        self.x("DELETE FROM devices WHERE user=?", (user,))

    def seen(self, user: str) -> None:
        self.x("UPDATE devices SET last_seen=? WHERE user=?", (time.time(), user))

    # ---- small values ----

    def get(self, key: str, default: str = "") -> str:
        rows = self.q("SELECT value FROM kv WHERE key=?", (key,))
        return rows[0]["value"] if rows else default

    def put(self, key: str, value: str) -> None:
        self.x("INSERT OR REPLACE INTO kv VALUES (?,?)", (key, str(value)))
