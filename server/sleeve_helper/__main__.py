"""sleeve-helper: run the helper, or print its pairing code / file locations."""
from __future__ import annotations

import argparse
import os
import logging
import signal
import sys
import threading
import time
import webbrowser
from pathlib import Path

from .config import DEFAULT_PORT, VERSION, Settings, home_dir, lan_addresses


def build(settings: Settings, workers: int = 2, slots=None):
    from .api import Api
    from .jobs import Downloader
    from .sources.youtube import YouTube, YouTubeMusic
    from .store import Store
    from .sync import Syncer
    from .web import Web
    store = Store(settings.home / "library.db")
    from .sources.soundcloud import SoundCloud
    from .sources.others import Deezer, Qobuz, Tidal
    from .sources.spotify import Spotify
    sources = {"ytmusic": YouTubeMusic(settings.source("ytmusic"), settings.home), "youtube": YouTube(settings.source("youtube"), settings.home),
               "spotify": Spotify(settings.source("spotify"), lambda **kw: settings.update_source("spotify", **kw)),
               "soundcloud": SoundCloud(settings.source("soundcloud")),
               "deezer": Deezer(settings.source("deezer")),
               "qobuz": Qobuz(settings.source("qobuz"), lambda **kw: settings.update_source("qobuz", **kw)),
               "tidal": Tidal(settings.source("tidal"), lambda **kw: settings.update_source("tidal", **kw))}
    dl = Downloader(store, settings, workers, slots)
    dl.ytm = sources["ytmusic"]   # finds songs with no audio of their own (Spotify, Deezer, Qobuz, Tidal, exports) on YouTube Music
    syncer = Syncer(store, settings, dl, sources)
    sources["tidal"].on_signed_in = syncer.start
    api = Api(store, settings, dl, syncer, sources)
    web = Web(api, settings, store, syncer, dl, sources)
    return store, sources, dl, syncer, api, web


def owner(settings: Settings):
    from .hub import Person
    return Person("", settings, build(settings))


def run(args):
    from .server import answer_discovery, serve
    settings = Settings(home_dir())
    if args.port:
        settings.update(port=args.port)
    if args.music_dir:
        settings.update(music_dir=args.music_dir)
    if os.environ.get("SLEEVE_HELPER_LOCAL") == "1":
        import secrets
        # short enough to type on a phone; good for this run only, and the Kindle's firewall
        # opens the port only while its "Set up from your phone" screen is showing
        settings.update(phone_key="".join(secrets.choice("abcdefghjkmnpqrstuvwxyz23456789") for _ in range(6)))
    own = owner(settings)
    syncer, api, web = own.syncer, own.api, own.web
    port = settings["port"]
    if os.environ.get("SLEEVE_HELPER_LOCAL") != "1":
        from .hub import FrontDoor, Hub
        web.door = FrontDoor(Hub(settings.home, own))
        if web.door.hub.public_url:
            try:
                web.door.start()
                settings.away_url = web.door.hub.public_url
            except OSError as e:
                logging.getLogger("sleeve").warning("away from home is off: port %d: %s", web.door.port, e)
    serve(api, web, port, args.host)
    if not args.no_discovery:
        answer_discovery(settings, port)
    log = logging.getLogger("sleeve")
    log.info("Sleeve Helper %s at http://localhost:%d/  (Kindles: %s)", VERSION, port,
             ", ".join(f"{a}:{port}" for a in lan_addresses()))
    log.info("pairing code: %s", settings["pair_code"])
    if args.open:
        threading.Timer(0.5, lambda: webbrowser.open(f"http://localhost:{port}/")).start()
    syncer.queue_mirror()
    wait_for_end()


def host(args):
    """On a server: only the proxy reaches it, nothing on the local network. See HOSTING.md."""
    from .hub import FrontDoor, Hub, check_public_url
    fresh = not (home_dir() / "settings.json").exists()
    settings = Settings(home_dir())
    if fresh:
        settings.update(mirror=False)       # a rented disk is small; the settings page can turn it on
    own = owner(settings)
    hub = Hub(settings.home, own, args.workers)
    try:
        url = check_public_url(args.public_url or hub.public_url)
    except ValueError as e:
        sys.exit(str(e))
    hub.configure(public_url=url, name=args.name, quota_gb=args.quota_gb, workers=args.workers, accounts=args.accounts)
    settings.away_url = url
    FrontDoor(hub, args.port or DEFAULT_PORT, args.bind, args.trust_proxy).start()
    if not hub.accounts.person(hub.conf["owner"]):
        print(f"\nOpen this to set your password:\n\n    {url}/join?t={hub.accounts.invite('admin')}\n", flush=True)
    own.syncer.queue_mirror()
    wait_for_end()


def invite(args):
    from .hub import Hub
    hub = Hub(home_dir())
    if not hub.public_url:
        sys.exit("Turn on Away from home first, or run sleeve-helper host --public-url https://…")
    if args.reset is not None:
        p = hub.accounts.by_name(args.reset) if args.reset else hub.accounts.person(hub.conf["owner"])
        if not p:
            sys.exit(f"No account called {args.reset}" if args.reset else "No password is set yet")
        token = hub.accounts.invite("reset", p["uid"], f"Password for {p['name']}")
    elif not hub.many:
        sys.exit("Accounts are off. Turn them on on the Password page, or run sleeve-helper host --accounts")
    else:
        token = hub.accounts.invite("join", note=args.note)
    print(f"{hub.public_url}/join?t={token}")


def wait_for_end():
    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *a: stop.set())
    signal.signal(signal.SIGTERM, lambda *a: stop.set())
    while not stop.is_set():
        stop.wait(1 if os.name == "nt" else 3600)   # signals interrupt it, except on Windows
    logging.getLogger("sleeve").info("bye")


def main(argv=None):
    p = argparse.ArgumentParser(prog="sleeve-helper", description="Your streaming libraries, served to Sleeve on a Kindle.")
    p.add_argument("--version", action="version", version=VERSION)
    p.add_argument("-v", "--verbose", action="store_true")
    sub = p.add_subparsers(dest="cmd")
    r = sub.add_parser("run", help="run the helper (the default)")
    for sp in (p, r):
        sp.add_argument("--port", type=int, default=0)
        sp.add_argument("--host", default="0.0.0.0")
        sp.add_argument("--music-dir", default="")
        sp.add_argument("--open", action="store_true", help="open the settings page")
        sp.add_argument("--no-discovery", action="store_true")
    sub.add_parser("code", help="print the pairing code")
    sub.add_parser("where", help="print where the helper keeps its files")
    h = sub.add_parser("host", help="run it on a server, behind an https proxy")
    h.add_argument("--accounts", action=argparse.BooleanOptionalAction, default=None, help="let other people have accounts")
    h.add_argument("--public-url", default="", help="its https:// address")
    h.add_argument("--name", default=None, help="what Kindles call this server")
    h.add_argument("--port", type=int, default=0)
    h.add_argument("--bind", default="127.0.0.1", help="address to listen on (127.0.0.1)")
    h.add_argument("--trust-proxy", action="append", default=[], metavar="ADDRESS",
                   help="where the proxy connects from, if not this computer")
    h.add_argument("--quota-gb", type=float, default=None, help="space for each invited person (5)")
    h.add_argument("--workers", type=int, default=None, help="downloads at once for invited people (2)")
    i = sub.add_parser("invite", help="print a link for a new account or password")
    i.add_argument("--note", default="", help="who it's for")
    i.add_argument("--reset", nargs="?", const="", default=None, metavar="NAME", help="new password (yours, without a name)")
    args = p.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(name)s: %(message)s", datefmt="%H:%M:%S")
    logging.getLogger("urllib3").setLevel(logging.WARNING)
    if args.cmd == "code":
        print(Settings(home_dir())["pair_code"])
    elif args.cmd == "where":
        s = Settings(home_dir())
        print(f"settings and library: {s.home}\nmusic: {s.music_dir}")
    elif args.cmd == "host":
        host(args)
    elif args.cmd == "invite":
        invite(args)
    else:
        run(args)


if __name__ == "__main__":
    main()
