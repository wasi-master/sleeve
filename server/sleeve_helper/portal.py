"""The hosted helper's website and front door: sign-in, invites, approving a
Kindle, the admin page, and handing each request to the right person's helper.

It is only ever reached through an HTTPS proxy on a trusted address. Requests
from anywhere else, or for another host name, are refused."""
from __future__ import annotations

import ipaddress
import logging
import threading
from urllib.parse import quote, urlsplit

from .accounts import AccountError, Limiter, MIN_PASSWORD
from .api import ApiError, Reply, fail
from .config import VERSION
from .hub import Hub
from .server import BaseHandler, Server
from .web import CSS, ago, esc

log = logging.getLogger("sleeve.portal")

COOKIE = "__Host-sleeve"
NO_CODE = "No Kindle is showing that code"
SIGN_IN_OFTEN = "Too many tries. Wait 15 minutes."

PORTAL_CSS = """
nav{display:flex;gap:18px;flex-wrap:wrap;font-size:15px;margin:14px 0 22px;align-items:center}nav b{flex:1;font-weight:600}
nav form{display:inline}.narrow{max-width:440px;margin:8vh auto 0}.narrow .card{padding:26px}
.f{display:block;margin:14px 0}.f span{display:block;font-size:14px;color:var(--mute);margin-bottom:4px}.f input{width:100%}
.big{font:600 34px/1.2 ui-monospace,Menlo,monospace;letter-spacing:.1em}input.big{text-transform:uppercase;text-align:center}
"""


def gb(n: float) -> str:
    return f"{n / (1 << 30):.1f} GB" if n >= 1 << 30 else f"{n / (1 << 20):.0f} MB"


class Portal:
    def __init__(self, hub: Hub):
        self.hub, self.accounts = hub, hub.accounts
        self.by_ip = Limiter(20, 900)           # wrong passwords and dead links
        self.by_name = Limiter(60, 900)          # high, or anyone could lock somebody else out
        self.api_fails = Limiter(60, 600)
        self.notes: dict[str, str] = {}         # uid -> what to say at the top of the next page
        self.made: dict[str, str] = {}          # uid -> the link just made, shown once

    # ------------------------------------------------------------------ pages

    def wrap(self, title: str, inner: str, me: dict | None = None, status: int = 200) -> Reply:
        page = (f'<!doctype html><html lang=en><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">'
                f'<title>{esc(title)} · {esc(self.hub.name)}</title><style>{CSS}{PORTAL_CSS}</style></head><body><main>'
                f'{self.nav(me) if me else ""}{self.note(me) if me else ""}{inner}</main></body></html>')
        return Reply(data=page.encode(), mime="text/html; charset=utf-8", status=status)

    def nav(self, me: dict) -> str:
        many = self.hub.many
        return (f'<nav><b>{esc(self.hub.name)}</b><a href="/">Music</a><a href="/kindles">Kindles</a>'
                + f'<a href="/account">{esc(me["name"]) if many else "Password"}</a>'
                + ('<a href="/people">People</a>' if me["admin"] and many else "")
                + '<form method=post action="/logout"><button class=link>Sign out</button></form></nav>')

    def note(self, me: dict) -> str:
        text = self.notes.pop(me["uid"], "")
        return f'<div class="msg {"bad" if text[0] == "!" else "ok"}">{esc(text.lstrip("!"))}</div>' if text else ""

    def small(self, title: str, body: str, error: str = "", status: int = 200) -> Reply:
        err = f'<div class="msg bad">{esc(error)}</div>' if error else ""
        return self.wrap(title, f'<div class=narrow><h1>{esc(title)}</h1>{err}<div class=card>{body}</div></div>', status=status)

    def sign_in_page(self, after: str = "", name: str = "", error: str = "", status: int = 200) -> Reply:
        who = (f'<label class=f><span>Name</span><input type=text name=name value="{esc(name)}" autocomplete=username required></label>'
               if self.hub.many else "")
        return self.small(self.hub.name, f"""<form method=post action="/login"><input type=hidden name=after value="{esc(after)}">{who}
<label class=f><span>Password</span><input type=password name=password autocomplete=current-password required></label>
<div class=row><button>Sign in</button></div></form>""", error, status)

    def join_page(self, token: str, inv: dict | None, name: str = "", error: str = "", status: int = 200) -> Reply:
        if not inv:
            return self.small("Link expired", "<p>Ask for a new one.</p>", status=404)
        reset = inv["kind"] == "reset"
        ask_name = self.hub.many and not reset
        field = (f'<label class=f><span>Name</span><input type=text name=name value="{esc(name)}" '
                 'autocomplete=username maxlength=40 required></label>') if ask_name else ""
        trust = "" if inv["kind"] != "join" else "<p class=mute>Whoever runs this server can see what you store on it.</p>"
        return self.small("New account" if ask_name else "Set a password", f"""<form method=post action="/join">
<input type=hidden name=t value="{esc(token)}">{field}
<label class=f><span>Password ({MIN_PASSWORD}+ characters)</span><input type=password name=password autocomplete=new-password minlength={MIN_PASSWORD} required></label>
<div class=row><button>{"Create" if ask_name else "Save"}</button></div></form>{trust}""", error, status)

    def link_page(self, me: dict, code: str = "", error: str = "") -> Reply:
        waiting = self.hub.link_find(me["uid"], code) if code else None
        if waiting:
            return self.wrap("Connect a Kindle", f"""<div class=narrow><h1>Connect this Kindle?</h1><div class=card>
<p class=big>{esc(waiting.code[:4])}-{esc(waiting.code[4:])}</p>
<p>“{esc(waiting.device)}” should show this code now. If yours doesn't, someone else is asking.</p>
<form method=post action="/link"><input type=hidden name=code value="{esc(waiting.code)}">
<div class=row><button name=allow value=1>Connect</button><button class=ghost name=allow value=0>Not mine</button></div></form></div></div>""", me)
        if code and not error:
            error = NO_CODE
        err = f'<div class="msg bad">{esc(error)}</div>' if error else ""
        return self.wrap("Connect a Kindle", f"""<div class=narrow><h1>Connect a Kindle</h1>{err}<div class=card>
<form method=get action="/link"><label class=f><span>Code on the Kindle</span>
<input class=big type=text name=code maxlength=9 autocomplete=off autocapitalize=characters placeholder="XXXX-XXXX" required></label>
<div class=row><button>Next</button></div></form></div></div>""", me)

    def kindles_page(self, me: dict) -> Reply:
        rows = "".join(
            f'<tr><td>{esc(d["name"])}</td><td class=mute>{ago(d["last_seen"])}</td><td style="text-align:right">'
            f'<form method=post action="/kindles/remove"><input type=hidden name=user value="{esc(d["user"])}">'
            f'<button class=link>Remove</button></form></td></tr>' for d in self.hub.person(me["uid"]).store.devices())
        host = urlsplit(self.hub.public_url).netloc
        return self.wrap("Kindles", f"""<h1>Kindles</h1>{f'<div class=card><table>{rows}</table></div>' if rows else ''}
<div class=card><h2>Add one</h2><ol><li>In Sleeve: Settings → Add music → Media servers → Sleeve Helper → Enter address.</li>
<li>Type <code>{esc(host)}</code></li><li>Scan the code, or <a href="/link">type it here</a>.</li></ol></div>""", me)

    def account_page(self, me: dict) -> Reply:
        owner = me["uid"] == self.hub.conf["owner"]
        space = "" if owner else (f'<div class=card><h2>Space</h2><p>{gb(self.hub.used_bytes(me["uid"]))} of '
                                  f'{float(self.hub.conf["quota_gb"]):g} GB used</p></div>')
        people = "" if not owner else f"""<div class=card><h2>Other people</h2><form method=post action="/account/accounts">
{f'<label class=f><span>Your name</span><input type=text name=name value="{esc(me["name"])}" maxlength=40 required></label>' if not self.hub.many else ""}
<p class=mute>{"People you invite have their own library here." if self.hub.many else "Invite people. Each gets their own library."}</p>
<div class=row><button class=ghost name=on value={0 if self.hub.many else 1}>{"Turn accounts off" if self.hub.many else "Turn accounts on"}</button></div></form></div>"""
        gone = "" if owner else """<div class=card><h2>Delete account</h2><form method=post action="/account/delete">
<p>Your library and songs here are deleted too.</p>
<label class=f><span>Password</span><input type=password name=old autocomplete=current-password required></label>
<div class=row><button class=ghost>Delete</button></div></form></div>"""
        return self.wrap("Account", f"""<h1>{esc(me["name"]) if self.hub.many else "Password"}</h1>{space}
<div class=card>{"<h2>Password</h2>" if self.hub.many else ""}<form method=post action="/account/password">
<input type=text name=name value="{esc(me["name"])}" autocomplete=username hidden>
<label class=f><span>Current</span><input type=password name=old autocomplete=current-password required></label>
<label class=f><span>New ({MIN_PASSWORD}+ characters)</span><input type=password name=password autocomplete=new-password minlength={MIN_PASSWORD} required></label>
<div class=row><button>Change</button></div></form></div>{people}{gone}""", me)

    def people_page(self, me: dict) -> Reply:
        rows = ""
        for p in self.accounts.people():
            uid = esc(p["uid"])
            def act(what, label):
                return (f'<form method=post action="/people/{what}" style="display:inline"><input type=hidden name=uid value="{uid}">'
                        f'<button class=link>{label}</button></form> ')
            mine = p["uid"] == me["uid"]
            tools = act("reset", "Reset password")
            if not mine:
                tools += act("enable" if p["disabled"] else "disable", "Unblock" if p["disabled"] else "Block")
                tools += (f'<details style="display:inline-block"><summary class=mute>Delete</summary><form method=post action="/people/delete">'
                          f'<input type=hidden name=uid value="{uid}"><label><input type=checkbox name=sure required> and their music</label> '
                          f'<button class=link>Delete</button></form></details>')
            rows += (f'<tr><td>{esc(p["name"])}{" (you)" if mine else ""}'
                     f'{" · blocked" if p["disabled"] else ""}{"" if mine else f'<div class=mute>{gb(self.hub.used_bytes(p["uid"]))}</div>'}</td>'
                     f'<td style="text-align:right">{tools}</td></tr>')
        made = self.made.pop(me["uid"], "")
        fresh = (f'<div class=card><h2>Send them this</h2><p><code>{esc(made)}</code></p>'
                 '<p class=mute>Works once, for 7 days. It is shown only once.</p></div>') if made else ""
        open_ = "".join(f'<tr><td>{esc(i["note"] or i["kind"])}</td><td style="text-align:right"><form method=post action="/people/cancel">'
                        f'<input type=hidden name=token value="{esc(i["token"])}"><button class=link>Cancel</button></form></td></tr>'
                        for i in self.accounts.invites())
        return self.wrap("People", f"""<h1>People</h1>{fresh}<div class=card><h2>Invite</h2>
<form method=post action="/people/invite"><div class=row><input type=text name=note maxlength=60 placeholder="Who it's for">
<button>Get a link</button></div></form>{f"<h3>Waiting</h3><table>{open_}</table>" if open_ else ""}</div>
<div class=card><table>{rows}</table></div>""", me)

    # ---------------------------------------------------------------- requests

    def own_link(self, path: str) -> str:
        return self.hub.public_url + path

    def cookie(self, token: str) -> str:
        life = "Max-Age=2592000" if token else "Max-Age=0"
        # Lax, not Strict: Spotify sends the browser back here after signing in
        return f"{COOKIE}={token}; Path=/; Secure; HttpOnly; SameSite=Lax; {life}"

    def handle(self, method: str, path: str, q: dict, ip: str, session: str) -> Reply:
        me = self.accounts.session(session)
        if me and not self.hub.allowed(me["uid"]):
            me = None
        post = method == "POST"
        if path == "/login" and post:
            name, after = q.get("name", ""), q.get("after", "")
            after = after if after.startswith("/link?") else ""
            if self.by_ip.full(ip) or self.by_name.full(name.strip().lower()):
                return self.sign_in_page(after, name, SIGN_IN_OFTEN, 429)
            if not self.hub.many:           # one owner: the password is enough
                name = (self.accounts.person(self.hub.conf["owner"]) or {"name": ""})["name"]
            p = self.accounts.sign_in(name, q.get("password", ""))
            if not p or not self.hub.allowed(p["uid"]):
                self.by_ip.hit(ip)
                self.by_name.hit(name.strip().lower())
                return self.sign_in_page(after, name, "Wrong name or password" if self.hub.many else "Wrong password", 403)
            return Reply(after or "/", status=303, cookie=self.cookie(self.accounts.open_session(p["uid"])))
        if path == "/join":
            token = q.get("t", "")
            if self.by_ip.full(ip):
                return self.small("Too many tries", "<p>Wait 15 minutes.</p>", status=429)
            inv = self.accounts.look_invite(token)
            if inv and inv["kind"] == "join" and not self.hub.many:
                inv = None
            if not inv:
                self.by_ip.hit(ip)
            if not inv or not post:
                return self.join_page(token, inv)
            try:
                p = self.accounts.accept(token, q.get("name", "") if self.hub.many else "Owner", q.get("password", ""))
                self.hub.claim(p)
            except AccountError as e:
                return self.join_page(token, inv, q.get("name", ""), str(e), 400)
            return Reply("/", status=303, cookie=self.cookie(self.accounts.open_session(p["uid"])))
        if not me:
            if path == "/link" and q.get("code"):
                return self.sign_in_page("/link?code=" + quote(q["code"][:12]))
            return self.sign_in_page() if not post else Reply("/", status=303)

        if path == "/logout" and post:
            self.accounts.close_session(session)
            return Reply("/", status=303, cookie=self.cookie(""))
        if path == "/link":
            if not post:
                return self.link_page(me, q.get("code", ""))
            allow = q.get("allow") == "1"
            name = self.hub.link_answer(me["uid"], q.get("code", ""), allow)
            if name is None:
                return self.link_page(me, error=NO_CODE)
            self.notes[me["uid"]] = f"{name} is connected" if allow else "Refused"
            return Reply("/kindles", status=303)
        if path == "/kindles":
            return self.kindles_page(me)
        if path == "/kindles/remove" and post:
            self.hub.person(me["uid"]).store.remove_device(q.get("user", ""))
            self.notes[me["uid"]] = "Removed"
            return Reply("/kindles", status=303)
        if path == "/account":
            return self.account_page(me)
        if path in ("/account/password", "/account/delete") and post:
            if self.by_name.full(me["name"].lower()) or not self.accounts.sign_in(me["name"], q.get("old", "")):
                self.by_name.hit(me["name"].lower())
                self.notes[me["uid"]] = "!Wrong password"
                return Reply("/account", status=303)
            if path == "/account/delete":
                if me["uid"] == self.hub.conf["owner"]:
                    return Reply("/account", status=303)
                self.hub.remove(me["uid"])
                return Reply("/", status=303, cookie=self.cookie(""))
            try:
                self.accounts.set_password(me["uid"], q.get("password", ""))
            except AccountError as e:
                self.notes[me["uid"]] = "!" + str(e)
                return Reply("/account", status=303)
            self.notes[me["uid"]] = "Password changed"
            return Reply("/account", status=303, cookie=self.cookie(self.accounts.open_session(me["uid"])))
        if path == "/account/accounts" and post and me["uid"] == self.hub.conf["owner"]:
            on = q.get("on") == "1"
            if on:
                try:
                    self.accounts.rename(me["uid"], q.get("name", ""))
                except AccountError as e:
                    self.notes[me["uid"]] = "!" + str(e)
                    return Reply("/account", status=303)
            self.hub.let_others(on)
            return Reply("/people" if on else "/account", status=303)
        if path == "/people" or path.startswith("/people/"):
            if not me["admin"] or not self.hub.many:
                return self.wrap("Not found", "<p>Nothing here.</p>", me, 404)
            return self.people_act(me, path[8:], q) if post else self.people_page(me)
        if path == "/" or path.startswith("/settings"):
            return self.hub.person(me["uid"]).web.handle(method, path, q, {}, self.nav(me) + self.note(me)
                                                         if path == "/" else "", away=self.hub.public_url)
        return self.wrap("Not found", "<p>Nothing here.</p>", me, 404)

    def people_act(self, me: dict, what: str, q: dict) -> Reply:
        uid = q.get("uid", "")
        them = self.accounts.person(uid)
        back = Reply("/people", status=303)
        if what == "invite":
            self.made[me["uid"]] = self.own_link("/join?t=" + self.accounts.invite("join", note=q.get("note", "").strip()))
        elif what == "cancel":
            self.accounts.cancel_invite(q.get("token", ""))
        elif not them:
            self.notes[me["uid"]] = "!No such account"
        elif what == "reset":
            self.made[me["uid"]] = self.own_link("/join?t=" + self.accounts.invite("reset", uid, f"Password for {them['name']}"))
        elif uid in (me["uid"], self.hub.conf["owner"]):
            pass
        elif what == "disable":
            self.accounts.set_disabled(uid, True)
            self.hub.unload(uid)
            self.notes[me["uid"]] = f"{them['name']} is blocked"
        elif what == "enable":
            self.accounts.set_disabled(uid, False)
            self.hub.person(uid)
        elif what == "delete" and "sure" in q:
            self.hub.remove(uid)
            self.notes[me["uid"]] = f"{them['name']} is deleted"
        return back

    # ---- Kindles and Subsonic apps ----

    def rest(self, method: str, q: dict, ip: str) -> Reply:
        person, over = self.device(q, ip)
        return fail(40, SIGN_IN_OFTEN if over else "Wrong username or password") if not person else person.api.handle_rest(method, q)

    def sleeve(self, what: str, q: dict, body: dict, ip: str) -> Reply:
        hub = self.hub
        try:
            if what == "info":
                return Reply({"app": "sleeve-helper", "name": hub.name, "version": VERSION, "id": hub.conf["id"], "pairing": "link"})
            if what == "link/start":
                return Reply(hub.link_start(str(body.get("device") or "A Kindle"), ip))
            if what == "link/poll":
                return Reply(hub.link_poll(str(body.get("poll") or "")))
            if what in ("pair", "hello"):
                raise ApiError(0, "Update Sleeve on the Kindle first", 400)
        except ApiError as e:
            return Reply({"error": e.message, "code": e.code}, status=e.http)
        person, over = self.device(q, ip)
        if not person:
            return Reply({"error": SIGN_IN_OFTEN if over else "This Kindle was removed from the server. Connect it again.",
                          "code": 40}, status=429 if over else 401)
        return person.api.handle_sleeve(what, q, body)

    def device(self, q: dict, ip: str):
        """(the person this device belongs to, whether it has been refused too often)."""
        key = ip + "|" + q.get("u", "")[:60]
        if self.api_fails.full(key):
            return None, True
        person = self.hub.for_device(q.get("u", ""))
        if person:
            try:
                person.api.check_auth(q)
                return person, False
            except ApiError:
                pass
        self.api_fails.hit(key)
        return None, False


def trusted_nets(extra=()) -> list:
    return [ipaddress.ip_network(n, strict=False) for n in ("127.0.0.0/8", "::1/128", *extra)]


def client_ip(peer: str, forwarded: str, nets) -> str | None:
    """Who is really asking, or None when the request didn't come through the proxy.
    X-Forwarded-For is read from the right: the rest of it is whatever the client claimed."""
    def addr(s):
        a = ipaddress.ip_address(s.strip())
        return getattr(a, "ipv4_mapped", None) or a

    def trusted(a):
        return any(a.version == n.version and a in n for n in nets)
    if not trusted(addr(peer)):
        return None
    who = addr(peer)
    for hop in reversed([h for h in forwarded.split(",") if h.strip()]):
        try:
            who = addr(hop)
        except ValueError:
            break
        if not trusted(who):
            break
    if who.version == 6:            # one household, one key
        return str(ipaddress.ip_network(f"{who}/64", strict=False))
    return str(who)


def make_hosted_handler(portal: Portal, nets):
    public = portal.hub.public_url
    host = urlsplit(public).netloc

    class Handler(BaseHandler):
        def max_body(self, path):
            # a Spotify export is big, and only someone signed in has one
            return 8 << 20 if path.startswith("/settings/") and portal.accounts.session(self.cookie(COOKIE)) else 64 << 10

        def extra_headers(self):
            return {
                "Strict-Transport-Security": "max-age=31536000",
                "X-Content-Type-Options": "nosniff",
                "X-Frame-Options": "DENY",
                "Referrer-Policy": "same-origin",
                "Content-Security-Policy": "default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; connect-src 'self'; "
                                           "img-src 'self' data:; form-action 'self' https://accounts.spotify.com; "
                                           "base-uri 'none'; frame-ancestors 'none'",
            }

        def dispatch(self, path, q, body):
            ip = client_ip(self.client_address[0], ",".join(self.headers.get_all("X-Forwarded-For") or []), nets)
            if ip is None or self.headers.get("X-Forwarded-Proto", "").lower() != "https":
                return Reply(data=f"Use {public}/".encode(), mime="text/plain; charset=utf-8", status=403)
            if (self.headers.get("Host") or "").lower() not in (host, host + ":443"):
                return Reply(data=b"Not this server", mime="text/plain", status=421)
            if path.startswith("/rest/"):
                return portal.rest(path[6:], q, ip)
            if path.startswith("/sleeve/"):
                return portal.sleeve(path[8:].strip("/"), q, body, ip)
            if self.command == "POST" and (self.headers.get("Origin") or "").lower() != public:
                return Reply(data=b"That form came from another site.", mime="text/plain", status=403)
            return portal.handle(self.command, path, q, ip, self.cookie(COOKIE))

    return Handler


def serve_hosted(hub: Hub, port: int, bind: str = "127.0.0.1", trust=()) -> Server:
    srv = Server((bind, port), make_hosted_handler(Portal(hub), trusted_nets(trust)))
    srv.slots = threading.BoundedSemaphore(200)
    threading.Thread(target=srv.serve_forever, daemon=True, name="http").start()
    return srv
