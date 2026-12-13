"""The helper's API: the parts of Subsonic that Sleeve (and most Subsonic apps)
use, plus /sleeve/info|hello|pair|prepare|status|sync|search|radio."""
from __future__ import annotations

import hashlib
import os
import json
import re
import logging
import secrets
import threading
import time
from pathlib import Path
from urllib.parse import quote

import requests

from .config import VERSION
from .jobs import NOW, SOON, covers_dir, read_skip
from .store import LIBRARY_KINDS, Store, Track, album_id

log = logging.getLogger("sleeve.api")

API_VERSION = "1.16.1"
MIME = {"m4a": "audio/mp4", "mp3": "audio/mpeg", "opus": "audio/ogg", "ogg": "audio/ogg"}
STAGE_TEXT = {
    "queued": "Waiting its turn", "waiting": "Waiting its turn", "starting": "Starting", "matching": "Finding it on YouTube Music",
    "checking": "Looking up the non-music parts",
    "downloading": "Downloading", "cutting": "Cutting out the non-music parts", "converting": "Converting",
    "tagging": "Adding the cover", "ready": "Ready", "failed": "Couldn't get this song", "none": "Not downloaded",
}


# Running on the Kindle itself (sleeve starts it with this set)
LOCAL = os.environ.get("SLEEVE_HELPER_LOCAL") == "1"

class ApiError(Exception):
    def __init__(self, code: int, message: str, http: int = 200):
        super().__init__(message)
        self.code, self.message, self.http = code, message, http


class Reply:
    """What a handler returns: JSON, a file, or raw bytes."""
    def __init__(self, body=None, file: Path | None = None, data: bytes | None = None, mime: str = "application/json",
                 status: int = 200, cookie: str = ""):
        self.body, self.file, self.data, self.mime, self.status = body, file, data, mime, status
        self.cookie = cookie


def ok(**payload) -> Reply:
    resp = {"status": "ok", "version": API_VERSION, "type": "sleeve-helper", "serverVersion": VERSION,
            "openSubsonic": True}
    resp.update(payload)
    return Reply({"subsonic-response": resp})


def fail(code: int, message: str) -> Reply:
    return Reply({"subsonic-response": {"status": "failed", "version": API_VERSION, "type": "sleeve-helper",
                                        "serverVersion": VERSION, "openSubsonic": True,
                                        "error": {"code": code, "message": message}}})


class Api:
    def __init__(self, store: Store, settings, downloader, syncer, sources):
        self.store = store
        self.settings = settings
        self.dl = downloader
        self.syncer = syncer
        self.sources = sources
        self.pair_fails: list[float] = []
        self.lock = threading.Lock()

    # ------------------------------------------------------------------ auth

    def check_auth(self, q: dict) -> str:
        user = q.get("u", "")
        dev = self.store.device(user) if user else None
        if not dev:
            raise ApiError(40, "Wrong username or password")
        pw = dev["password"]
        if "t" in q and "s" in q:
            good = secrets.compare_digest(hashlib.md5((pw + q["s"]).encode()).hexdigest().encode(), q["t"].lower().encode())
        else:
            p = q.get("p", "")
            if p.startswith("enc:"):
                try:
                    p = bytes.fromhex(p[4:]).decode()
                except ValueError:
                    p = ""
            good = secrets.compare_digest(p.encode(), pw.encode())
        if not good:
            raise ApiError(40, "Wrong username or password")
        self.store.seen(user)
        return user

    def hello(self, device: str) -> dict:
        """Shows the pairing code on the computer, at most every 20 seconds."""
        with self.lock:
            now = time.time()
            if now - getattr(self, "last_hello", 0) < 20:
                return {"shown": False}
            self.last_hello = now
        if LOCAL:
            return {"shown": False}
        from .notify import show_code
        log.info("%s wants to connect: code %s", device[:40], self.settings["pair_code"])
        show_code(self.settings["pair_code"], device[:40], f"http://localhost:{self.settings['port']}/")
        return {"shown": True}

    def pair(self, code: str, device_name: str) -> dict:
        with self.lock:
            now = time.time()
            self.pair_fails = [t for t in self.pair_fails if now - t < 60]
            if len(self.pair_fails) >= 5:
                raise ApiError(41, "Too many wrong codes. Wait a minute.", 429)
            if not secrets.compare_digest(code.strip().encode(), self.settings["pair_code"].encode()):
                self.pair_fails.append(now)
                raise ApiError(40, "That code isn't right", 403)
            user = "kindle-" + secrets.token_hex(3)
            pw = secrets.token_urlsafe(18)
            self.store.add_device(user, pw, device_name or "Kindle")
            from .config import new_pair_code
            self.settings.update(pair_code=new_pair_code())   # one code, one device
            log.info("paired %s (%s)", device_name, user)
            return {"user": user, "password": pw, "name": self.settings.display_name}

    # ------------------------------------------------------------- subsonic

    def song(self, t: Track) -> dict:
        aid = t.album_id
        d = {"id": t.id, "parent": aid, "isDir": False, "title": t.title, "album": t.album or t.title,
             "artist": t.artist, "displayAlbumArtist": t.album_artist or t.artist, "albumId": aid, "artistId": artist_id(t.album_artist or t.artist), "coverArt": aid,
             "duration": int(t.duration), "suffix": t.suffix or "m4a",
             "contentType": MIME.get(t.suffix or "m4a", "audio/mp4"), "type": "music", "isVideo": False,
             "bitRate": 128 if (t.suffix or "m4a") in ("m4a", "opus") else 192,
             "path": f"{t.album_artist or t.artist}/{t.album}/{t.title}.{t.suffix or 'm4a'}"}
        if t.year:
            d["year"] = t.year
        if t.track_no:
            d["track"] = t.track_no
        if t.disc_no:
            d["discNumber"] = t.disc_no
        if t.size:
            d["size"] = t.size
        d["sleeve"] = {"source": t.source, "state": t.state, "inLibrary": bool(t.in_library),
                       "match": round(t.match_score, 2)}
        return d

    def albums(self, query: str = "", offset: int = 0, size: int = 50) -> list[dict]:
        where, args = "in_library=1", []
        if query:
            where += " AND (album LIKE ? OR album_artist LIKE ? OR artist LIKE ?)"
            args = [f"%{query}%"] * 3
        rows = self.store.q(
            f"SELECT CASE WHEN album='' THEN title ELSE album END AS name, "
            f"CASE WHEN album_artist='' THEN artist ELSE album_artist END AS aart, "
            f"MIN(NULLIF(year,0)) AS year, COUNT(*) AS n, SUM(duration) AS dur, MIN(added_at) AS added "
            f"FROM tracks WHERE {where} GROUP BY name COLLATE NOCASE, aart COLLATE NOCASE "
            f"ORDER BY name COLLATE NOCASE LIMIT ? OFFSET ?", (*args, size, offset))
        out = []
        for r in rows:
            aid = album_id(r["name"], r["aart"])
            a = {"id": aid, "name": r["name"], "title": r["name"], "artist": r["aart"], "artistId": artist_id(r["aart"]),
                 "coverArt": aid, "songCount": r["n"], "duration": int(r["dur"] or 0),
                 "created": iso(r["added"])}
            if r["year"]:
                a["year"] = r["year"]
            out.append(a)
        return out

    def album_tracks(self, aid: str) -> list[Track]:
        # album ids are hashes; find the songs by recomputing over the candidates
        order = "disc_no, track_no, title COLLATE NOCASE"
        found = [t for t in self.store.tracks("in_library=1", order=order) if t.album_id == aid]
        return found or [t for t in self.store.tracks("in_library=0", order=order) if t.album_id == aid]

    def handle_rest(self, method: str, q: dict) -> Reply:
        method = method.removesuffix(".view")
        try:
            if method == "ping":
                self.check_auth(q)
                return ok()
            self.check_auth(q)
            fn = getattr(self, "r_" + method, None)
            if not fn:
                return fail(0, f"{method} isn't something this helper does")
            return fn(q)
        except ApiError as e:
            return fail(e.code, e.message)

    def r_getLicense(self, q):
        return ok(license={"valid": True})

    def r_getMusicFolders(self, q):
        return ok(musicFolders={"musicFolder": [{"id": 1, "name": "Library"}]})

    def r_getOpenSubsonicExtensions(self, q):
        return ok(openSubsonicExtensions=[{"name": "sleeve", "versions": [1]}])

    def r_getAlbumList2(self, q):
        size, offset = int(q.get("size", 10)), int(q.get("offset", 0))
        kind = q.get("type", "alphabeticalByName")
        albums = self.albums(offset=0 if kind in ("newest", "recent", "random") else offset, size=100000 if kind in ("newest", "recent", "random") else size)
        if kind in ("newest", "recent"):
            albums.sort(key=lambda a: a.get("created", ""), reverse=True)
            albums = albums[offset:offset + size]
        elif kind == "random":
            import random
            random.shuffle(albums)
            albums = albums[:size]
        return ok(albumList2={"album": albums})

    r_getAlbumList = r_getAlbumList2

    def r_getAlbum(self, q):
        aid = q.get("id", "")
        songs = self.album_tracks(aid)
        if not songs:
            return fail(70, "That album isn't here")
        first = songs[0]
        name = first.album or first.title
        aart = first.album_artist or first.artist
        return ok(album={"id": aid, "name": name, "artist": aart, "artistId": artist_id(aart), "coverArt": aid,
                         "songCount": len(songs), "duration": int(sum(t.duration for t in songs)),
                         "year": first.year or None, "song": [self.song(t) for t in songs]})

    def r_getSong(self, q):
        t = self.store.track(q.get("id", ""))
        if not t:
            return fail(70, "That song isn't here")
        return ok(song=self.song(t))

    def r_search3(self, q):
        query = (q.get("query") or "").strip().strip('"')
        sc, so = int(q.get("songCount", 20)), int(q.get("songOffset", 0))
        ac, ao = int(q.get("albumCount", 20)), int(q.get("albumOffset", 0))
        result = {}
        if query in ("", "*"):
            songs = self.store.tracks("in_library=1", limit=sc, offset=so, order="album COLLATE NOCASE, disc_no, track_no, title")
            result["song"] = [self.song(t) for t in songs]
            if ac:
                result["album"] = self.albums(offset=ao, size=ac)
        else:
            like = f"%{query}%"
            if sc:
                songs = self.store.tracks("in_library=1 AND (title LIKE ? OR artist LIKE ? OR album LIKE ?)",
                                          (like, like, like), limit=sc, offset=so)
                result["song"] = [self.song(t) for t in songs]
            if ac:
                result["album"] = self.albums(query, ao, ac)
            if int(q.get("artistCount", 0)):
                result["artist"] = [a for a in self.artists() if query.lower() in a["name"].lower()][:int(q["artistCount"])]
        return ok(searchResult3=result)

    def artists(self) -> list[dict]:
        rows = self.store.q("SELECT CASE WHEN album_artist='' THEN artist ELSE album_artist END AS a, "
                            "COUNT(DISTINCT album) AS n FROM tracks WHERE in_library=1 GROUP BY a COLLATE NOCASE "
                            "ORDER BY a COLLATE NOCASE")
        return [{"id": artist_id(r["a"]), "name": r["a"], "albumCount": r["n"]} for r in rows if r["a"]]

    def r_getArtists(self, q):
        idx = {}
        for a in self.artists():
            k = a["name"][:1].upper() if a["name"][:1].isalpha() else "#"
            idx.setdefault(k, []).append(a)
        return ok(artists={"ignoredArticles": "", "index": [{"name": k, "artist": v} for k, v in sorted(idx.items())]})

    def r_getArtist(self, q):
        aid = q.get("id", "")
        name = next((a["name"] for a in self.artists() if a["id"] == aid), None)
        if name is None:
            return fail(70, "That artist isn't here")
        albums = [a for a in self.albums(size=100000) if a["artist"].lower() == name.lower()]
        return ok(artist={"id": aid, "name": name, "albumCount": len(albums), "album": albums})

    def r_getPlaylists(self, q):
        out = []
        for p in self.store.playlists():
            if p.kind == "search":
                continue
            out.append(self._playlist_head(p))
        return ok(playlists={"playlist": out})

    def _playlist_head(self, p) -> dict:
        rows = self.store.q("SELECT COUNT(*) AS n, SUM(t.duration) AS d FROM playlist_items i JOIN tracks t "
                            "ON t.id=i.track_id WHERE i.playlist_id=?", (p.id,))
        return {"id": p.id, "name": p.name, "songCount": rows[0]["n"], "duration": int(rows[0]["d"] or 0),
                "coverArt": p.id, "owner": p.source, "public": False, "created": iso(p.updated_at),
                "changed": iso(p.updated_at), "comment": p.kind,
                "sleeve": {"kind": p.kind, "source": p.source}}

    def r_getPlaylist(self, q):
        p = self.store.playlist(q.get("id", ""))
        if not p:
            return fail(70, "That playlist isn't here")
        head = self._playlist_head(p)
        head["entry"] = [self.song(t) for t in self.store.playlist_tracks(p.id)]
        return ok(playlist=head)

    def r_getStarred2(self, q):
        liked = [p for p in self.store.playlists(["liked"])]
        songs, seen = [], set()
        for p in liked:
            for t in self.store.playlist_tracks(p.id):
                if t.id not in seen:
                    seen.add(t.id)
                    songs.append(self.song(t))
        return ok(starred2={"song": songs})

    def r_getCoverArt(self, q):
        cid = q.get("id", "")
        # the key names a file below; a playlist id can hold anything its service put in it
        url, key = "", cid if re.fullmatch(r"[\w\-]{1,120}", cid) else "x_" + hashlib.sha1(cid.encode()).hexdigest()
        if cid.startswith("al_"):
            songs = [t for t in self.album_tracks(cid) if t.cover_url]
            url = songs[0].cover_url if songs else ""
        elif cid.startswith("pl_"):
            p = self.store.playlist(cid)
            url = p.cover_url if p else ""
        else:
            t = self.store.track(cid)
            if t:
                url, key = t.cover_url, t.album_id
        path = covers_dir(self.settings) / f"{key}.jpg"
        if not path.exists():
            if not url:
                return Reply(status=404, data=b"", mime="text/plain")
            try:
                r = requests.get(url, timeout=20)
                r.raise_for_status()
            except requests.RequestException:
                return Reply(status=502, data=b"", mime="text/plain")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(r.content)
        return Reply(file=path, mime="image/jpeg")

    def r_stream(self, q):
        tid = q.get("id", "")
        t = self.store.track(tid)
        if not t:
            return fail(70, "That song isn't here")
        if not (t.state == "ready" and t.file and Path(t.file).exists()):
            # A plain Subsonic app just waits. Sleeve asks /sleeve/prepare first, so it can show progress.
            self.dl.want(tid, NOW)
            deadline = time.time() + 600
            while time.time() < deadline:
                live, _ = self.dl.status(tid)
                if live.stage == "ready":
                    break
                if live.stage == "failed":
                    return fail(70, live.error or "Couldn't get this song")
                time.sleep(0.5)
            t = self.store.track(tid)
            if not (t and t.file and Path(t.file).exists()):
                return fail(70, "The song took too long")
        if self.settings.host:
            os.utime(t.file)      # played just now: last in line when space runs out
        return Reply(file=Path(t.file), mime=MIME.get(t.suffix, "application/octet-stream"))

    r_download = r_stream

    def r_scrobble(self, q):
        return ok()

    # --------------------------------------------------------------- sleeve

    def handle_sleeve(self, path: str, q: dict, body: dict) -> Reply:
        try:
            if path == "info":
                return Reply({"app": "sleeve-helper", "name": self.settings.display_name, "version": VERSION,
                              "port": self.settings["port"], "id": self.settings["id"], "pairing": "code",
                              "away": self.settings.away_url})
            if path == "hello":   # a Kindle picked this helper: put the code up on the screen here
                return Reply(self.hello(str(body.get("device") or q.get("device") or "A Kindle")))
            if path == "pair":
                return Reply(self.pair(str(body.get("code") or q.get("code") or ""),
                                       str(body.get("device") or q.get("device") or "Kindle")))
            self.check_auth(q)
            fn = getattr(self, "s_" + path, None)
            if not fn:
                raise ApiError(0, "Not found", 404)
            return Reply(fn(q))
        except ApiError as e:
            return Reply({"error": e.message, "code": e.code}, status=e.http if e.http != 200 else 400)

    def s_prepare(self, q) -> dict:
        """Get a song ready to play and say how it's going. Sleeve polls this every second."""
        tid = q.get("id", "")
        t = self.store.track(tid)
        if not t:
            raise ApiError(70, "That song isn't here", 404)
        prio = SOON if q.get("soon") else NOW
        live = self.dl.want(tid, prio)
        live, ahead = self.dl.status(tid)
        t = self.store.track(tid)
        ready = live.stage == "ready" and t and t.file and Path(t.file).exists()
        stage = "ready" if ready else live.stage
        text = STAGE_TEXT.get(stage, stage)
        if stage == "queued" and ahead:
            text = f"Waiting for {ahead} song{'s' if ahead != 1 else ''} ahead of it"
        elif stage in ("downloading", "cutting") and live.pct:
            text += f" · {int(live.pct)}%"
        return {"id": tid, "state": stage, "pct": round(live.pct), "ahead": ahead, "text": text,
                "error": live.error if stage == "failed" else "", "suffix": t.suffix if t else "m4a",
                "size": t.size if ready else 0,
                # parts to skip while playing (cut out already when the helper has ffmpeg)
                "skip": read_skip(t.file) if ready else [],
                # on the Kindle itself the file is already here: no second copy
                "file": t.file if ready and LOCAL else ""}

    def s_status(self, q) -> dict:
        lib = self.store.q("SELECT COUNT(*) AS n, SUM(state='ready') AS r FROM tracks WHERE in_library=1")[0]
        sources = []
        for key, src in self.sources.items():
            cfg = self.settings.source(key)
            sources.append({"key": key, "name": src.name, "enabled": bool(cfg.get("enabled")),
                            "connected": src.connected(), "error": self.syncer.errors.get(key, "")})
        return {"name": self.settings.display_name, "version": VERSION, "songs": lib["n"] or 0,
                "ready": lib["r"] or 0, "mirror": bool(self.settings.get("mirror")),
                "onlineSearch": bool(self.settings.get("online_search")), "sync": self.syncer.status(),
                "jobs": self.dl.summary(), "sources": sources}

    def s_settings(self, q) -> dict:
        """The choices a Kindle may see and change (set=<key>&value=<number>). Sign-ins and folders stay on the settings page."""
        hosted, s = bool(self.settings.host), self.settings
        toggles = [("online_search", "Search YouTube Music", "From Sleeve's search"),
                   ("suggestions", "Quick picks and mixes", "Added to your playlists"),
                   ("sponsorblock", "Cut talking out of videos", "Uses SponsorBlock"),
                   ("youtube_all", "Videos that aren't music", "From your YouTube likes")]
        if not hosted and not LOCAL:
            toggles.append(("mirror", "Download my whole library", "To the computer"))
        key = q.get("set", "")
        if key:
            try:
                value = int(q.get("value", ""))
            except ValueError:
                raise ApiError(10, "Bad value")
            if key == "sync_hours":
                s.update(sync_hours=min(168, max(3 if hosted else 0, value)))
            elif key in [t[0] for t in toggles]:
                was = s.get(key)
                s.update(**{key: bool(value)})
                if key == "mirror" and value and not was:
                    self.syncer.queue_mirror()
                elif key == "mirror" and was and not value:
                    self.dl.drop_background()
            else:
                raise ApiError(10, "No such setting")
        return {"options": [{"key": k, "label": label, "sub": sub, "on": bool(s.get(k))} for k, label, sub in toggles],
                "sync_hours": int(float(s.get("sync_hours") or 0)), "can_stop": not hosted,
                "services": ", ".join(src.name for src in self.sources.values() if src.connected())}

    def s_sync(self, q) -> dict:
        return {"started": self.syncer.start()}

    def s_search(self, q) -> dict:
        """Your library first; then, if the setting is on, songs from YouTube Music."""
        query = (q.get("q") or "").strip()
        if not query:
            return {"library": [], "online": []}
        like = f"%{query}%"
        lib = self.store.tracks("in_library=1 AND (title LIKE ? OR artist LIKE ? OR album LIKE ?)", (like, like, like),
                                limit=int(q.get("count", 30)))
        online = []
        if self.settings.get("online_search") and q.get("online", "1") != "0":
            have = {t.id for t in lib}
            src = self.sources.get("ytmusic")
            try:
                found = src.search(query, limit=int(q.get("count", 20))) if src else []
            except Exception as e:
                log.warning("online search: %s", e)
                found = []
            ids = []
            for t in found:
                if t.id in have:
                    continue
                old = self.store.track(t.id)
                if not old:
                    self.store.upsert_track(t)
                ids.append(t.id)
            online = [self.song(self.store.track(i)) for i in ids]
            self._remember_search(query, ids)
        return {"library": [self.song(t) for t in lib], "online": online,
                "onlineOff": not self.settings.get("online_search")}

    def _remember_search(self, query: str, ids: list[str]):
        """The latest search is kept as a playlist, so its songs stay playable after the Kindle syncs."""
        from .store import Playlist
        self.store.save_playlist(Playlist(id="pl_search_last", source="search", name=f"Search: {query}",
                                          kind="search", track_ids=ids))

    def s_radio(self, q) -> dict:
        """A radio from one song, saved as a suggestion playlist."""
        from .store import Playlist
        t = self.store.track(q.get("id", "")) if q.get("id") else None
        src = self.sources.get("ytmusic")
        if not src:
            raise ApiError(70, "Radio needs YouTube Music", 404)
        if not t and q.get("q"):   # a song from elsewhere (a file on the Kindle): find it first
            try:
                found = src.search(q["q"], limit=1)
            except Exception as e:
                log.warning("radio lookup: %s", e)
                found = []
            if found:
                t = self.store.track(found[0].id) or found[0]
                if not self.store.track(t.id):
                    self.store.upsert_track(t)
        if not t:
            raise ApiError(70, "Couldn't find that song on YouTube Music", 404)
        songs = src.radio(t)
        for s in songs:
            if not self.store.track(s.id):
                self.store.upsert_track(s)
        pid = "pl_radio_" + t.id
        self.store.save_playlist(Playlist(id=pid, source="ytmusic", name=f"Radio: {t.title}", kind="suggestion",
                                          position=-1, cover_url=t.cover_url, track_ids=[s.id for s in songs]))
        p = self.store.playlist(pid)
        head = self._playlist_head(p)
        head["entry"] = [self.song(x) for x in self.store.playlist_tracks(pid)]
        return head


def artist_id(name: str) -> str:
    return "ar_" + hashlib.sha1(name.strip().lower().encode()).hexdigest()[:16]


def iso(ts: float) -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(ts or 0))
