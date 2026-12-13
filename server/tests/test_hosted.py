"""The way in from the internet, over real HTTP the way a proxy would call it. No internet."""
import http.client
import json
import re
from urllib.parse import quote, urlencode

import pytest

from sleeve_helper.accounts import Accounts, Limiter
from sleeve_helper.hub import Hub, check_public_url
from sleeve_helper.portal import client_ip, serve_hosted, trusted_nets
from sleeve_helper.store import Playlist, Track

URL = "https://music.example.com"
PW = "correct horse battery"
SIGN_IN = 'action="/login"'


class Client:
    def __init__(self, port, ip="203.0.113.5"):
        self.port, self.ip, self.cookie = port, ip, ""

    def ask(self, method, path, form=None, js=None, headers=None, raw=None):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        h = {"Host": "music.example.com", "X-Forwarded-For": self.ip, "X-Forwarded-Proto": "https", "Origin": URL}
        if self.cookie:
            h["Cookie"] = self.cookie
        body = raw
        if form is not None:
            body, h["Content-Type"] = urlencode(form), "application/x-www-form-urlencoded"
        if js is not None:
            body, h["Content-Type"] = json.dumps(js), "application/json"
        h.update(headers or {})
        c.request(method, path, body, {k: v for k, v in h.items() if v is not None})
        r = c.getresponse()
        r.text = r.read().decode("utf-8", "replace")
        if r.getheader("Set-Cookie"):
            self.cookie = r.getheader("Set-Cookie").split(";")[0]
        c.close()
        return r

    def get(self, path, **kw):
        return self.ask("GET", path, **kw)

    def post(self, path, form=None, **kw):
        return self.ask("POST", path, form, **kw)


@pytest.fixture
def site(tmp_path, monkeypatch):
    monkeypatch.setenv("SLEEVE_HELPER_HOME", str(tmp_path))
    hub = Hub(tmp_path / "hosted")
    hub.configure(public_url=URL, name="Our music", accounts=True)
    srv = serve_hosted(hub, 0)
    yield hub, srv.server_address[1]
    srv.shutdown()


def join(hub, port, name, kind="join"):
    c = Client(port)
    r = c.post("/join", {"t": hub.accounts.invite(kind), "name": name, "password": PW})
    assert r.status == 303, r.text
    return c, hub.accounts.by_name(name)["uid"]


def kindle(c, port):
    return kindle_named(c, port, "Our music")


def kindle_named(c, port, server):
    """The whole connection: the Kindle asks, its owner approves, the Kindle collects."""
    k = Client(port, "198.51.100.9")
    start = json.loads(k.post("/sleeve/link/start", js={"device": "Sleeve on Kindle"}).text)
    assert json.loads(k.post("/sleeve/link/poll", js={"poll": start["poll"]}).text) == {"state": "waiting"}
    assert "Sleeve on Kindle" in c.get("/link?code=" + start["code"]).text
    assert c.post("/link", {"code": start["code"], "allow": "1"}).status == 303
    got = json.loads(k.post("/sleeve/link/poll", js={"poll": start["poll"]}).text)
    assert got["state"] == "ok" and got["name"] == server
    return k, urlencode({"u": got["user"], "p": got["password"], "f": "json"})


def give(hub, uid, tid, title, tmp=None):
    st = hub.person(uid).store
    st.upsert_track(Track(id=tid, source="ytmusic", title=title, artist="A", audio_url="https://www.youtube.com/watch?v=" + tid))
    st.save_playlist(Playlist(id="pl_x", source="ytmusic", name="Mine", kind="playlist", track_ids=[tid]))
    st.refresh_library_flags()


def test_people_are_kept_apart(site):
    hub, port = site
    a, ua = join(hub, port, "Ana")
    b, ub = join(hub, port, "Ben")
    give(hub, ua, "yt_a", "Ana's song")
    give(hub, ub, "yt_b", "Ben's song")
    ka, qa = kindle(a, port)
    kb, qb = kindle(b, port)
    search = "/rest/search3?query=&songCount=50&"
    assert "Ana's song" in ka.get(search + qa).text and "Ben's song" not in ka.get(search + qa).text
    assert "Ben's song" in kb.get(search + qb).text and "Ana's song" not in kb.get(search + qb).text
    assert '"failed"' in ka.get("/rest/getSong?id=yt_b&" + qa).text
    assert json.loads(ka.get("/sleeve/status?" + qa).text)["songs"] == 1
    # Ben can't drop Ana's Kindle
    user = hub.person(ua).store.devices()[0]["user"]
    b.post("/kindles/remove", {"user": user})
    assert '"ok"' in ka.get("/rest/ping?" + qa).text
    a.post("/kindles/remove", {"user": user})
    assert '"failed"' in ka.get("/rest/ping?" + qa).text
    assert ka.get("/sleeve/status?" + qa).status == 401


def test_sign_ins_to_services_are_kept_apart(site):
    hub, port = site
    _, ua = join(hub, port, "Ana")
    _, ub = join(hub, port, "Ben")
    hub.person(ua).settings.update_source("spotify", enabled=True, token={"refresh_token": "ana"})
    _, uc = join(hub, port, "Cy")
    for uid in (ub, uc):
        s = hub.person(uid)
        assert not s.settings.source("spotify")["enabled"] and not s.sources["spotify"].cfg["token"]
        assert s.sources["youtube"].home == hub.folder(uid) != hub.folder(ua)


def test_nothing_opens_without_an_account(site):
    hub, port = site
    c = Client(port)
    for path in ("/", "/kindles", "/account", "/people", "/settings/status.json", "/settings/app.js"):
        assert SIGN_IN in c.get(path).text, path
    assert c.post("/settings/sync").status == 303 and not hub.loaded
    assert c.get("/sleeve/status?u=k-000000000000-00000000&p=x").status == 401
    assert c.get("/join?t=nope").status == 404
    assert c.post("/sleeve/pair", js={"code": "000000"}).status == 400
    assert c.post("/link", {"code": "BBBBBBBB", "allow": "1"}).text.count(SIGN_IN) == 1


def test_only_the_proxy_gets_in(site):
    hub, port = site
    c = Client(port)
    assert c.get("/", headers={"X-Forwarded-Proto": "http"}).status == 403
    assert c.get("/", headers={"Host": "evil.example"}).status == 421
    assert c.get("/rest/ping", headers={"X-Forwarded-Proto": None}).status == 403
    nets = trusted_nets(["10.0.0.0/24"])
    assert client_ip("203.0.113.7", "127.0.0.1", nets) is None
    assert client_ip("127.0.0.1", "6.6.6.6, 203.0.113.7", nets) == "203.0.113.7"       # the first is only a claim
    assert client_ip("127.0.0.1", "203.0.113.7, 10.0.0.4", nets) == "203.0.113.7"
    assert client_ip("::ffff:127.0.0.1", "2001:db8::1", nets) == "2001:db8::/64"


def test_forms_from_other_sites_are_refused(site):
    hub, port = site
    c, uid = join(hub, port, "Ana")
    for origin in ("https://evil.example", "null", None):
        assert c.post("/account/delete", {"old": PW}, headers={"Origin": origin}).status == 403
    assert hub.accounts.person(uid)


def test_sign_in_and_passwords(site):
    hub, port = site
    _, uid = join(hub, port, "Ana")
    c = Client(port)
    assert c.post("/login", {"name": "ana", "password": "wrong"}).status == 403
    r = c.post("/login", {"name": "ana", "password": PW, "after": "https://evil.example"})
    assert r.status == 303 and r.getheader("Location") == "/"
    cookie = r.getheader("Set-Cookie")
    assert all(w in cookie for w in ("__Host-", "Secure", "HttpOnly", "SameSite=Lax"))
    assert PW not in hub.accounts.person(uid)["password"]
    other = Client(port)
    other.post("/login", {"name": "Ana", "password": PW})
    assert c.post("/account/password", {"old": PW, "password": "another long one"}).status == 303
    assert SIGN_IN in other.get("/").text         # signed out everywhere else
    assert SIGN_IN not in c.get("/").text
    for _ in range(25):
        last = Client(port, "203.0.113.99").post("/login", {"name": "x", "password": "y"}).status
    assert last == 429


def test_invites_work_once(site):
    hub, port = site
    t = hub.accounts.invite()
    assert Client(port).post("/join", {"t": t, "name": "Ana", "password": "short"}).status == 400
    assert Client(port).post("/join", {"t": t, "name": "Ana", "password": PW}).status == 303
    assert Client(port).post("/join", {"t": t, "name": "Ben", "password": PW}).status == 404
    assert not hub.accounts.by_name("Ana")["admin"]


def test_admin_shuts_someone_out(site):
    hub, port = site
    boss, _ = join(hub, port, "Boss", "admin")
    ana, uid = join(hub, port, "Ana")
    k, q = kindle(ana, port)
    assert ana.get("/people").status == 404 and ana.post("/people/delete", {"uid": uid, "sure": "on"}).status == 404
    boss.post("/people/invite", {"note": "<b>Cy</b>"})
    page = boss.get("/people").text
    assert re.search(re.escape(URL) + r"/join\?t=[\w-]{20,}", page) and "<b>Cy" not in page
    boss.post("/people/disable", {"uid": uid})
    assert '"failed"' in k.get("/rest/ping?" + q).text
    assert SIGN_IN in ana.get("/").text
    boss.post("/people/enable", {"uid": uid})
    assert '"ok"' in k.get("/rest/ping?" + q).text
    folder = hub.folder(uid)
    boss.post("/people/delete", {"uid": uid, "sure": "on"})
    assert not folder.exists() and '"failed"' in k.get("/rest/ping?" + q).text


def test_link_codes(site):
    hub, port = site
    ana, uid = join(hub, port, "Ana")
    k = Client(port, "198.51.100.1")
    s = json.loads(k.post("/sleeve/link/start", js={"device": "<img src=x>"}).text)
    assert "<img" not in ana.get("/link?code=" + s["code"]).text
    ana.post("/link", {"code": s["code"], "allow": "0"})
    assert json.loads(k.post("/sleeve/link/poll", js={"poll": s["poll"]}).text) == {"state": "denied"}
    assert json.loads(k.post("/sleeve/link/poll", js={"poll": "nope"}).text) == {"state": "expired"}
    assert [k.post("/sleeve/link/start", js={}).status for _ in range(11)][-1] == 429
    s = hub.link_start("K", "x")
    for _ in range(20):
        hub.link_find(uid, "BBBBBBBB")
    assert hub.link_find(uid, s["code"]) is None       # too many guesses
    assert "code" in Client(port).get("/link?code=" + quote(s["code"])).text      # carried through sign-in


def test_the_servers_own_files_and_browsers_stay_out_of_reach(site, tmp_path):
    hub, port = site
    ana, uid = join(hub, port, "Ana")
    secret = tmp_path / "YourLibrary.json"
    secret.write_text('{"tracks":[{"artist":"a","track":"b","uri":"spotify:track:c"}]}')
    ana.post("/settings/spotify_export", {"path": str(secret)})
    ana.post("/settings/youtube", {"browser": "chrome"})
    ana.post("/settings/ytmusic", {"browser": "chrome"})
    ana.post("/settings/prefs", {"music_dir": "/etc", "name": "x", "mirror": "on", "sync_hours": "0"})
    s = hub.person(uid).settings
    assert not s.source("spotify")["enabled"] and not s.source("youtube")["enabled"] and not s.source("ytmusic")["enabled"]
    assert s.music_dir.is_relative_to(hub.folder(uid)) and not s.get("mirror") and s.get("sync_hours") == 3
    assert s.display_name == "Our music"
    page = ana.get("/").text
    assert "<select" not in page and "Music folder" not in page and "<script>" not in page
    k, q = kindle(ana, port)
    (hub.folder(uid) / "x.jpg").write_bytes(b"private")
    assert k.get("/rest/getCoverArt?id=../x&" + q).status == 404


def test_a_body_that_is_too_big_ends_the_connection(site):
    hub, port = site
    r = Client(port).post("/login", raw=b"x" * (70 << 10))
    assert r.status == 413 and r.getheader("Connection") == "close"
    assert Client(port).post("/login", headers={"Content-Length": "-1"}).status == 413


def test_songs_stay_within_the_share(site):
    import os
    hub, port = site
    hub.configure(quota_gb=3000 / (1 << 30))
    _, uid = join(hub, port, "Ana")
    p = hub.person(uid)
    for i in range(4):
        give(hub, uid, f"yt_{i}", f"S{i}")
        f = hub.folder(uid) / f"{i}.m4a"
        f.write_bytes(b"x" * 1000)
        os.utime(f, (1000 + i, 1000 + i))
        p.store.set_state(f"yt_{i}", "ready", file=str(f), size=1000)
    p.dl.trim("yt_3")
    assert [p.store.track(f"yt_{i}").state for i in range(4)] == ["none", "ready", "ready", "ready"]


def test_odd_input_from_services():
    from sleeve_helper.jobs import known_audio_host
    from sleeve_helper.server import no_secrets
    from sleeve_helper.sources.base import SourceError
    from sleeve_helper.sources.others import deezer_user_id
    from sleeve_helper.sources.spotify import Spotify, export_track
    assert re.fullmatch(r"sp_[0-9a-f]{22}", export_track("A", "B", "C", "spotify:track:../../../x").id)
    with pytest.raises(SourceError):
        deezer_user_id("http://169.254.169.254/?deezer.page.link")
    assert known_audio_host("https://music.youtube.com/watch?v=x") and not known_audio_host("https://youtube.com.evil.example/")
    assert not known_audio_host("http://127.0.0.1/youtube.com")
    sp = Spotify({})
    url = sp.auth_url("a" * 32, URL + "/settings/spotify/callback")
    assert "state=" in url
    with pytest.raises(SourceError):
        sp.finish_auth("code", "someone-elses")
    assert "hunter2" not in no_secrets('"GET /rest/ping?u=a&p=hunter2&t=hunter2 HTTP/1.1"')


def test_public_url():
    assert check_public_url("https://Music.example.com/") == "https://music.example.com"
    for bad in ("http://music.example.com", "music.example.com", "https://a.b/c", "https://u@a.b"):
        with pytest.raises(ValueError):
            check_public_url(bad)


def test_limiter():
    l = Limiter(2, 60)
    assert l.hit("a") and l.hit("a") and not l.hit("a") and l.full("a") and not l.full("b")


@pytest.fixture
def mine(tmp_path, monkeypatch):
    """One person's helper, with the way in from the internet on."""
    from sleeve_helper.__main__ import owner
    from sleeve_helper.config import Settings
    from sleeve_helper.hub import FrontDoor
    monkeypatch.setenv("SLEEVE_HELPER_HOME", str(tmp_path))
    settings = Settings(tmp_path)
    settings.update(mirror=False, name="Home")
    own = owner(settings)
    own.web.door = FrontDoor(Hub(tmp_path, own), port=0)
    yield own
    own.web.door.stop()


def test_one_owner_needs_only_a_password(mine):
    door = mine.web.door
    page = mine.web.handle("GET", "/", {}, {}).data.decode()
    assert "Away from home" in page and not door.on
    mine.web.handle("POST", "/settings/door", {"url": "http://nope", "password": PW}, {})
    mine.web.handle("POST", "/settings/door", {"url": URL, "password": "short"}, {})
    assert not door.on
    mine.web.handle("POST", "/settings/door", {"url": URL, "password": PW}, {})
    assert door.on
    c = Client(door.server.server_address[1])
    assert 'name="name"' not in c.get("/").text and "name=name" not in c.get("/").text
    assert c.post("/login", {"password": "wrong"}).status == 403
    assert c.post("/login", {"password": PW}).status == 303
    home = c.get("/").text
    assert "People" not in home and "Away from home" not in home and "Music folder" not in home
    assert c.get("/people").status == 404
    # no way to the computer's browsers or files, nor to the switch itself
    c.post("/settings/ytmusic", {"browser": "chrome"})
    c.post("/settings/door_off", {})
    c.post("/settings/prefs", {"music_dir": "/etc", "mirror": "on"})
    assert door.on and not mine.settings.source("ytmusic")["enabled"] and mine.settings.get("music_dir") == "" and mine.settings.get("mirror")
    c.post("/account/delete", {"old": PW})
    assert c.get("/kindles").status == 200


def test_a_kindle_paired_at_home_works_away(mine):
    door = mine.web.door
    info = lambda: mine.api.handle_sleeve("info", {}, {}).body
    assert info()["away"] == ""
    mine.web.handle("POST", "/settings/door", {"url": URL, "password": PW}, {})
    assert info()["away"] == URL
    got = mine.api.handle_sleeve("pair", {}, {"code": mine.settings["pair_code"], "device": "K"}).body
    k = Client(door.server.server_address[1])
    q = urlencode({"u": got["user"], "p": got["password"], "f": "json"})
    assert '"ok"' in k.get("/rest/ping?" + q).text
    assert json.loads(k.get("/sleeve/info").text)["id"] == info()["id"]
    assert '"failed"' in k.get("/rest/ping?" + urlencode({"u": got["user"], "p": "x", "f": "json"})).text
    mine.web.handle("POST", "/settings/door_off", {}, {})
    assert info()["away"] == "" and not door.on


def test_accounts_are_a_switch(mine):
    door = mine.web.door
    door.turn_on(URL, PW)
    port, hub = door.server.server_address[1], door.hub
    c = Client(port)
    c.post("/login", {"password": PW})
    t = hub.accounts.invite()
    assert Client(port).get("/join?t=" + t).status == 404
    assert c.post("/account/accounts", {"on": "1", "name": "Ana"}).getheader("Location") == "/people"
    ben = Client(port)
    assert ben.post("/join", {"t": t, "name": "Ben", "password": PW}).status == 303
    _, q = kindle_named(ben, port, "Home")
    assert "People" in c.get("/").text and "People" not in ben.get("/").text
    assert ben.post("/account/accounts", {"on": "0"}).status == 404 and hub.many
    uid = hub.accounts.by_name("Ben")["uid"]
    assert hub.person(hub.conf["owner"]) is mine and hub.person(uid).store is not mine.store
    c.post("/account/accounts", {"on": "0"})
    assert SIGN_IN in ben.get("/").text and '"failed"' in ben.get("/rest/ping?" + q).text
    assert Client(port).post("/login", {"password": PW}).status == 303


def test_a_kindle_changes_the_helpers_settings(site):
    hub, port = site
    a, ua = join(hub, port, "Ana")
    b, ub = join(hub, port, "Ben")
    k, q = kindle(a, port)
    got = json.loads(k.get("/sleeve/settings?" + q).text)
    assert "mirror" not in [o["key"] for o in got["options"]] and not got["can_stop"]
    got = json.loads(k.get("/sleeve/settings?set=suggestions&value=0&" + q).text)
    assert {o["key"]: o["on"] for o in got["options"]}["suggestions"] is False
    assert json.loads(k.get("/sleeve/settings?set=sync_hours&value=0&" + q).text)["sync_hours"] == 3
    assert hub.person(ub).settings["suggestions"] is True   # only Ana's
    for bad in ("mirror", "pair_code", "sources", "music_dir"):
        assert k.get(f"/sleeve/settings?set={bad}&value=1&" + q).status == 400
    assert k.get("/sleeve/settings?u=x&p=y").status == 401
