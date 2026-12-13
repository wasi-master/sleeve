"""Who may use a hosted helper: people, invites, browser sessions.

There is no open sign-up. Whoever runs the server makes one-time invite links.
Passwords are kept as scrypt hashes; invite and session tokens as SHA-256, so
a copy of this database signs nobody in."""
from __future__ import annotations

import hashlib
import os
import re
import secrets
import sqlite3
import threading
import time
from pathlib import Path

SCHEMA = """
CREATE TABLE IF NOT EXISTS people (
    uid TEXT PRIMARY KEY,
    name TEXT NOT NULL COLLATE NOCASE UNIQUE,
    password TEXT NOT NULL,
    admin INTEGER NOT NULL DEFAULT 0,
    disabled INTEGER NOT NULL DEFAULT 0,
    created_at REAL NOT NULL
);
CREATE TABLE IF NOT EXISTS invites (
    token TEXT PRIMARY KEY,       -- sha256
    kind TEXT NOT NULL,           -- join, admin, reset
    uid TEXT NOT NULL DEFAULT '', -- reset: whose password
    note TEXT NOT NULL DEFAULT '',
    expires REAL NOT NULL
);
CREATE TABLE IF NOT EXISTS sessions (
    token TEXT PRIMARY KEY,       -- sha256
    uid TEXT NOT NULL,
    expires REAL NOT NULL
);
"""

INVITE_DAYS = 7
SESSION_DAYS = 30
MIN_PASSWORD = 10


class AccountError(Exception):
    """A sentence fit to show the person."""


def digest(token: str) -> str:
    return hashlib.sha256(token.encode()).hexdigest()


_hashing = threading.BoundedSemaphore(2)      # scrypt takes 16 MB a go; a burst of sign-ins mustn't take it all


def hash_password(password: str, salt: bytes | None = None) -> str:
    salt = salt or os.urandom(16)
    with _hashing:
        h = hashlib.scrypt(password.encode(), salt=salt, n=2 ** 14, r=8, p=1, dklen=32)
    return f"scrypt${salt.hex()}${h.hex()}"


def password_matches(password: str, stored: str) -> bool:
    _, salt, _ = stored.split("$")
    return secrets.compare_digest(hash_password(password, bytes.fromhex(salt)), stored)


_NOBODY = "scrypt$" + "00" * 16 + "$" + "00" * 32    # an unknown name takes as long to refuse as a wrong password


class Accounts:
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        # the command line (sleeve-helper invite) opens it too, while the server runs
        self.db = sqlite3.connect(str(path), check_same_thread=False, isolation_level=None, timeout=10)
        self.db.row_factory = sqlite3.Row
        self.lock = threading.RLock()
        with self.lock:
            self.db.execute("PRAGMA journal_mode=WAL")
            self.db.executescript(SCHEMA)
        try:
            os.chmod(path, 0o600)
        except OSError:
            pass

    def q(self, sql: str, args=()) -> list[dict]:
        with self.lock:
            return [dict(r) for r in self.db.execute(sql, args).fetchall()]

    # ---- people ----

    def people(self) -> list[dict]:
        return self.q("SELECT * FROM people ORDER BY created_at")

    def person(self, uid: str) -> dict | None:
        rows = self.q("SELECT * FROM people WHERE uid=?", (uid,))
        return rows[0] if rows else None

    def by_name(self, name: str) -> dict | None:
        rows = self.q("SELECT * FROM people WHERE name=?", (name.strip(),))
        return rows[0] if rows else None

    @staticmethod
    def check_password(password: str) -> None:
        if len(password) < MIN_PASSWORD:
            raise AccountError(f"Use at least {MIN_PASSWORD} characters")
        if len(password) > 200:
            raise AccountError("That password is too long")

    def sign_in(self, name: str, password: str) -> dict | None:
        p = self.by_name(name)
        good = password_matches(password[:200], p["password"] if p else _NOBODY)
        return p if p and good and not p["disabled"] else None

    def set_password(self, uid: str, password: str) -> None:
        self.check_password(password)
        self.q("UPDATE people SET password=? WHERE uid=?", (hash_password(password), uid))
        self.q("DELETE FROM sessions WHERE uid=?", (uid,))    # signed out everywhere

    def rename(self, uid: str, name: str) -> None:
        name = " ".join(name.split())
        if not re.fullmatch(r"[\w .'\-]{2,40}", name):
            raise AccountError("Names are 2 to 40 letters, digits or spaces")
        other = self.by_name(name)
        if other and other["uid"] != uid:
            raise AccountError("That name is taken")
        self.q("UPDATE people SET name=? WHERE uid=?", (name, uid))

    def set_disabled(self, uid: str, off: bool) -> None:
        self.q("UPDATE people SET disabled=? WHERE uid=?", (int(off), uid))
        if off:
            self.q("DELETE FROM sessions WHERE uid=?", (uid,))

    def remove(self, uid: str) -> None:
        with self.lock:
            for t in ("sessions", "invites", "people"):
                self.q(f"DELETE FROM {t} WHERE uid=?", (uid,))

    # ---- invites ----

    def invite(self, kind: str = "join", uid: str = "", note: str = "") -> str:
        token = secrets.token_urlsafe(24)
        self.q("DELETE FROM invites WHERE expires<?", (time.time(),))
        self.q("INSERT INTO invites VALUES (?,?,?,?,?)",
               (digest(token), kind, uid, note[:60], time.time() + INVITE_DAYS * 86400))
        return token

    def invites(self) -> list[dict]:
        return self.q("SELECT * FROM invites WHERE expires>? ORDER BY expires", (time.time(),))

    def look_invite(self, token: str) -> dict | None:
        rows = self.q("SELECT * FROM invites WHERE token=? AND expires>?", (digest(token), time.time()))
        return rows[0] if rows else None

    def cancel_invite(self, token_hash: str) -> None:
        self.q("DELETE FROM invites WHERE token=?", (token_hash,))

    def accept(self, token: str, name: str, password: str) -> dict:
        """Uses up an invite: a new account, or a new password for an old one."""
        name = " ".join(name.split())
        self.check_password(password)
        hashed = hash_password(password)
        with self.lock:
            inv = self.look_invite(token)
            if not inv:
                raise AccountError("This link has expired. Ask for a new one.")
            if inv["kind"] != "reset":
                if not re.fullmatch(r"[\w .'\-]{2,40}", name):
                    raise AccountError("Names are 2 to 40 letters, digits or spaces")
                if self.by_name(name):
                    raise AccountError("That name is taken")
            # two requests with the same link: only the one that deletes it goes on
            if self.db.execute("DELETE FROM invites WHERE token=?", (digest(token),)).rowcount != 1:
                raise AccountError("This link has expired. Ask for a new one.")
            if inv["kind"] == "reset":
                self.q("UPDATE people SET password=? WHERE uid=?", (hashed, inv["uid"]))
                self.q("DELETE FROM sessions WHERE uid=?", (inv["uid"],))
                p = self.person(inv["uid"])
                if not p:
                    raise AccountError("That account is gone")
                return p
            uid = secrets.token_hex(6)
            self.q("INSERT INTO people (uid, name, password, admin, created_at) VALUES (?,?,?,?,?)",
                   (uid, name, hashed, int(inv["kind"] == "admin"), time.time()))
            return self.person(uid)

    # ---- browser sessions ----

    def open_session(self, uid: str) -> str:
        token = secrets.token_urlsafe(32)
        self.q("DELETE FROM sessions WHERE expires<?", (time.time(),))
        self.q("INSERT INTO sessions VALUES (?,?,?)", (digest(token), uid, time.time() + SESSION_DAYS * 86400))
        return token

    def session(self, token: str) -> dict | None:
        if not token:
            return None
        rows = self.q("SELECT p.* FROM sessions s JOIN people p ON p.uid=s.uid "
                      "WHERE s.token=? AND s.expires>? AND p.disabled=0", (digest(token), time.time()))
        return rows[0] if rows else None

    def close_session(self, token: str) -> None:
        self.q("DELETE FROM sessions WHERE token=?", (digest(token),))


class Limiter:
    """At most `count` events per `window` seconds for each key."""

    def __init__(self, count: int, window: float):
        self.count, self.window = count, window
        self.seen: dict[str, list[float]] = {}
        self.lock = threading.Lock()

    def _recent(self, key: str, now: float) -> list[float]:
        return [t for t in self.seen.get(key, ()) if now - t < self.window]

    def full(self, key: str) -> bool:
        with self.lock:
            return len(self._recent(key, time.time())) >= self.count

    def hit(self, key: str) -> bool:
        """Counts one. False when it's over the limit."""
        now = time.time()
        with self.lock:
            if len(self.seen) > 10000:      # forget the idle ones
                self.seen = {k: v for k, v in self.seen.items() if v and now - v[-1] < self.window}
            got = self._recent(key, now)
            if len(got) >= self.count:
                self.seen[key] = got
                return False
            self.seen[key] = got + [now]
            return True
