"""Small stand-ins for Jellyfin, Subsonic and Plex. argv: first port; uses it and the next one (the same server, moved).
GET /log returns the requests seen so far, one a line."""
import hashlib, json, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

PASS, seen = {"ann": "one", "bob": "two"}, []
LIBS = {"m1": ["s1", "s2"], "m2": ["s3"]}


class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def send(self, obj, status=200):
        b = obj if isinstance(obj, bytes) else json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json" if not isinstance(obj, bytes) else "audio/mpeg")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
        seen.append(self.path)
        if self.path.endswith("/Users/AuthenticateByName"):
            u = body.get("Username")
            if u not in PASS or PASS[u] != body.get("Pw"):
                return self.send({}, 401)
            return self.send({"AccessToken": "tok-" + u, "User": {"Id": "id-" + u}})
        self.send({}, 404)

    def do_GET(self):
        u = urlsplit(self.path)
        q = {k: v[0] for k, v in parse_qs(u.query).items()}
        p = u.path
        if p == "/log":
            b = "\n".join(seen).encode()
            return self.send(b)
        seen.append(self.path)
        if p == "/sleeve/info":
            return self.send({"app": "sleeve-helper", "name": "Fake helper", "id": "fake"})
        if p in ("/sleeve/search", "/sleeve/radio"):
            song = {"id": "n1", "title": "Found", "artist": "X", "album": "A", "albumId": "a"}
            return self.send({"online": [song], "entry": [song]})
        if p == "/System/Info/Public":
            return self.send({"ServerName": "Fake Jelly"})
        if p.startswith("/Users/"):
            if "tok-" + p.split("/")[2][3:] != self.headers.get("X-Emby-Token"):
                return self.send({}, 401)
            if p.endswith("/Views"):
                return self.send({"Items": [{"Id": "m1", "Name": "Music", "CollectionType": "music"},
                                            {"Id": "m2", "Name": "Audiobooks", "CollectionType": "music"},
                                            {"Id": "v", "Name": "Films", "CollectionType": "movies"}]})
            if p.endswith("/Items"):
                ids = LIBS.get(q.get("ParentId"), LIBS["m1"] + LIBS["m2"])
                return self.send({"TotalRecordCount": len(ids), "Items": [
                    {"Id": i, "Name": i, "Album": "A", "AlbumId": "a", "Artists": ["X"]} for i in ids]})
            return self.send({"Id": p.split("/")[-1], "MediaSources": [{"Container": "flac", "Bitrate": 900000,
                              "MediaStreams": [{"Type": "Audio", "Codec": "flac"}]}]})
        if p.startswith("/Audio/"):
            return self.send(b"ID3" + b"x" * 5000)
        if p.startswith("/rest/"):
            ok = q.get("u") in PASS and hashlib.md5((PASS[q["u"]] + q["s"]).encode()).hexdigest() == q["t"]
            if not ok:
                return self.send({"subsonic-response": {"status": "failed", "error": {"code": 40, "message": "no"}}})
            r, m = {"status": "ok"}, p[6:].split(".")[0]
            ids = {"1": ["s1", "s2"], "2": ["s3"]}.get(q.get("musicFolderId"), ["s1", "s2", "s3"])
            song = lambda i: {"id": i, "title": i, "album": "A", "albumId": "a", "artist": "X", "suffix": "flac", "bitRate": 900}
            if m == "getMusicFolders":
                r["musicFolders"] = {"musicFolder": [{"id": 1, "name": "Music"}, {"id": 2, "name": "Books"}]}
            elif m == "getAlbumList2":
                r["albumList2"] = {"album": [{"id": "a", "name": "A", "artist": "X"}]}
            elif m == "search3":
                r["searchResult3"] = {"song": [song(i) for i in ids]}
            elif m == "getSong":
                r["song"] = song(q["id"])
            elif m == "stream":
                return self.send(b"ID3" + b"x" * 5000)
            return self.send({"subsonic-response": r})
        if p.startswith("/library/sections"):
            if self.headers.get("X-Plex-Token") != "ptok":
                return self.send({}, 401)
            if p == "/library/sections":
                return self.send({"MediaContainer": {"Directory": [{"key": "3", "type": "artist", "title": "Music"},
                                 {"key": "4", "type": "movie", "title": "Films"}, {"key": "5", "type": "artist", "title": "Live"}]}})
            n = {"3": 2, "5": 1}[p.split("/")[3]]
            return self.send({"MediaContainer": {"totalSize": n, "Metadata": [{"ratingKey": str(i), "title": "t", "parentRatingKey": "a"} for i in range(n)]}})
        self.send({}, 404)


port = int(sys.argv[1])
threading.Thread(target=ThreadingHTTPServer(("127.0.0.1", port + 1), H).serve_forever, daemon=True).start()
ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
