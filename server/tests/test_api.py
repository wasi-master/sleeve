"""The Subsonic side, against a made-up library: no network."""
import hashlib

import pytest

from sleeve_helper.config import Settings
from sleeve_helper.sources.base import RemoteList, Source, split_video_title, big_thumb
from sleeve_helper.store import Store, Track


class FakeSource(Source):
    key, name = "ytmusic", "Fake"

    def __init__(self):
        self.lists = []

    def connected(self):
        return True

    def library(self):
        return self.lists


class NoDownloads:
    def want(self, tid, priority=2):
        self.wanted = getattr(self, "wanted", []) + [tid]

    def drop_background(self):
        pass

    def status(self, tid):
        from sleeve_helper.jobs import Live
        return Live("queued"), 3

    def summary(self):
        return {"active": [], "waiting": 0, "done": 0, "failed": 0, "ffmpeg": True}


def song(i, album="Album A", artist="Artist A", n=0):
    return Track(id=f"yt_{i}", source="ytmusic", title=f"Song {i}", artist=artist, album=album, album_artist=artist,
                 track_no=n, duration=200, audio_url=f"https://music.youtube.com/watch?v={i}")


@pytest.fixture
def env(tmp_path, monkeypatch):
    monkeypatch.setenv("SLEEVE_HELPER_HOME", str(tmp_path))
    from sleeve_helper.api import Api
    from sleeve_helper.sync import Syncer
    s = Settings(tmp_path)
    s.update(mirror=False, suggestions=False, sync_hours=0)
    s.update_source("ytmusic", enabled=True)
    store = Store(tmp_path / "lib.db")
    src = FakeSource()
    dl = NoDownloads()
    syncer = Syncer(store, s, dl, {"ytmusic": src})
    api = Api(store, s, dl, syncer, {"ytmusic": src})
    pw = api.pair(s["pair_code"], "Kindle")
    auth = {"u": pw["user"], "s": "salt1", "t": hashlib.md5((pw["password"] + "salt1").encode()).hexdigest()}
    return api, src, syncer, store, auth


def body(rep):
    return rep.body["subsonic-response"]


def test_pairing_code_works_once(env):
    api, *_ = env
    from sleeve_helper.api import ApiError
    with pytest.raises(ApiError):
        api.pair("000000" if api.settings["pair_code"] != "000000" else "111111", "x")


def test_library_lists(env):
    api, src, syncer, store, auth = env
    src.lists = [RemoteList("LM", "Liked", "liked", [song(1, n=2), song(2, n=1), song(3, "Album B", "Artist B")]),
                 RemoteList("PL1", "Road trip", "playlist", [song(3, "Album B", "Artist B"), song(4, "Album C")])]
    syncer.run()
    assert body(api.handle_rest("ping", auth))["status"] == "ok"
    albums = body(api.handle_rest("getAlbumList2", {**auth, "size": "10"}))["albumList2"]["album"]
    assert [a["name"] for a in albums] == ["Album A", "Album B", "Album C"]
    al = body(api.handle_rest("getAlbum", {**auth, "id": albums[0]["id"]}))["album"]
    assert [s["title"] for s in al["song"]] == ["Song 2", "Song 1"]       # track order
    songs = body(api.handle_rest("search3", {**auth, "query": "", "songCount": "500", "albumCount": "0"}))
    assert len(songs["searchResult3"]["song"]) == 4
    pls = body(api.handle_rest("getPlaylists", auth))["playlists"]["playlist"]
    assert [(p["name"], p["songCount"], p["sleeve"]["kind"]) for p in pls] == [("Liked", 3, "liked"), ("Road trip", 2, "playlist")]
    pl = body(api.handle_rest("getPlaylist", {**auth, "id": pls[1]["id"]}))["playlist"]
    assert [e["id"] for e in pl["entry"]] == ["yt_3", "yt_4"]


def test_unlike_leaves_library_and_failed_sign_in_keeps_it(env):
    api, src, syncer, store, auth = env
    src.lists = [RemoteList("LM", "Liked", "liked", [song(1), song(2)])]
    syncer.run()
    src.lists = [RemoteList("LM", "Liked", "liked", [song(1)])]
    syncer.run()
    assert [t.id for t in store.tracks("in_library=1")] == ["yt_1"]

    from sleeve_helper.sources.base import SourceError
    def broken():
        raise SourceError("Sign in again")
    src.library = broken
    syncer.run()
    assert [t.id for t in store.tracks("in_library=1")] == ["yt_1"]
    assert syncer.errors["ytmusic"] == "Sign in again"


def test_prepare_reports_queue(env):
    api, src, syncer, store, auth = env
    store.upsert_track(song(9))
    r = api.handle_sleeve("prepare", {**auth, "id": "yt_9"}, {}).body
    assert r["state"] == "queued" and r["ahead"] == 3 and "3 songs ahead" in r["text"]
    assert api.handle_sleeve("prepare", {"u": auth["u"], "p": "wrong", "id": "yt_9"}, {}).status == 400


def test_bad_password(env):
    api, *_ , auth = env
    assert body(api.handle_rest("ping", {"u": auth["u"], "p": "nope"}))["status"] == "failed"


def test_titles():
    assert split_video_title("Queen - Bohemian Rhapsody (Official Video)", "Queen Official") == ("Queen", "Bohemian Rhapsody")
    assert split_video_title("Bohemian Rhapsody", "Queen - Topic") == ("Queen", "Bohemian Rhapsody")
    assert big_thumb("https://x/abc=w60-h60-l90-rj") == "https://x/abc=w544-h544-l90-rj"


def test_failed_song_is_not_retried_at_once(tmp_path):
    """A song that failed (YouTube refusing, say) answers "failed" for a while
    instead of starting again on every poll from the Kindle."""
    from sleeve_helper.jobs import Downloader, Live
    from sleeve_helper.store import Store, Track
    import time as _t
    st = Store(tmp_path / "db")
    st.upsert_track(Track(id="yt_x", source="ytmusic", title="X", artist="A", audio_url="https://music.youtube.com/watch?v=x"))
    d = Downloader.__new__(Downloader)
    import threading, itertools
    d.store, d.cv, d.live, d.queued, d.heap, d.seq = st, threading.Condition(), {}, {}, [], itertools.count()
    d.live["yt_x"] = Live("failed", error="Sign in to confirm you're not a bot", ended=_t.time())
    live = d.want("yt_x")
    assert live.stage == "failed" and not d.queued


def test_phone_reaches_settings_only_with_the_key(tmp_path, monkeypatch):
    """On the Kindle, a phone gets the settings page through the key shown on
    the Kindle screen, then a cookie. Without it: refused."""
    import threading, urllib.request, urllib.error, http.cookiejar
    from sleeve_helper.__main__ import build
    from sleeve_helper.config import Settings
    from sleeve_helper.server import serve
    monkeypatch.setenv("SLEEVE_HELPER_HOME", str(tmp_path))
    st = Settings(tmp_path)
    st.update(phone_key="abc234", port=0)
    store, sources, dl, syncer, api, web = build(st)
    srv = serve(api, web, 0, "127.0.0.1")
    port = srv.server_address[1]
    # a request that isn't "localhost" by name stands in for another device
    base = f"http://127.0.0.2:{port}" if False else f"http://127.0.0.1:{port}"
    def get(url, opener=urllib.request.build_opener(), host="kindle.lan"):
        req = urllib.request.Request(url, headers={"Host": host})
        try:
            return opener.open(req, timeout=5).status
        except urllib.error.HTTPError as e:
            return e.code
    assert get(base + "/") == 403
    assert get(base + "/?key=wrong") == 403
    jar = http.cookiejar.CookieJar()
    op = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(jar))
    assert get(base + "/?key=abc234", op) == 200   # redirected to / with the cookie
    import http.client
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    c.request("GET", "/?key=abc234", headers={"Host": "kindle.lan"})
    assert "SameSite=Lax" in c.getresponse().getheader("Set-Cookie")   # Strict is lost when the camera opens the link
    srv.shutdown()


def test_cookies_file_needs_a_youtube_sign_in(tmp_path):
    from sleeve_helper.sources.youtube import file_cookie_header
    from sleeve_helper.sources.base import SourceError
    import pytest
    p = tmp_path / "c.txt"
    p.write_text("# Netscape HTTP Cookie File\n.example.com\tTRUE\t/\tTRUE\t0\tfoo\tbar\n")
    with pytest.raises(SourceError):
        file_cookie_header(p)
    p.write_text("# Netscape HTTP Cookie File\n.youtube.com\tTRUE\t/\tTRUE\t0\tSAPISID\txyz\n")
    assert "__Secure-3PAPISID=xyz" in file_cookie_header(p)


def test_match_prefers_the_same_song():
    from sleeve_helper.match import score, GOOD
    from sleeve_helper.store import Track
    want = Track(id="sp_1", source="spotify", title="Get Lucky (feat. Pharrell Williams)", artist="Daft Punk, Pharrell Williams",
                 duration=369)
    right = Track(id="yt_a", source="ytmusic", title="Get Lucky", artist="Daft Punk", duration=368)
    cover = Track(id="yt_b", source="ytmusic", title="Get Lucky (Piano Cover)", artist="Some Pianist", duration=200)
    assert score(want, right) >= GOOD > score(want, cover)


def test_spotify_export_is_read(tmp_path):
    import json, zipfile
    from sleeve_helper.sources.spotify import Spotify
    z = tmp_path / "my_spotify_data.zip"
    with zipfile.ZipFile(z, "w") as f:
        f.writestr("Spotify Account Data/YourLibrary.json", json.dumps({"tracks": [
            {"artist": "Daft Punk", "album": "Discovery", "track": "One More Time", "uri": "spotify:track:abc"}]}))
        f.writestr("Spotify Account Data/Playlist1.json", json.dumps({"playlists": [{"name": "Run", "items": [
            {"track": {"trackName": "Harder", "artistName": "Daft Punk", "albumName": "Discovery", "trackUri": "spotify:track:def"}}]}]}))
    lists = Spotify({"export_file": str(z)}).library()
    assert [l.name for l in lists] == ["Liked on Spotify", "Run"]
    assert lists[0].tracks[0].id == "sp_abc" and lists[1].tracks[0].title == "Harder"
