#!/usr/bin/env python3
"""Makes the browser demo's library (library.tar): songs with tags and lengths
but no sound in them, drawn covers, lyrics, playlists, podcasts and stations.
Every artist, show and station is invented. "@123@" in a text file means 123
seconds before the demo is opened. Needs Pillow.
    web/make-library.py OUT.tar"""
import io, math, random, struct, sys, tarfile
from PIL import Image, ImageDraw

MUSIC, DATA = "mnt/us/music", "mnt/us/.sleeve"
DAY = 86400
files = {}

ALBUMS = [  # artist, album, year, genre, cover, [(title, seconds)]
    ("Marlow Reed", "Lanterns on the Canal", 2021, "Folk", "moon", [("Slow Boat Morning", 214), ("Lanterns on the Canal", 251), ("Copper Kettle", 187), ("The Lock Keeper", 305), ("Reeds", 142), ("Towpath", 233), ("Frost on the Ropes", 268), ("Last Bridge Home", 322)]),
    ("Marlow Reed", "Small Weather", 2017, "Folk", "rain", [("Drizzle", 176), ("Small Weather", 229), ("Coat Pockets", 201), ("A Window in March", 260), ("Barometer", 194), ("Clearing", 281)]),
    ("Night Ferry", "Harbour Lights", 2023, "Electronic", "waves", [("Departure", 98), ("Sodium", 287), ("Harbour Lights", 341), ("Car Deck", 265), ("Upper Saloon", 312), ("Channel Buoy", 244), ("Four in the Morning", 398), ("Arrival", 121)]),
    ("Night Ferry", "Timetables", 2019, "Electronic", "bars", [("Platform", 203), ("Connections", 276), ("Delayed", 331), ("Timetables", 298), ("Sleeper Car", 415)]),
    ("The Paper Kites Club", "Windy Saturday", 2020, "Indie", "kite", [("String", 168), ("Windy Saturday", 205), ("Bicycle Bells", 191), ("Lemonade Stand", 179), ("Up on the Roof Again", 222), ("Grass Stains", 187), ("Tangled", 240), ("Home Before Dark", 213)]),
    ("Odile Marchetti", "Études for a Quiet House", 2018, "Classical", "steps", [("Étude No. 1 in C minor: The Staircase", 194), ("Étude No. 2 in A major: Kitchen Light", 231), ("Étude No. 3 in F minor: Clock", 173), ("Étude No. 4 in D major: The Cat", 148), ("Étude No. 5 in E minor: Rain Gutter", 266), ("Étude No. 6 in G major: Closing the Shutters", 342)]),
    ("Henrik Sand Trio", "Blue Hour, Vesterbro", 2015, "Jazz", "sun", [("Blue Hour", 386), ("Vesterbro", 412), ("Two Coffees", 297), ("Wet Cobbles", 351), ("Number 7 Tram", 329), ("Closing Time", 448)]),
    ("Henrik Sand Trio", "Standards We Made Up", 2022, "Jazz", "circles", [("If I Were a Trumpet", 305), ("My Funny Neighbour", 342), ("Autumn Invoices", 288), ("Round About Half Past", 367), ("Take the Stairs", 254)]),
    ("Glasshouse", "Tall Plants", 2024, "Rock", "leaf", [("Greenhouse Effect", 224), ("Tall Plants", 198), ("Pollen", 211), ("Root Bound", 256), ("Secateurs", 163), ("Compost Heart", 239), ("Frost Warning", 274), ("Perennial", 301)]),
    ("Juniper & the Long Way", "Gas Station Flowers", 2016, "Country", None, [("Gas Station Flowers", 216), ("Two Lane", 248), ("Ohio Is a Feeling", 232), ("Motel Ice", 195), ("The Long Way", 287), ("Postcards", 203)]),
    ("Safia Noor", "Monsoon Radio", 2022, "Soul", None, [("Static", 64), ("Monsoon Radio", 244), ("Rooftop", 218), ("Mango Season", 209), ("Umbrella", 231), ("Power Cut", 267), ("Puddles", 190), ("Dry Again", 254)]),
    ("Various Artists", "Songs for Long Trains", 2023, "Compilation", "bars", [("Northbound / Night Ferry", 252), ("Window Seat / Marlow Reed", 221), ("Trolley Service / Glasshouse", 187), ("Tunnel / Safia Noor", 239), ("Quiet Coach / Odile Marchetti", 203)]),
]
BOOK = ("H. G. Wells", "The Time Machine", 1895, "Audiobook", "clock", [("Introduction", 1084), ("The Machine", 751), ("The Time Traveller Returns", 1119), ("Time Travelling", 1096), ("In the Golden Age", 862), ("The Sunset of Mankind", 1025), ("A Sudden Shock", 1846), ("Explanation", 1513), ("The Morlocks", 1066), ("When Night Came", 1341)])

LYRICS = """[ti:Lanterns on the Canal]
[00:12.00]The evening lets its shutters down
[00:17.50]The water takes the light
[00:23.00]A slow boat slides through half the town
[00:28.50]And carries off the night
[00:36.00]Lanterns on the canal
[00:41.50]One for every name
[00:47.00]Lanterns on the canal
[00:52.50]None of them the same
[01:04.00]You said you'd wait beside the lock
[01:09.50]With bread and yesterday's news
[01:15.00]I counted every bridge and clock
[01:20.50]I wore right through my shoes
[01:28.00]Lanterns on the canal
[01:33.50]Yellow, white and red
[01:39.00]Lanterns on the canal
[01:44.50]I followed where they led
[01:58.00]And if the winter holds the gate
[02:04.00]And ice grows on the line
[02:10.00]I'll keep a candle burning late
[02:16.00]You'll know which boat is mine
[02:26.00]Lanterns on the canal
[02:31.50]Going out to sea
[02:37.00]Lanterns on the canal
[02:42.50]Leave one on for me
"""


def put(path, data):
    files[path] = data.encode() if isinstance(data, str) else data


def flac(secs, tags):
    """A FLAC file with everything but the music."""
    info = struct.pack(">HH", 4096, 4096) + bytes(6) + struct.pack(">Q", 44100 << 44 | 1 << 41 | 15 << 36 | int(secs * 44100)) + bytes(16)
    note = b"demo"
    vc = struct.pack("<I", len(note)) + note + struct.pack("<I", len(tags))
    for k, v in tags:
        t = f"{k}={v}".encode()
        vc += struct.pack("<I", len(t)) + t
    return b"fLaC" + bytes([0]) + len(info).to_bytes(3, "big") + info + bytes([0x84]) + len(vc).to_bytes(3, "big") + vc


def cover(kind, seed):
    """A flat picture in a few grays: they survive the e-ink panel well."""
    N = 1200
    r = random.Random(seed)
    im = Image.new("L", (N, N), 235)
    d = ImageDraw.Draw(im)
    disc = lambda x, y, s, c: d.ellipse([x - s, y - s, x + s, y + s], fill=c)
    if kind == "moon":
        d.rectangle([0, 0, N, N], fill=40); disc(800, 380, 190, 240)
        d.rectangle([0, 800, N, N], fill=20)
        for i in range(9):
            w = 190 - i * 16; y = 840 + i * 38
            d.rectangle([800 - w, y, 800 + w, y + 14], fill=230 - i * 18)
    elif kind == "rain":
        d.rectangle([0, 0, N, N], fill=205)
        for _ in range(170):
            x, y, l = r.randrange(-100, N), r.randrange(-50, N), r.randrange(60, 190)
            d.line([x, y, x + l * .35, y + l], fill=r.choice([60, 110, 245]), width=9)
    elif kind == "waves":
        for j in range(13):
            pts = [(x, 160 + j * 85 + 46 * math.sin(x / 120 + j * .9)) for x in range(0, N + 20, 20)]
            d.polygon(pts + [(N, N), (0, N)], fill=225 - j * 16)
    elif kind == "bars":
        x = 0
        while x < N:
            w = r.choice([24, 40, 64, 110]); d.rectangle([x, 0, x + w, N], fill=r.choice([20, 70, 130, 190, 245])); x += w
        d.rectangle([0, 520, N, 680], fill=250)
    elif kind == "kite":
        d.rectangle([0, 0, N, N], fill=225)
        d.polygon([(700, 130), (960, 430), (620, 820), (440, 380)], fill=40)
        d.polygon([(700, 130), (960, 430), (640, 440)], fill=120)
        d.line([(620, 820), (520, 930), (560, 1030), (430, 1200)], fill=40, width=10)
    elif kind == "steps":
        d.rectangle([0, 0, N, N], fill=240)
        for i in range(8): d.rectangle([i * 150, 1050 - i * 130, N, 1200], fill=215 - i * 25)
    elif kind == "sun":
        d.rectangle([0, 0, N, N], fill=90); disc(600, 640, 340, 225)
        for i in range(7): d.rectangle([0, 660 + i * 52, N, 672 + i * 52 + i * 5], fill=90)
        d.rectangle([0, 1010, N, N], fill=30)
    elif kind == "circles":
        d.rectangle([0, 0, N, N], fill=245)
        for x, y, s, c in [(380, 430, 290, 30), (800, 520, 230, 130), (560, 850, 250, 190), (900, 930, 120, 60)]: disc(x, y, s, c)
    elif kind == "leaf":
        d.rectangle([0, 0, N, N], fill=25)
        for i in range(7):
            y = 1060 - i * 140
            for s in (-1, 1):
                d.polygon([(600, y), (600 + s * 170, y - 190), (600 + s * (430 - i * 35), y - 210), (600 + s * 260, y - 50)], fill=230 if s > 0 else 170)
        d.line([(600, 1200), (600, 90)], fill=245, width=14)
    elif kind == "clock":
        d.rectangle([0, 0, N, N], fill=225); disc(600, 600, 440, 35); disc(600, 600, 395, 240)
        for i in range(12):
            a = i * math.pi / 6; d.line([600 + 330 * math.sin(a), 600 - 330 * math.cos(a), 600 + 372 * math.sin(a), 600 - 372 * math.cos(a)], fill=35, width=16)
        d.line([600, 600, 600, 310], fill=35, width=20); d.line([600, 600, 790, 720], fill=35, width=26)
    elif kind == "mic":
        d.rectangle([0, 0, N, N], fill=55); d.rounded_rectangle([450, 200, 750, 720], 150, fill=235)
        d.arc([350, 400, 850, 860], 0, 180, fill=235, width=34); d.line([600, 860, 600, 1010], fill=235, width=34); d.line([430, 1010, 770, 1010], fill=235, width=34)
    elif kind == "star":
        d.rectangle([0, 0, N, N], fill=15)
        for _ in range(140): disc(r.randrange(N), r.randrange(N), r.choice([3, 4, 6, 9]), r.choice([140, 200, 250]))
        disc(420, 760, 250, 190); d.ellipse([60, 690, 780, 830], outline=240, width=20)
    im = im.resize((600, 600), Image.LANCZOS)
    b = io.BytesIO()
    im.save(b, "JPEG", quality=86)
    return b.getvalue()


def fnv(s):
    h = 2166136261
    for c in s.encode(): h = (h ^ c) * 16777619 & 0xffffffff
    return h


paths = {}
for where, (artist, album, year, genre, art, songs) in [(MUSIC, a) for a in ALBUMS] + [(MUSIC + "/Audiobooks", BOOK)]:
    d = f"{where}/{artist}/{album}"
    if art: put(d + "/cover.jpg", cover(art, album))
    for i, (title, secs) in enumerate(songs, 1):
        who = artist
        if artist == "Various Artists": title, who = title.split(" / ")
        p = f"{d}/{i:02d} {title.replace(':', '')}.flac"
        tags = [("TITLE", title), ("ARTIST", who), ("ALBUMARTIST", artist), ("ALBUM", album), ("DATE", year), ("GENRE", genre), ("TRACKNUMBER", i), ("TRACKTOTAL", len(songs))]
        put(p, flac(secs, tags))
        paths[title] = "/" + p
put(paths["Lanterns on the Canal"][1:-5] + ".lrc", LYRICS)

lines = lambda names: "".join(paths[n] + "\n" for n in names)
put(MUSIC + "/Playlists/Sunday morning.m3u", lines(["Slow Boat Morning", "Copper Kettle", "Étude No. 2 in A major: Kitchen Light", "Two Coffees", "Drizzle", "Rooftop", "Lemonade Stand", "Reeds", "Clearing"]))
put(MUSIC + "/Playlists/Night drive.m3u", lines(["Sodium", "Harbour Lights", "Two Lane", "Delayed", "Four in the Morning", "Power Cut", "The Long Way"]))
put(MUSIC + "/Playlists/Reading.m3u", lines(["Blue Hour", "Étude No. 1 in C minor: The Staircase", "Étude No. 5 in E minor: Rain Gutter", "Sleeper Car", "Closing Time", "Upper Saloon"]))
put(DATA + "/favourites.m3u", lines(["Lanterns on the Canal", "Harbour Lights", "Monsoon Radio", "Windy Saturday", "Wet Cobbles", "Perennial"]))

rnd = random.Random(7)
plays = [(n, rnd.randrange(1, 30), rnd.randrange(2, 60) * DAY + rnd.randrange(DAY)) for n in rnd.sample(sorted(paths), 46) if n not in [c[0] for c in BOOK[5]]]
put(DATA + "/plays.tsv", "".join(f"{c}\t@{ago}@\t{paths[n]}\n" for n, c, ago in plays))
heard = [("Perennial", 4 * DAY), ("Monsoon Radio", 3 * DAY), ("Two Coffees", 2 * DAY), ("Windy Saturday", DAY + 9000), ("Sodium", DAY), ("The Machine", 30000), ("Lanterns on the Canal", 5000)]
put(DATA + "/history.tsv", "".join(f"@{ago}@\t{paths[n]}\n" for n, ago in heard))
put(DATA + "/resume.tsv", f"312.0\t{paths['The Machine']}\n")
put(DATA + "/bookmarks.tsv", f"{402.5}\t@{2 * DAY}@\t{paths['Introduction']}\tThe fourth dimension\n{118.0}\t@{DAY}@\t{paths['The Machine']}\tThe lever\n")

SHOWS = [
    ("a1b2c3d4", "The Long Platform", "Ines Halloran", "bars", "https://example.com/platform", [
        ("The last sleeper to the coast", 2712, "A night on a train that stops running next month, and the people who have worked it for thirty years."),
        ("Who winds the station clock?", 1986, "Every station clock in the county was once set by one person with a ladder."),
        ("Lost property", 2304, "Four thousand umbrellas, a cello and one very patient tortoise."),
        ("A timetable for birds", 2150, "The signalman who wrote down every swift that nested under platform two.")]),
    ("b2c3d4e5", "Slow Astronomy", "Tomas Wray", "star", "https://example.com/astronomy", [
        ("Looking at one star for a year", 3120, "What you notice when you point a small telescope at the same place every clear night."),
        ("Saturn with the naked eye", 2488, "Where to look this month, and why it doesn't twinkle."),
        ("The dark between", 2865, "How people found out that the night sky isn't empty.")]),
    ("c3d4e5f6", "Kitchen Table Radio", "Bea and Osman", "mic", "https://example.com/kitchen", [
        ("Soup, in order of difficulty", 1754, "We rank nine soups and lose a friend."),
        ("The good knife", 1602, "Sharpening, storing and forgiving."),
        ("What the neighbours cook", 1890, "Six doors, six dinners.")]),
]
feeds = ""
for n, (key, title, author, art, url, eps) in enumerate(SHOWS):
    put(f"{DATA}/podcasts/{key}.img", cover(art, title))
    rows = ""
    for i, (t, secs, desc) in enumerate(eps):
        ago = (n * 2 + 1 + i * 7) * DAY + 14000
        rows += f"e{n}{i}\t@{ago}@\t{secs}\t{secs * 16000}\tmp3\t{t}\t{url}/{i}.mp3\t{desc}\n"
    put(f"{DATA}/podcasts/{key}.tsv", rows)
    feeds += f"{key}\t{url}/feed.xml\t{title}\t{author}\t{url}/cover.jpg\t@{20 * DAY}@\t@600@\t@{(n * 2 + 1) * DAY + 14000}@\t{len(eps)}\n"
put(DATA + "/podcasts/feeds.tsv", feeds)
put(DATA + "/podcasts/played.txt", "a1b2c3d4/e02\na1b2c3d4/e03\nc3d4e5f6/e22\n")

stations = ""
for name, tags, country, rate, art in [("Radio Towpath", "folk, acoustic", "Ireland", 128, "moon"), ("Third Coffee FM", "jazz, late night", "Denmark", 192, "circles"), ("Glass Ceiling Classical", "classical, piano", "Italy", 256, "steps"), ("Static & Friends", "ambient, electronic", "Iceland", 96, None)]:
    url = "https://example.com/radio/" + name.split()[0].lower()
    if art: put(f"{DATA}/radio/{fnv(url):08x}.img", cover(art, name))
    stations += f"{name}\t{url}\t{url + '.png' if art else ''}\t{tags}\t{country}\tMP3\t{rate}\t\n"
put(DATA + "/radio/stations.tsv", stations)

with tarfile.open(sys.argv[1], "w", format=tarfile.USTAR_FORMAT, encoding="utf-8") as t:
    for p in sorted(files):
        i = tarfile.TarInfo(p)
        i.size = len(files[p])
        t.addfile(i, io.BytesIO(files[p]))
print(f"{len(files)} files, {sum(map(len, files.values())) // 1024} KB")
