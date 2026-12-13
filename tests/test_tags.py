"""Changes tags in real files of every kind and checks the result with mutagen
and ffmpeg: the new values are there, everything else is as it was, and the
sound is the same to the byte.

    tests/run-tags.sh

Needs ffmpeg. Files are made here, in a temporary folder."""
import io, os, random, struct, subprocess, sys, tempfile
from mutagen import File, id3, flac, mp4
from mutagen.oggopus import OggOpus
from mutagen.oggvorbis import OggVorbis

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SLEEVE = os.environ.get("SLEEVE") or os.path.join(ROOT, "build/host/sleeve")
T = tempfile.mkdtemp()
fails = checks = 0


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print("FAILED", what)


def ff(*a):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *a], check=True)


def sound(p):
    return subprocess.run(["ffmpeg", "-v", "error", "-i", p, "-map", "0:a", "-c", "copy", "-f", "md5", "-"],
                          capture_output=True, text=True, check=True).stdout


def decodes(p):
    r = subprocess.run(["ffmpeg", "-v", "error", "-xerror", "-i", p, "-map", "0:a", "-f", "md5", "-"], capture_output=True, text=True)
    return r.stdout if not r.returncode and not r.stderr else r.stderr


def tag(p, *a):
    r = subprocess.run([SLEEVE, "tag", p, *a], capture_output=True, text=True)
    if r.returncode:
        return {"error": r.stdout.strip()}
    return dict(l.split("=", 1) for l in r.stdout.splitlines() if "=" in l)


def make(name, *codec):
    p = os.path.join(T, name)
    ff("-f", "lavfi", "-i", "sine=f=330:d=12", "-f", "lavfi", "-i", "anoisesrc=d=12:a=0.2", "-filter_complex", "amerge=2", *codec, p)
    return p


WANT = dict(title="Né en été 日本 🎵", artist="One; Two", album="An album", albumartist="Various", genre="Jazz; Funk", year="1999-04-02",
            track="3/12", disc="1/2")
jpg, png, big = (os.path.join(T, n) for n in ("c.jpg", "c.png", "big.jpg"))
ff("-f", "lavfi", "-i", "testsrc=s=300x300", "-frames:v", "1", jpg)
ff("-f", "lavfi", "-i", "testsrc=s=200x200", "-frames:v", "1", png)
ff("-f", "lavfi", "-i", "nullsrc=s=1200x1200,geq=random(1)*255:128:128", "-frames:v", "1", "-q:v", "2", big)

# The kinds, each also in the shapes other programs leave them in
files = {}
files["plain.mp3"] = make("plain.mp3", "-c:a", "libmp3lame", "-b:a", "128k", "-id3v2_version", "0", "-write_xing", "0")
files["vbr.mp3"] = make("vbr.mp3", "-c:a", "libmp3lame", "-q:a", "4", "-id3v2_version", "3", "-write_id3v1", "1", "-metadata", "title=Old")
files["a.flac"] = make("a.flac", "-c:a", "flac")
files["v.ogg"] = make("v.ogg", "-c:a", "vorbis", "-strict", "-2", "-ac", "2")
files["o.opus"] = make("o.opus", "-c:a", "libopus")
files["last.m4a"] = make("last.m4a", "-c:a", "aac")
files["first.m4a"] = make("first.m4a", "-c:a", "aac", "-movflags", "+faststart")
files["lossless.m4b"] = make("lossless.m4b", "-c:a", "alac", "-movflags", "+faststart")


def mp3_copy(name, f, **save):
    p = os.path.join(T, name)
    with open(files["plain.mp3"], "rb") as a, open(p, "wb") as b:
        b.write(a.read())
    t = id3.ID3()
    f(t)
    t.save(p, **save)
    files[name] = p
    return p


JPG = open(jpg, "rb").read()


def rich(t):
    t.add(id3.TIT2(encoding=1, text="Old title"))
    t.add(id3.TPE1(encoding=3, text=["First", "Second"]))
    t.add(id3.TCOM(encoding=3, text="A composer"))
    t.add(id3.COMM(encoding=1, lang="eng", desc="note", text="Ünïcode comment"))
    t.add(id3.TXXX(encoding=3, desc="replaygain_track_gain", text="-6.50 dB"))
    t.add(id3.USLT(encoding=1, lang="eng", desc="", text="Words\nand words"))
    t.add(id3.APIC(encoding=0, mime="image/jpeg", type=4, desc="back", data=JPG))
    t.add(id3.PRIV(owner="x", data=b"\xff\x00\xff\xe0\x00\xff"))


mp3_copy("v24.mp3", rich, v2_version=4)
mp3_copy("v23.mp3", rich, v2_version=3, v1=2)

# a 2.4 tag, all of it unsynchronised, as some programs do
def unsync(d):
    o = bytearray()
    for i, c in enumerate(d):
        o.append(c)
        if c == 0xFF and (i + 1 == len(d) or d[i + 1] == 0 or d[i + 1] >= 0xE0):
            o.append(0)
    return bytes(o)


def ss(n): return bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])


raw = open(files["plain.mp3"], "rb").read()
pic = b"\0image/jpeg\0\3\0" + JPG
u = unsync(pic)
body = b"TIT2" + ss(6) + b"\0\0" + b"\x03Title"
body += b"APIC" + ss(len(u) + 4) + b"\0\x03" + ss(len(pic)) + u
files["unsync.mp3"] = os.path.join(T, "unsync.mp3")
open(files["unsync.mp3"], "wb").write(b"ID3\4\0\x80" + ss(len(body)) + body + raw)
check(tag(files["unsync.mp3"])["cover"] == str(len(JPG)), "an unsynchronised cover reads whole")

# iTunes's 2.4 with 2.3 sizes
body = b"APIC" + struct.pack(">I", len(pic)) + b"\0\0" + pic + b"TIT2" + struct.pack(">I", 6) + b"\0\0" + b"\x03Title"
files["itunes.mp3"] = os.path.join(T, "itunes.mp3")
open(files["itunes.mp3"], "wb").write(b"ID3\4\0\0" + ss(len(body) + 50) + body + b"\0" * 50 + raw)
check(tag(files["itunes.mp3"])["title"] == "Title", "iTunes sizes")

# 2.2
def f22(i, d): return i + struct.pack(">I", len(d))[1:] + d
body = f22(b"TT2", b"\0Old title") + f22(b"TCM", b"\0A composer") + f22(b"PIC", b"\0JPG\x04\0" + JPG) + f22(b"TP1", b"\0Somebody")
files["v22.mp3"] = os.path.join(T, "v22.mp3")
open(files["v22.mp3"], "wb").write(b"ID3\2\0\0" + ss(len(body) + 9) + body + b"\0" * 9 + raw)

# FLAC with an ID3 tag in front, one with no comments at all, one with pictures
t = io.BytesIO()
files["id3.flac"] = os.path.join(T, "id3.flac")
h = os.path.join(T, "h.mp3")
x = id3.ID3(); x.add(id3.TIT2(encoding=3, text="In front")); x.save(h)
open(files["id3.flac"], "wb").write(open(h, "rb").read() + open(files["a.flac"], "rb").read())
d = open(files["a.flac"], "rb").read()
files["bare.flac"] = os.path.join(T, "bare.flac")
at = 4
while True:
    last, n = d[at] & 128, int.from_bytes(d[at + 1:at + 4], "big")
    if at == 4: first = d[at:at + 4 + n]
    at += 4 + n
    if last: break
open(files["bare.flac"], "wb").write(b"fLaC" + bytes([128]) + first[1:] + d[at:])
files["pics.flac"] = os.path.join(T, "pics.flac")
open(files["pics.flac"], "wb").write(d)
f = flac.FLAC(files["pics.flac"])
f["composer"] = "A composer"; f["title"] = ["One", "Two"]; f["replaygain_track_gain"] = "-6.50 dB"
for ty in (3, 4):
    q = flac.Picture(); q.type = ty; q.mime = "image/jpeg"; q.data = JPG; f.add_picture(q)
f.save()

# chapters and other atoms in an audiobook
m = mp4.MP4(files["first.m4a"])
m["\xa9wrt"] = ["A composer"]; m["----:com.apple.iTunes:replaygain_track_gain"] = [mp4.MP4FreeForm(b"-6.50 dB")]; m["\xa9nam"] = ["Old"]
m["cpil"] = True
m.save()

for name, p in files.items():
    s0, d0, mt = sound(p), decodes(p), os.stat(p).st_mtime
    check(len(d0) < 60, name + " decodes to begin with: " + d0)
    r = tag(p, *[f"{k}={v}" for k, v in WANT.items()], "cover=" + jpg)
    for k, v in WANT.items():
        check(r.get(k) == v, f"{name}: {k} is {r.get(k)!r} {r.get('error', '')}")
    check(r.get("cover") == str(len(JPG)), f"{name}: cover {r.get('cover')}")
    check(sound(p) == s0 and decodes(p) == d0, name + ": the sound")
    check(int(os.stat(p).st_mtime) == int(mt) + 2, name + ": its age")
    # what another program makes of it
    f = File(p)
    if name.endswith("mp3"):
        check(f["TIT2"].text[0] == WANT["title"] and f["TALB"].text[0] == "An album" and f["TRCK"].text[0] == "3/12", name + " for mutagen")
        check(any(a.type == 3 and a.data == JPG for a in f.tags.getall("APIC")), name + ": front cover for mutagen")
        check(f.tags.version[:2] == ((2, 4) if name in ("v24.mp3", "unsync.mp3", "itunes.mp3") else (2, 3)), f"{name}: version {f.tags.version}")
    elif name.endswith(("flac", "ogg", "opus")):
        check(f["title"] == [WANT["title"]] and f["artist"] == ["One", "Two"] and f["genre"] == ["Jazz", "Funk"], name + " for mutagen")
        if name.endswith("flac"):
            q = [x for x in f.pictures if x.type == 3]
            check(len(q) == 1 and q[0].data == JPG and q[0].width == 300, name + ": one front cover")
    else:
        check(f["\xa9nam"] == [WANT["title"]] and f["trkn"] == [(3, 12)] and f["disk"] == [(1, 2)] and bytes(f["covr"][0]) == JPG, name + " for mutagen")
    if name in ("v24.mp3", "v23.mp3"):
        check(f["TCOM"].text[0] == "A composer" and f["COMM:note:eng"].text[0] == "Ünïcode comment" and f["TXXX:replaygain_track_gain"].text[0] == "-6.50 dB"
              and f["USLT::eng"].text == "Words\nand words" and f["PRIV:x:\xff\0\xff\xe0\0\xff" if 0 else [k for k in f.keys() if k.startswith("PRIV")][0]].data == b"\xff\x00\xff\xe0\x00\xff", name + ": the rest is kept")
        check(sorted(a.type for a in f.tags.getall("APIC")) == [3, 4], name + ": back cover kept")
    if name == "v22.mp3":
        check(f["TCOM"].text[0] == "A composer" and sorted(a.type for a in f.tags.getall("APIC")) == [3, 4], "2.2: the rest is kept")
    if name == "pics.flac":
        check(f["composer"] == ["A composer"] and sorted(x.type for x in f.pictures) == [3, 4], "FLAC: the rest is kept")
    if name == "first.m4a":
        check(f["\xa9wrt"] == ["A composer"] and f["cpil"] and bytes(f["----:com.apple.iTunes:replaygain_track_gain"][0]) == b"-6.50 dB", "M4A: the rest is kept")
    # one thing only; a much bigger cover; everything off again
    r = tag(p, "title=Short")
    check(r.get("title") == "Short" and r.get("album") == "An album" and r.get("cover") == str(len(JPG)), name + ": one field")
    r = tag(p, "cover=" + big)
    check(r.get("cover") == str(os.path.getsize(big)) and sound(p) == s0 and decodes(p) == d0, name + ": a big cover " + r.get("error", ""))
    r = tag(p, "cover=" + png)
    check(r.get("cover") == str(os.path.getsize(png)), name + ": a PNG")
    r = tag(p, *[k + "=" for k in WANT], "cover=")
    check(r.get("cover") == "0" and not any(r.get(k) for k in WANT), f"{name}: all removed {r}")
    check(sound(p) == s0 and decodes(p) == d0, name + ": the sound at the end")
    r = tag(p, "title=" + "é" * 400)
    check(r.get("title", "").startswith("é" * 200) and not r.get("title", "").endswith("\ufffd"), name + ": a very long title " + r.get("error", ""))

# fragmented files, video beside the sound, damage, wrong names: refused, and untouched
frag = make("frag.m4a", "-c:a", "aac", "-movflags", "frag_keyframe+empty_moov")
wrong = os.path.join(T, "wrong.mp3")
open(wrong, "wb").write(open(files["a.flac"], "rb").read())
hurt = os.path.join(T, "hurt.mp3")
open(hurt, "wb").write(b"ID3\3\0\0" + ss(40) + b"TIT2" + struct.pack(">I", 900) + b"\0\0" + b"\0" * 30 + raw)
for p in (frag, wrong, hurt):
    b = open(p, "rb").read()
    r = tag(p, "title=New")
    check("error" in r and open(p, "rb").read() == b, f"{os.path.basename(p)}: refused: {r}")

# nonsense in: an answer, never a crash, and the file whole
random.seed(4)
for name in ("v24.mp3", "v23.mp3", "pics.flac", "v.ogg", "o.opus", "last.m4a", "first.m4a"):
    good = open(files[name], "rb").read()
    p = os.path.join(T, "fuzz" + os.path.splitext(name)[1])
    for k in range(60):
        b = bytearray(good)
        for _ in range(random.choice((1, 3, 12))):
            where = random.randrange(min(len(b), 6000)) if k % 3 else max(0, len(b) - 1 - random.randrange(5000))
            b[where] = random.randrange(256)
        if k % 10 == 9: b = b[:random.randrange(len(b))]
        open(p, "wb").write(b)
        r = subprocess.run([SLEEVE, "tag", p, "title=New", "track=2"], capture_output=True, text=True, errors="replace")
        check(r.returncode in (0, 1) and "Sanitizer" not in r.stderr, f"fuzz {name} {k}: {r.returncode} {r.stderr[-600:]}")
        if r.returncode: check(open(p, "rb").read() == b, f"fuzz {name} {k}: left alone")

print(f"{'FAILED' if fails else 'ok   '} tags: {checks - fails} of {checks}")
sys.exit(fails > 0)
