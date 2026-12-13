"""The settings page, at http://localhost:<port>/ on the computer running the
helper (or, when the helper runs on a Kindle, on a phone with the key shown
on the Kindle).

One card per music service, each saying whether it's connected and, if not,
the one thing to do next. Counts, the sync line and active downloads refresh
by themselves (status.json); source error pills appear on the next page load.
"""
from __future__ import annotations

import html
import json
import logging
import os
import re
import time
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

from .api import Reply
from .config import VERSION, lan_addresses
from .sources.base import SourceError
from .sources.youtube import BROWSERS, cookie_file, file_cookie_header

LOCAL = os.environ.get("SLEEVE_HELPER_LOCAL") == "1"

log = logging.getLogger("sleeve.web")

CSS = """
:root{--ink:#16140f;--mute:#6b665c;--line:#e4e0d6;--bg:#f5f3ee;--card:#fff;--ok:#1d7a3a;--bad:#b3261e}
*{box-sizing:border-box}html{-webkit-text-size-adjust:100%}
body{font:16px/1.5 -apple-system,"Segoe UI",Inter,system-ui,sans-serif;margin:0;background:var(--bg);color:var(--ink)}
main{max-width:820px;margin:0 auto;padding:36px 20px 90px}
nav{display:flex;gap:18px;flex-wrap:wrap;font-size:15px;margin:14px 0 22px;align-items:center}nav b{flex:1;font-weight:600}nav form{display:inline}
header{display:flex;justify-content:space-between;align-items:flex-end;gap:16px;flex-wrap:wrap;margin-bottom:8px}
h1{font:600 34px/1.1 Georgia,"Times New Roman",serif;margin:0}h2{font:600 21px/1.25 Georgia,serif;margin:0}
h3{font-size:13px;letter-spacing:.08em;text-transform:uppercase;color:var(--mute);margin:34px 0 10px}
p{margin:8px 0}.mute{color:var(--mute);font-size:14px}a{color:inherit}
.card{background:var(--card);border:1px solid var(--line);border-radius:16px;padding:20px 22px;margin:12px 0}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(340px,1fr));gap:12px;align-items:start}.grid .card{margin:0}
.top{display:flex;align-items:center;gap:12px}.top h2{flex:1}
.logo{width:40px;height:40px;flex:none}
.pill{font-size:13px;padding:3px 10px;border-radius:999px;border:1px solid var(--line);white-space:nowrap}
.pill.on{background:#e7f4ea;border-color:#b9dfc3;color:var(--ok)}.pill.bad{background:#fbe9e7;border-color:#f2c1bb;color:var(--bad)}
.pill.off{color:var(--mute)}
.stat{display:flex;gap:28px;flex-wrap:wrap;margin:4px 0}.stat b{display:block;font:600 26px/1.1 Georgia,serif}
.stat span{font-size:13px;color:var(--mute)}
.code{font:600 48px/1 ui-monospace,Menlo,monospace;letter-spacing:.16em;margin:6px 0 2px}
.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin:12px 0 4px}
button,.btn{font:inherit;font-size:15px;border:1.5px solid var(--ink);background:var(--ink);color:#fff;border-radius:999px;
  padding:7px 18px;cursor:pointer;text-decoration:none;display:inline-block}
button.ghost{background:transparent;color:var(--ink)}button.link{border:0;background:none;color:var(--mute);padding:4px 0;text-decoration:underline}
button:disabled{opacity:.45;cursor:default}
input[type=text],input[type=number],input[type=password],select,textarea{font:inherit;font-size:15px;padding:8px 11px;border:1px solid #c9c3b6;
  border-radius:10px;background:#fff;color:var(--ink);min-width:0}
input[type=text],input[type=password]{flex:1}textarea{width:100%;min-height:84px;font:13px ui-monospace,Menlo,monospace}
details{margin-top:10px}details>summary{cursor:pointer;font-weight:500;list-style:none}details>summary::-webkit-details-marker{display:none}
details>summary::before{content:"\\203A";display:inline-block;width:16px;transition:transform .15s}details[open]>summary::before{transform:rotate(90deg)}
ol{padding-left:20px;margin:8px 0}ol li{margin:4px 0}
.msg{border-radius:12px;padding:12px 16px;margin:16px 0;font-size:15px}.msg.ok{background:#e7f4ea;color:var(--ok)}.msg.bad{background:#fbe9e7;color:var(--bad)}
.err{color:var(--bad);font-size:14px}.err:empty{display:none}
label.t{display:flex;gap:12px;align-items:flex-start;padding:10px 0;border-top:1px solid var(--line)}label.t:first-of-type{border-top:0}
label.t input{margin-top:5px}label.t small{display:block;color:var(--mute);font-size:13px}
table{border-collapse:collapse;width:100%}td{padding:8px 4px;border-top:1px solid var(--line);font-size:14px;vertical-align:middle}
.bar{height:6px;background:#ece8df;border-radius:3px;overflow:hidden;min-width:80px}.bar i{display:block;height:6px;background:var(--ink)}
code{font-size:13px;background:#f0ede6;padding:1px 5px;border-radius:5px;word-break:break-all}
@media (max-width:520px){.code{font-size:38px}h1{font-size:28px}.grid{grid-template-columns:1fr}}
"""

JS = r"""const $=id=>document.getElementById(id);
function esc(s){return String(s).replace(/[&<>"]/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"})[c])}
async function tick(){
  try{
    const d=await (await fetch("/settings/status.json",{cache:"no-store"})).json();
    $("songs").textContent=d.songs;$("ready").textContent=d.ready;$("waiting").textContent=d.jobs.waiting;
    $("syncline").textContent=d.sync;$("syncbtn").disabled=d.syncing;
    $("active").innerHTML=d.jobs.active.length?"<table>"+d.jobs.active.map(j=>`<tr><td>${esc(j.title)}<div class=mute>${esc(j.artist)} · ${esc(j.stage)}</div></td>
      <td style="width:35%"><div class=bar><i style="width:${j.pct}%"></i></div></td></tr>`).join("")+"</table>":"";
  }catch(e){}
}
tick();setInterval(tick,2500);
for(const f of document.querySelectorAll("input[type=file][data-into]"))
  f.onchange=e=>{const x=e.target.files[0];if(x)x.text().then(t=>$(f.dataset.into).value=t)};
"""

# Only from the computer the helper runs on: they read its browsers and files, or decide who gets in.
HOST_ONLY = ("youtube", "newcode", "unpair", "door", "door_off")

# Line drawings of each service's mark, to tell the cards apart at a glance.
LOGOS = {
    "ytmusic": '<circle cx="20" cy="20" r="16"/><circle cx="20" cy="20" r="9"/><path d="M17.5 15.5v9l7-4.5z" fill="currentColor"/>',
    "youtube": '<rect x="5" y="10" width="30" height="20" rx="6"/><path d="M17 15.5v9l8-4.5z" fill="currentColor"/>',
    "spotify": '<circle cx="20" cy="20" r="16"/><path d="M11 15.5c6-2 12.5-1.5 18 1.5M12 20.5c5-1.5 10.5-1 15 1.3M13 25.3c4-1 8.2-.7 11.8 1"/>',
    "soundcloud": '<path d="M9 27v-6M13 27v-9M17 27V15M21 27V13c5 0 8.5 3 9 7 3 0 5 2 5 3.5S33 27 30.5 27z"/>',
    "tidal": '<path d="M20 9l-6 6 6 6 6-6zM8 15l-4 0M14 15l-6 6 6 6M26 15l6 6-6 6M20 21l-6 6 6 6 6-6z"/>',
    "deezer": '<path d="M6 28h6M15 28h6M24 28h6M33 28h2M15 23h6M24 23h6M33 23h2M24 18h6M33 18h2M33 13h2"/>',
    "qobuz": '<circle cx="19" cy="19" r="12"/><circle cx="19" cy="19" r="4"/><path d="M27 27l7 7"/>',
}


def logo(key: str) -> str:
    return (f'<svg class=logo viewBox="0 0 40 40" fill="none" stroke="currentColor" stroke-width="2" '
            f'stroke-linecap="round" stroke-linejoin="round">{LOGOS.get(key, "")}</svg>')


def esc(s) -> str:
    return html.escape(str(s if s is not None else ""))


def ago(ts: float) -> str:
    if not ts:
        return "never"
    d = time.time() - ts
    if d < 90:
        return "just now"
    if d < 3600:
        return f"{int(d // 60)} min ago"
    if d < 86400:
        return f"{int(d // 3600)} h ago"
    return f"{int(d // 86400)} days ago"


def synced(ts: float) -> str:
    return f"Synced {ago(ts)}" if ts else "Not synced yet"


class Web:
    def __init__(self, api, settings, store, syncer, downloader, sources):
        self.api, self.settings, self.store = api, settings, store
        self.syncer, self.dl, self.sources = syncer, downloader, sources
        self.flash = ""
        self.hosted = bool(settings.host)     # somebody invited to another person's helper
        self.door = None                      # hub.FrontDoor, on the owner's page

    def handle(self, method: str, path: str, q: dict, body: dict, nav: str = "", away: str = "") -> Reply:
        """away: the https address this came in by, when it came from the internet (portal.py)."""
        if method == "POST" and path.startswith("/settings/"):
            try:
                out = self.act(path[len("/settings/"):], q, away)
                if isinstance(out, Reply):
                    return out
                self.flash = out or ""
            except SourceError as e:
                self.flash = "!" + str(e)
            except Exception as e:
                log.exception("settings")
                self.flash = "!" + str(e)
            return Reply("/", status=303)
        if path == "/settings/app.js":
            return Reply(data=JS.encode(), mime="text/javascript; charset=utf-8")
        if path == "/settings/status.json":
            return Reply(self.live_status())
        if path == "/settings/spotify/callback":   # Spotify sends the browser back here after signing in
            if q.get("error"):
                self.flash = "!Spotify sign-in was cancelled"
            else:
                try:
                    who = self.sources["spotify"].finish_auth(q.get("code", ""), q.get("state", ""))
                    self.syncer.start()
                    self.flash = f"Signed in to Spotify as {who}. Syncing."
                except SourceError as e:
                    self.flash = "!" + str(e)
            return Reply("/", status=303)
        return Reply(data=self.page(nav, away).encode(), mime="text/html; charset=utf-8")

    # ---- what the page polls ----

    def live_status(self) -> dict:
        st = self.api.s_status({})
        sync = st["sync"]
        return {"songs": st["songs"], "ready": st["ready"],
                "sync": (sync["text"] + "…") if sync["running"] else synced(sync['last']),
                "syncing": bool(sync["running"]), "jobs": st["jobs"],
                "errors": {x["key"]: x["error"] for x in st["sources"]}}

    # ---- actions ----

    def _refresh(self, key: str):
        src = self.sources[key]
        src.cfg = self.settings.source(key)
        if hasattr(src, "reset"):
            src.reset()

    def act(self, what: str, f: dict, away: str = ""):
        s = self.settings
        if away and (f.get("browser") or f.get("path") or what in HOST_ONLY):
            return "!Do that on the computer the helper runs on"
        if what == "sync":
            return "Syncing now" if self.syncer.start() else "A sync is already running"
        if what == "newcode":
            from .config import new_pair_code
            s.update(pair_code=new_pair_code())
            return "New code"
        if what == "door" and self.door:
            from .accounts import AccountError
            try:
                self.door.turn_on(f.get("url", ""), f.get("password", ""))
            except (ValueError, AccountError) as e:
                return "!" + str(e)
            except OSError as e:
                return f"!Port {self.door.port} is taken ({e})"
            self.settings.away_url = self.door.hub.public_url
            return "On. Sign in there with that password."
        if what == "door_off" and self.door:
            self.door.turn_off()
            self.settings.away_url = ""
            return "Off"
        if what == "unpair":
            self.store.remove_device(f.get("user", ""))
            return "Removed"

        if what == "ytmusic":
            browser, headers = f.get("browser", ""), f.get("headers", "").strip()
            if not browser and not headers:
                return "!Pick a browser first"
            s.update_source("ytmusic", enabled=True, browser=browser if not headers else "", headers=headers)
            self._refresh("ytmusic")
            who = self.sources["ytmusic"].check()
            self.syncer.start()
            return f"Signed in to YouTube Music as {who}. Syncing."
        if what == "ytmusic_off":
            s.update_source("ytmusic", enabled=False, browser="", headers="")
            self._refresh("ytmusic")
            self.syncer.start()
            return "YouTube Music disconnected"
        if what == "youtube":
            browser = f.get("browser", "")
            if not browser:
                return "!Pick a browser first"
            from .sources.youtube import browser_cookie_header
            browser_cookie_header(browser)   # fails early if not signed in
            s.update_source("youtube", enabled=True, browser=browser)
            self._refresh("youtube")
            self.syncer.start()
            return "YouTube connected"
        if what == "youtube_off":
            s.update_source("youtube", enabled=False, browser="")
            self._refresh("youtube")
            self.syncer.start()
            return "YouTube disconnected"

        if what == "cookies":
            text = (f.get("cookies") or "").strip()
            if not text:
                return "!No file given"
            if not text.startswith("# Netscape") and not text.startswith("# HTTP Cookie"):
                text = "# Netscape HTTP Cookie File\n" + text
            dest = cookie_file(s.home) or (s.home / "cookies.txt")
            tmp = dest.with_suffix(".new")
            tmp.write_text(text + "\n")
            tmp.chmod(0o600)
            try:
                file_cookie_header(tmp)
            except SourceError:
                tmp.unlink()
                raise
            tmp.replace(dest)
            s.update_source("ytmusic", enabled=True)
            self._refresh("ytmusic")
            self._refresh("youtube")
            who = self.sources["ytmusic"].check()
            self.syncer.start()
            return f"Signed in to YouTube as {who}. Syncing."
        if what == "cookies_off":
            if cookie_file(s.home):
                cookie_file(s.home).unlink()
            self._refresh("ytmusic")
            return "Signed out"

        if what == "spotify_start":
            cid = (f.get("client_id") or "").strip()
            if not re.fullmatch(r"[0-9a-fA-F]{32}", cid):
                return "!A Client ID is 32 letters and digits"
            s.update_source("spotify", client_id=cid)
            return Reply(self.sources["spotify"].auth_url(cid, self.redirect_uri(away)), status=303)
        if what == "spotify/code":   # signing in from a phone: the address Spotify sent it to
            back = parse_qs(urlsplit((f.get("url") or "").strip()).query)
            code, state = back.get("code", [""])[0], back.get("state", [""])[0]
            if not code:
                return "!Paste the whole address, starting with http://127.0.0.1"
            who = self.sources["spotify"].finish_auth(code, state)
            self.syncer.start()
            return f"Signed in to Spotify as {who}. Syncing."
        if what == "spotify_export":
            return self.spotify_export(f)
        if what == "spotify_off":
            s.update_source("spotify", enabled=False, token={}, export_file="")
            self._refresh("spotify")
            self.syncer.start()
            return "Spotify disconnected"

        if what == "soundcloud":
            from .sources.soundcloud import profile_url
            url = profile_url(f.get("user_url", ""))
            if not url:
                return "!Type your SoundCloud profile address"
            s.update_source("soundcloud", enabled=True, user_url=url, oauth_token=(f.get("oauth_token") or "").strip())
            self._refresh("soundcloud")
            self.syncer.start()
            return "SoundCloud connected. Syncing."
        if what == "soundcloud_off":
            s.update_source("soundcloud", enabled=False, user_url="", oauth_token="")
            self._refresh("soundcloud")
            self.syncer.start()
            return "SoundCloud disconnected"

        if what == "deezer":
            from .sources.others import deezer_user_id
            uid = deezer_user_id(f.get("profile", ""))
            s.update_source("deezer", user_id=uid)
            who = self.sources["deezer"].check()
            s.update_source("deezer", enabled=True)
            self.syncer.start()
            return f"Connected to {who}'s Deezer. Syncing."
        if what == "deezer_off":
            s.update_source("deezer", enabled=False, user_id="")
            self.syncer.start()
            return "Deezer disconnected"
        if what == "qobuz":
            src = self.sources["qobuz"]
            token, email, pw = (f.get("token") or "").strip(), (f.get("email") or "").strip(), f.get("password") or ""
            if (self.hosted or away) and not token:
                return "!Paste your Qobuz token"
            if token:
                s.update_source("qobuz", token=token)
                who = src.check()
                s.update_source("qobuz", enabled=True)
            elif email and pw:
                who = src.sign_in(email, pw)
            else:
                return "!Give an email and password, or a token"
            self.syncer.start()
            return f"Signed in to Qobuz as {who}. Syncing."
        if what == "qobuz_off":
            s.update_source("qobuz", enabled=False, token="")
            self.syncer.start()
            return "Qobuz disconnected"
        if what == "tidal_start":
            self.sources["tidal"].start_sign_in()
            return ""
        if what == "tidal_off":
            s.update_source("tidal", enabled=False, token={})
            self.sources["tidal"].reset()
            self.syncer.start()
            return "Tidal disconnected"

        if what == "prefs":
            if self.hosted:
                s.update(sponsorblock="sponsorblock" in f, online_search="online_search" in f, suggestions="suggestions" in f,
                         youtube_all="youtube_all" in f, sync_hours=min(168, max(3, float(f.get("sync_hours") or 6))))
                return "Saved"
            mirror_was = s.get("mirror")
            if not away:
                s.update(name=f.get("name", "").strip(), music_dir=f.get("music_dir", "").strip())
            s.update(mirror="mirror" in f, remove_unliked="remove_unliked" in f, sponsorblock="sponsorblock" in f,
                     online_search="online_search" in f, suggestions="suggestions" in f,
                     cookies_for_downloads="cookies_for_downloads" in f, youtube_all="youtube_all" in f,
                     sync_hours=max(0, float(f.get("sync_hours") or 0)))
            if s.get("mirror") and not mirror_was:
                self.syncer.queue_mirror()
            elif not s.get("mirror") and mirror_was:
                self.dl.drop_background()
            return "Saved"
        return ""

    def redirect_uri(self, away: str = "") -> str:
        if away:
            return away + "/settings/spotify/callback"
        # Spotify allows plain http only to a loopback address, and not "localhost" by name
        return f"http://127.0.0.1:{self.settings['port']}/settings/spotify/callback"

    def spotify_export(self, f: dict) -> str:
        from .sources.spotify import read_export
        path_text, pasted = (f.get("path") or "").strip(), (f.get("json") or "").strip()
        if pasted:
            try:
                data = json.loads(pasted)
            except ValueError:
                return "!That isn't the contents of YourLibrary.json"
            folder = self.settings.home / "spotify-export"
            folder.mkdir(exist_ok=True)
            (folder / "YourLibrary.json").write_text(json.dumps(data))
            path = folder
        elif path_text:
            path = Path(os.path.expanduser(path_text.strip('"\'')))
            if not path.exists():
                return f"!Nothing at {path_text}"
        else:
            return "!No file given"
        files = read_export(path)
        n = len((files.get("YourLibrary.json") or {}).get("tracks") or [])
        self.settings.update_source("spotify", enabled=True, export_file=str(path))
        self._refresh("spotify")
        self.syncer.start()
        return f"{n} liked songs"

    # ---- page ----

    def counts(self) -> dict:
        rows = self.store.q("SELECT p.source AS s, COUNT(DISTINCT p.id) AS lists, COUNT(i.track_id) AS songs "
                            "FROM playlists p LEFT JOIN playlist_items i ON i.playlist_id=p.id "
                            "WHERE p.kind IN ('liked','playlist') GROUP BY p.source")
        return {r["s"]: (r["lists"], r["songs"]) for r in rows}

    def page(self, nav: str = "", away: str = "") -> str:
        remote = LOCAL or bool(away)          # the person isn't at the machine the helper runs on
        st = self.api.s_status({})
        s = self.settings
        flash = ""
        if self.flash:
            bad = self.flash.startswith("!")
            flash = f'<div class="msg {"bad" if bad else "ok"}">{esc(self.flash.lstrip("!"))}</div>'
            self.flash = ""
        sync = st["sync"]
        errs = {x["key"]: x["error"] for x in st["sources"]}
        counts = self.counts()

        def status_pill(key: str, connected: bool) -> str:
            if connected and errs.get(key):
                return '<span class="pill bad">Problem</span>'
            return '<span class="pill on">Connected</span>' if connected else '<span class="pill off">Not connected</span>'

        def summary(key: str) -> str:
            lists, songs = counts.get(key, (0, 0))
            if not lists:
                return ""
            return f'<p class=mute>{songs} songs in {lists} {"list" if lists == 1 else "lists"}</p>'

        def browser_select():
            opts = ['<option value="">Choose your browser…</option>'] + [
                f'<option value="{b}">{b.title()}</option>' for b in BROWSERS]
            return f'<select name="browser">{"".join(opts)}</select>'

        def card(key: str, title: str, connected: bool, blurb: str, body: str) -> str:
            return (f'<div class=card><div class=top>{logo(key)}<h2>{title}</h2>{status_pill(key, connected)}</div>'
                    f'<p class=mute>{blurb}</p>{summary(key) if connected else ""}'
                    f'<p class=err data-err="{key}">{esc(errs.get(key, "")) if connected else ""}</p>{body}</div>')

        def off(action: str, label="Disconnect") -> str:
            return f'<form method=post action="/settings/{action}"><button class=link>{label}</button></form>'

        # ---- YouTube Music ----
        ytm = s.source("ytmusic")
        ytm_on = bool(ytm.get("enabled") and self.sources["ytmusic"].connected())
        if ytm_on and (ytm.get("browser") or ytm.get("headers") or not remote):
            how = f'through {esc(ytm.get("browser", "").title())}' if ytm.get("browser") else \
                  "with pasted headers" if ytm.get("headers") else "with a cookies file"
            ytm_body = f'<p class=mute>Signed in {how}.</p>{off("ytmusic_off")}'
        elif remote:
            ytm_body = self.cookies_form(cookie_file(s.home) is not None)
        else:
            ytm_body = f"""<form method=post action="/settings/ytmusic">
<p>Which browser are you signed in to YouTube with?</p>
<div class=row>{browser_select()}<button>Connect</button></div>
<details><summary>Paste headers instead</summary>
<p class=mute>On music.youtube.com, developer tools → Network → a <code>browse</code> request → copy its request headers.</p>
<textarea name=headers placeholder="cookie: …&#10;x-goog-authuser: 0"></textarea><div class=row><button class=ghost>Use these</button></div>
</details></form>"""
        ytm_card = card("ytmusic", "YouTube Music", ytm_on,
                        "Liked songs, playlists and Quick picks.", ytm_body)

        # ---- Spotify ----
        sp = s.source("spotify")
        sp_on = bool(sp.get("enabled") and self.sources["spotify"].connected())
        redirect = self.redirect_uri(away)
        if sp_on:
            how = "through your Spotify app" if (sp.get("token") or {}).get("refresh_token") else "from your Spotify data"
            sp_body = f'<p class=mute>Connected {how}.</p>{off("spotify_off")}'
        else:
            phone_note = "" if not LOCAL else """<p class=mute>Spotify ends on a page that won't load. Paste that page's address here:</p><form method=post action="/settings/spotify/code">
<div class=row><input type=text name=url placeholder="http://127.0.0.1:…/settings/spotify/callback?code=…"><button class=ghost>Finish</button></div></form>"""
            sp_body = f"""
<details open><summary>With Premium</summary>
<ol><li>On <a href="https://developer.spotify.com/dashboard" target=_blank rel=noopener>developer.spotify.com</a>, create an app.</li>
<li>Redirect URI: <code>{esc(redirect)}</code>. Tick <b>Web API</b>.</li>
<li>Paste its Client ID:</li></ol>
<form method=post action="/settings/spotify_start"><div class=row><input type=text name=client_id placeholder="Client ID"
value="{esc(sp.get("client_id", ""))}" autocomplete=off><button>Sign in with Spotify</button></div></form>
<p class=mute>Only playlists you own or collaborate on. Spotify hides the rest.</p>
{phone_note}</details>
<details><summary>Without Premium</summary>
<ol><li>Request <b>Account data</b> on <a href="https://www.spotify.com/account/privacy/" target=_blank rel=noopener>Spotify's privacy page</a>. It takes a few days.</li>
<li>{"Choose YourLibrary.json from it:" if remote else "Where is the zip?"}</li></ol>
<form method=post action="/settings/spotify_export">
{'' if remote else '<div class=row><input type=text name=path placeholder="~/Downloads/my_spotify_data.zip"><button>Read it</button></div>'}
<details{" open" if remote else ""}><summary class=mute>Paste YourLibrary.json</summary>
<div class=row><input type=file accept=".json,application/json" data-into=spj></div>
<textarea name=json id=spj></textarea><div class=row><button class=ghost>Read it</button></div></details></form>
</details>"""
        sp_card = card("spotify", "Spotify", sp_on,
                       "Liked songs and playlists, played from YouTube Music.",
                       sp_body)

        # ---- Tidal ----
        td = self.sources["tidal"]
        td_on = bool(s.source("tidal").get("enabled") and td.connected())
        pending = td.pending if td.pending and td.pending[1] > time.time() else None
        if td_on:
            td_body = f'<p class=mute>Signed in.</p>{off("tidal_off")}'
        elif pending:
            td_body = f"""<p>Open this and approve:</p>
<p><a class=btn href="{esc(pending[0])}" target=_blank rel=noopener>{esc(pending[0].replace("https://", ""))}</a></p><meta http-equiv=refresh content=4>"""
        else:
            td_body = """<form method=post action="/settings/tidal_start"><div class=row><button>Sign in with Tidal</button></div></form>"""
        td_card = card("tidal", "Tidal", td_on, "Favourites and playlists, played from YouTube Music.", td_body)

        # ---- Deezer ----
        dz = s.source("deezer")
        dz_on = bool(dz.get("enabled") and self.sources["deezer"].connected())
        if dz_on:
            dz_body = (f'<p class=mute>Reading <a href="https://www.deezer.com/profile/{esc(dz["user_id"])}" target=_blank '
                       f'rel=noopener>profile {esc(dz["user_id"])}</a>.</p>{off("deezer_off")}')
        else:
            dz_body = """<form method=post action="/settings/deezer"><p>Link to your profile:</p>
<div class=row><input type=text name=profile placeholder="deezer.com/profile/123456789"><button>Connect</button></div>
<p class=mute>Your profile has to be public.</p></form>"""
        dz_card = card("deezer", "Deezer", dz_on, "Favourites and public playlists, played from YouTube Music.", dz_body)

        # ---- Qobuz ----
        qb_on = bool(s.source("qobuz").get("enabled") and self.sources["qobuz"].connected())
        if qb_on:
            qb_body = f'<p class=mute>Signed in.</p>{off("qobuz_off")}'
        elif away:          # keeps the password off the server
            qb_body = """<form method=post action="/settings/qobuz"><p>On play.qobuz.com, developer tools → Application → Local storage → <code>localuser</code>. Paste its <code>token</code>:</p>
<div class=row><input type=password name=token placeholder="token" autocomplete=off><button>Connect</button></div></form>"""
        else:
            qb_body = """<form method=post action="/settings/qobuz">
<div class=row><input type=text name=email placeholder="Email" autocomplete=username></div>
<div class=row><input type=password name=password placeholder="Password" autocomplete=current-password><button>Sign in</button></div>
<details><summary>Google or Facebook account?</summary><p class=mute>On play.qobuz.com, developer tools → Application → Local storage → <code>localuser</code>. Paste its <code>token</code>:</p>
<div class=row><input type=password name=token placeholder="token" autocomplete=off><button class=ghost>Use this token</button></div></details></form>"""
        qb_card = card("qobuz", "Qobuz", qb_on, "Favourites and playlists, played from YouTube Music.", qb_body)

        # ---- SoundCloud ----
        sc = s.source("soundcloud")
        sc_on = bool(sc.get("enabled") and self.sources["soundcloud"].connected())
        if sc_on:
            sc_body = (f'<p class=mute>Reading <a href="{esc(sc["user_url"])}" target=_blank rel=noopener>'
                       f'{esc(sc["user_url"].replace("https://", ""))}</a>.</p>{off("soundcloud_off")}')
        else:
            sc_body = """<form method=post action="/settings/soundcloud">
<p>Link to your profile:</p><div class=row><input type=text name=user_url placeholder="soundcloud.com/your-name"><button>Connect</button></div>
<details><summary>Private likes or playlists?</summary><p class=mute>On soundcloud.com, developer tools → Application → Cookies. Paste <code>oauth_token</code>:</p>
<div class=row><input type=password name=oauth_token placeholder="oauth_token" autocomplete=off></div></details></form>"""
        sc_card = card("soundcloud", "SoundCloud", sc_on, "Likes and playlists.",
                       sc_body)

        # ---- YouTube ----
        yt = s.source("youtube")
        yt_on = bool(yt.get("enabled") and self.sources["youtube"].connected())
        if remote:
            yt_body = '<p class=mute>Uses the YouTube Music sign-in.</p>'
        elif yt_on:
            yt_body = f'<p class=mute>Signed in through {esc(yt.get("browser", "").title())}.</p>{off("youtube_off")}'
        else:
            yt_body = f'<form method=post action="/settings/youtube"><div class=row>{browser_select()}<button class=ghost>Connect</button></div></form>'
        yt_card = card("youtube", "YouTube", yt_on, "Every liked video and playlist." if s.get("youtube_all") else "Only needed without YouTube Music.", yt_body)

        # ---- Kindles ----
        port = s["port"]
        addrs = " or ".join(f"{a}:{port}" for a in lan_addresses())
        devices = "".join(
            f'<tr><td>{esc(d["name"])}</td><td class=mute>{ago(d["last_seen"])}</td>'
            f'<td style="text-align:right"><form method=post action="/settings/unpair"><input type=hidden name=user '
            f'value="{esc(d["user"])}"><button class=link>Remove</button></form></td></tr>'
            for d in self.store.devices())
        kindle_card = "" if remote else f"""<div class=card><div class=top><h2>Kindle</h2></div>
<p>In Sleeve: Settings → Add music → Media servers → Sleeve Helper → <b>{esc(s.display_name)}</b>. Then type:</p>
<div class=code>{esc(s["pair_code"][:3])} {esc(s["pair_code"][3:])}</div>
<p class=mute>Not in the list? Enter {esc(addrs)}</p>
<form method=post action="/settings/newcode"><button class=link>New code</button></form>
{f'<table style="margin-top:10px">{devices}</table>' if devices else ""}</div>"""
        door_card = "" if remote or not self.door else self.door_form()

        jobs = st["jobs"]
        ffmpeg_note = "" if jobs["ffmpeg"] or remote else (
            '<p class=err>Install ffmpeg (<code>brew install ffmpeg</code>, <code>winget install ffmpeg</code> or '
            '<code>apt install ffmpeg</code>) and restart. Without it some songs won\'t download.</p>')

        def chk(name, label, help_=""):
            return (f'<label class=t><input type=checkbox name={name}{" checked" if s.get(name) else ""}>'
                    f'<span>{label}{f"<small>{help_}</small>" if help_ else ""}</span></label>')

        sync_line = esc(sync["text"]) + "…" if sync["running"] else synced(sync['last'])
        services = "".join([ytm_card, sp_card, sc_card, td_card, dz_card, qb_card, yt_card])
        own_prefs = "" if remote or self.hosted else f"""<div class=row><span style="min-width:150px">Name</span><input type=text name=name value="{esc(s.get("name"))}" placeholder="{esc(s.display_name)}"></div>
<div class=row><span style="min-width:150px">Music folder</span><input type=text name=music_dir value="{esc(s.get("music_dir"))}" placeholder="{esc(s.music_dir)}"></div>
"""
        return f"""<!doctype html><html lang=en><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>{esc(s.display_name)}</title><style>{CSS}</style></head><body><main>
{nav}<header><div><h1>{"Music" if nav else "Sleeve Helper"}</h1></div>
<form method=post action="/settings/sync"><button id=syncbtn {"disabled" if sync["running"] else ""}>Sync now</button></form></header>
{flash}
<div class=card><div class=stat><div><b id=songs>{st["songs"]}</b><span>songs</span></div>
<div><b id=ready>{st["ready"]}</b><span>downloaded</span></div>
<div><b id=waiting>{jobs["waiting"]}</b><span>waiting</span></div></div>
<p class=mute id=syncline>{sync_line}</p><div id=active></div>{ffmpeg_note}</div>
{kindle_card}{door_card}
<h3>Services</h3>
<div class=grid>{services}</div>
<h3>Settings</h3>
<div class=card><form method=post action="/settings/prefs">
{"" if self.hosted else chk("mirror", "Download my whole library", "Off: songs download when you play them.")}
{chk("online_search", "Search YouTube Music from the Kindle")}
{chk("suggestions", "Add Quick picks and mixes")}
{chk("sponsorblock", "Cut the talking out of music videos", "Uses SponsorBlock.")}
{"" if self.hosted else chk("remove_unliked", "Delete songs I unlike")}
{chk("youtube_all", "Include YouTube videos that aren't music")}
{"" if self.hosted else chk("cookies_for_downloads", "Sign in to YouTube for downloads", "Try this if downloads fail.")}
<details><summary>More</summary>
{own_prefs}<div class=row><span style="min-width:150px">Sync every</span><input type=number name=sync_hours min=0 step=1 style="width:90px" value="{esc(s.get("sync_hours"))}"> hours <span class=mute>(0 = never)</span></div>
</details>
<div class=row><button>Save</button></div></form></div>
<p class=mute>Sleeve Helper {VERSION}</p>
</main>
<script src="/settings/app.js"></script></body></html>"""

    def door_form(self) -> str:
        hub, port = self.door.hub, self.door.port
        if self.door.on:
            url = esc(hub.public_url)
            return f"""<div class=card><div class=top><h2>Away from home</h2><span class="pill on">On</span></div>
<p><a href="{url}" target=_blank rel=noopener>{url}</a></p>
<p class=mute>Send it to port {port} on this computer. Kindles paired here switch to it when you're out.</p>
<details><summary>New password</summary><form method=post action="/settings/door"><input type=hidden name=url value="{url}">
<div class=row><input type=password name=password minlength=10 placeholder="10+ characters" autocomplete=new-password required><button class=ghost>Save</button></div></form></details>
<form method=post action="/settings/door_off"><button class=link>Turn off</button></form></div>"""
        return f"""<div class=card><div class=top><h2>Away from home</h2><span class="pill off">Off</span></div>
<p class=mute>Needs an https address, such as a Cloudflare tunnel, that leads to port {port} on this computer.</p>
<form method=post action="/settings/door"><div class=row><input type=text name=url placeholder="https://music.example.com" required></div>
<div class=row><input type=password name=password minlength=10 placeholder="Password (10+ characters)" autocomplete=new-password required><button>Turn on</button></div></form></div>"""

    def cookies_form(self, signed: bool) -> str:
        if signed:
            return ('<p class=mute>Signed in with a cookies file.</p>'
                    '<form method=post action="/settings/cookies_off"><button class=link>Sign out</button></form>')
        warn = ('<p class="msg bad">The file gives this server your whole Google account. Use a spare one.</p>' if self.hosted else "")
        return f"""<p>Give it a <b>cookies.txt</b> from a browser signed in to music.youtube.com.</p>{warn}
<details><summary>How to make one</summary>
<p class=mute>Use a “cookies.txt” browser extension, or <code>yt-dlp --cookies-from-browser chrome --cookies cookies.txt</code>.
Don't share the file. It signs in as you.</p></details>
<form method=post action="/settings/cookies"><div class=row><input type=file accept=".txt,text/plain" data-into=ct></div>
<textarea name=cookies id=ct placeholder="or paste it here"></textarea>
<div class=row><button>Sign in</button></div></form>"""
