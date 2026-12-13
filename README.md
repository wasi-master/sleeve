# Sleeve

A music player for jailbroken Kindles, built to look like a record shop rather than a settings menu. Album covers fill the screen, the type is set in Fraunces and Inter, and every control is big enough for a thumb. Written for the Kindle Paperwhite 12th generation on firmware 5.20.x (kindlehf). Audio goes out over Bluetooth through Amazon's own `mixersink`, so pair headphones in the Kindle settings first.

## Install

You need a jailbroken Kindle on firmware 5.16.3 or newer (kindlehf) and about 40 MB free. Every way below ends in the same place, so pick whichever suits you. `./build.sh` puts the files in `dist/release`.

**From a computer.** Connect the Kindle by USB and unzip `Sleeve-<version>.zip` onto its drive, merging the folders. Eject it, and Sleeve appears in the library, in KUAL/KUALA and, if you have it, in KOReader.

**With a tile.** Copy `Install-Sleeve.sh` into the `documents` folder and tap "Install Sleeve" in the library. It uses a `Sleeve-<version>.zip` lying at the top of the drive (copied as it is, not unzipped), or downloads one if there is none. The tile removes itself afterwards. Tiles need KindleModding's script support, as KUAL's own do.

**With one command**, over SSH or in kterm: `sh install.sh`, next to a zip on the drive or on its own to download.

**With KPM**, the KindleModding package manager. KPM installs from repositories, so `sleeve_<version>_kindlehf.kpkg` first has to be added to one with their `kpm-helper.py`. After that it is `kpm install sleeve`. Removing the package removes Sleeve but leaves your music, settings and history.

**From KOReader.** Unzip `Sleeve-KOReader-plugin.zip` into `koreader/plugins/`, restart KOReader and choose Tools › Install Sleeve music player. The same entry later opens Sleeve and can play, pause, skip, change the volume and set the sleep timer.

The downloads need an address in `package/releases.txt`. It is empty until Sleeve has a release page, and until then the last four take a zip from the drive.

To update, do any of these again, or open Settings › Add music › Upload over Wi-Fi and send the new zip from your phone. Settings › About & reset then shows "Update to …" with an Install button. An update checks that the new version runs before it replaces anything, and keeps the old one in `.sleeve-backup/app`. To remove Sleeve, run `install.sh --uninstall`.

Put albums in the `music` folder at the top of the drive, one folder per album (folders may nest; albums are grouped by their tags, with the folder name only as a fallback). MP3, FLAC, WAV, Ogg Vorbis, Opus and AAC (M4A/M4B/AAC files) are read; M3U/M3U8 files become playlists, and playlists can be created and edited in Sleeve, which writes them back to `music/Playlists/`.

Cover art comes from the embedded picture first, else `cover.jpg`, `folder.jpg`, `front.jpg`, `cover.png`, `folder.png`, `Cover.jpg`, `Folder.jpg` or `AlbumArt.jpg` in the album folder. Server albums fetch their covers from the server. Albums without art get a drawn sleeve.

## Using it

- Tap an album, artist, song or playlist. Swipe sideways to turn pages. The Library tabs are Albums, Artists, Songs, Playlists, Folders, Recent, Genres, Podcasts and Radio — turn them on or off and pick which one Sleeve opens on in Settings › Library (Genres starts off, so nine tabs don't crowd the row). Tap the A–Z label on a tab row to sort that tab (Albums and Songs also sort by Artist/Album, Recently added and Longest).
- Long-press a song or album for its menu: play next, add to queue, add to (or create) a playlist, go to album/artist, song radio, file info and more. The queue screen can reorder and remove entries.
- On Now Playing, swipe left or right to skip and down to go back. Tap the cover to pause. A sleep timer (15/30/45/60 minutes, with a fade-out; or end of track/queue) is on the Now Playing sheet, in the KOReader menu and in KUAL/KUALA.
- Settings › Sound has an equalizer with bass and treble shelves, balance and mono. "Edit the bands" opens a graph where up to ten bands can be dragged, added, removed or switched off; tap a number to type an exact frequency, amount or Q. "Load…" reads AutoEq and Equalizer APO text files from `music/Equalizer`, and the Wi-Fi upload page has a box to paste one into. The preamp sets itself so boosts don't clip, unless you choose a value. Settings › Playback has crossfade (0–12 s), ReplayGain volume levelling (off, by track or by album) and resume for long files. Display offers a light or dark theme, four text sizes that enlarge the whole page, an optional status bar (time, Wi-Fi, Bluetooth, battery), screen sleep timeout and a slower Now Playing clock to save battery.
- **Battery.** When nothing has played and nobody has touched the screen for 5 minutes, Sleeve shows its sleep screen and lets the Kindle suspend. The power button wakes it. Pressing the power button yourself does the same sooner. After a pause with headphones connected, the Kindle stays awake for 5 minutes so their button still works. Downloads, syncs and uploads finish first. Change the time in Settings › Display › Sleep when nothing plays. If you press play with no headphones connected, Sleeve tries the last pair for a minute, then pauses where you started. While music plays and the screen is left alone, the clock on Now Playing moves every half minute, and a touch brings it back to normal. When a server's songs are fetched is up to you as well: Settings › Storage, or the helper's own settings, has how many songs to get ahead, with a separate number for while the Kindle is charging.
- **Headphone buttons.** Choose what play, play pressed twice, next and previous do, under Settings › Playback › Headphone buttons. They can skip by seconds, change the volume, shuffle, add a bookmark or start the sleep timer, and podcasts and audiobooks can have their own set.
- The power button puts up a poster of the current song and turns the light off; press it again to wake. Music keeps playing.
- **Podcasts** and **Radio** are library tabs. "Find podcasts" searches Apple's directory or shows the top chart; "Find stations" searches radio-browser.info by name or genre. New episodes download on their own when Sleeve checks a show (every 3 hours while you look at the tab), and an episode heard to the end is marked played and deleted. Settings › Playback changes both, along with the skip buttons (15 s back, 30 s forward).
- Playback speed runs from 0.75× to 2.5× and voices keep their pitch. The button sits at the bottom of Now Playing for podcasts and audiobooks. Podcasts share one speed; each audiobook keeps its own. Sleeve treats a song as an audiobook when it is an M4B file, has an audiobook or spoken-word genre, lies in an "Audiobooks" folder, runs 20 minutes or more, or belongs to an album whose files average 15 minutes.
- The Playlists tab starts with Favourites and three lists Sleeve keeps itself: Most played, Recently added and Long tracks (ten minutes or more). A song counts as played after half its length or four minutes. These lists can't be edited, but their songs can be added to your own.
- **Edit tags** is in the long-press menu of songs, albums, artists, folders and playlists, and on the File info page. It changes title, artist, album, album artist, genre, year, track, disc and the cover in MP3, FLAC, Ogg Vorbis, Opus and M4A files. Open an album to change all its songs at once; fields that differ show "Mixed" and stay as they are unless you type something. "Fill in…" takes titles and numbers from file names, or album and artist from folders. Nothing is written until you tap Save, and the last save can be undone until Sleeve closes. WAV and raw AAC files, and songs on a server, can't be edited.
- **Bookmarks** keep named places in audiobooks, long files and podcast episodes. Tap the bookmark on Now Playing, then "Add one here"; the name is optional. Tap a bookmark to play from it, or hold it to rename or delete it. All of them are also listed in the Recent tab.
- Settings › Sound › Preset has Flat, More bass, Voice and More treble, plus up to six of your own. Turn on "Own sound for these headphones" while a pair is connected and its equalizer, balance and mono setting come back whenever that pair does. Every other pair shares one sound.
- **Missing covers and lyrics** can be looked up. Hold an album and tap "Find a cover", or hold a song and tap "Find lyrics". Settings › Library can do it by itself for songs as they play (off at first), or look for every missing cover at once. Covers come from Apple's catalogue and lyrics from LRCLIB, which are sent the artist, album, title and length. Your music folder isn't changed, and a wrong match can be removed from the same menu.
- Radio plays MP3, AAC, Ogg Vorbis and Opus streams, including .pls, .m3u/.m3u8, .asx and .xspf playlist links. HLS stations aren't supported and say so.
- **Media servers** (Settings › Add music › Media servers): Jellyfin, Emby, Plex and Navidrome/Subsonic servers can be added, browsed and synced into the library, and their playlists can be kept on the Kindle. Tap a server to change its name, address or account, pick one music library, set the sound quality and how often it syncs, clear its kept songs or remove it. **Sleeve Helper** — the companion program in `server/`, on a computer or on the Kindle itself — is a server type of its own: it serves your YouTube Music, YouTube, Spotify, SoundCloud, Deezer, Qobuz and Tidal libraries (set it up from "Sleeve Helper" on the Media servers screen). It can also be reached away from home, or run on a rented server, for one person or several: see [server/HOSTING.md](server/HOSTING.md). On the Kindle it runs from the optional `./build-helper-kindle.sh` build, bound to 0.0.0.0:4542 with the firewall closed until phone sign-in setup, and signs in to YouTube with a cookies.txt file pasted from a phone.
- Scrobbling sends what you play to ListenBrainz, Last.fm or both. Connect on the Wi-Fi upload page from a phone: paste a ListenBrainz token, or enter a Last.fm API key and secret and approve Sleeve on last.fm. Settings › Scrobbling shows what's connected and sent, and can pause or disconnect. Plays wait in a queue while the Kindle is offline. Podcasts and radio aren't scrobbled. Plays of songs from a Subsonic server (Navidrome and friends) are also reported to that server.
- The Wi-Fi upload page can also subscribe to a podcast by feed address, import an OPML file from another podcast app, and add a station by its stream address.
- **Spotify Connect** (Settings › Spotify Connect, off at first) makes the Kindle a speaker in the Spotify app. With the phone on the same Wi-Fi, open Devices in the app and pick Kindle. Needs Spotify Premium. The Kindle shows up while Sleeve is open or playing, and for 15 minutes after. Your own queue pauses and stays where it was; the buttons on the Kindle and the headphones control Spotify until you play something in Sleeve or move playback elsewhere.
- **Backups.** Settings › Storage › Backup saves your settings, favourites, playlists, history, bookmarks, podcasts and stations as one zip in `Sleeve backups` on the drive, and puts one back. The state before a restore is saved first. Server and scrobbling passwords are left out unless you turn on "Include sign-ins", and then anyone with the file can read them. Addresses of private podcast feeds are always in it. The Wi-Fi upload page can save and send backups too, without sign-ins.
- Closing Sleeve with the X hands the screen back to KUAL/KUALA or KOReader. Music carries on; use **Stop music** in the Sleeve KUAL/KUALA menu (or the KOReader plugin's menu) to stop it. The daemon also quits on its own after 15 idle minutes.
- Without Wi-Fi, Sleeve plays what is on the Kindle and skips server songs that aren't. A download that breaks off carries on where it stopped, and Media servers has a button to turn Wi-Fi on.

Data lives in `.sleeve/` on the drive: `settings.conf`, `servers.conf`, the library cache (`library.tsv`), cover cache (`art/`), favourites, the queue, play order, speeds (`speeds.tsv`), bookmarks (`bookmarks.tsv`), play counts (`plays.tsv`), presets and headphone sounds (`sound.tsv`), looked-up covers and lyrics (`found/`), resume points, history and sort choices, `remote/` (server catalogues, covers and the song cache), `spotify/` (Connect credentials), `helper/` (the on-Kindle helper's files, when used), `podcasts/` (feeds, episode lists, downloads in `podcasts/dl`), `radio/stations.tsv`, `scrobble.conf` with its queues in `scrobble/`, and logs (`ui.log`, `daemon.log`, `launch.log`).

## Trying it in a browser

`./build-web.sh` makes `dist/web`, a page where the real screens run on a computer or phone with a made-up library. Any web server can hand out the files:

    ./build-web.sh && python3 -m http.server -d dist/web 8000

There is no sound and nothing goes online. A backup saved there carries only settings, and can be restored on the Kindle.

## Building

Needs Zig (`brew install zig`) and Homebrew's cairo, freetype and harfbuzz headers. No Docker or Kindle SDK: the binary links against the device's own libraries kept in `sysroot/`.

```sh
./build.sh                     # bin + dist/
./deploy.sh                    # copy to a Kindle over SSH (KINDLE=, PORT=); "./deploy.sh back" undoes it
./package.sh                   # dist/release: the zip, installer tile, KPM package and KOReader plugin (build.sh runs it)
./build-web.sh                 # the browser demo, dist/web
./build-connect.sh             # the Spotify receiver; run before build.sh (needs Rust with the armv7-unknown-linux-gnueabihf target)
SLEEVE_TEST_DIR=/path/with/music-and-data ./build-host.sh
tests/run.sh                   # queue, play count and sound tests; needs only a C compiler
tests/test_install.sh          # the installer and updates on a made-up drive; run package.sh first
tests/run-tags.sh              # writes tags to every format and checks the sound is unchanged; needs ffmpeg and server/.venv
tests/run-screens.sh           # taps through the tag editor, the equalizer and all text sizes; run build-host.sh first
tests/run-servers.sh           # adding and changing media servers; run build-host.sh first
build/host/sleeve snapshot build/snap   # render every screen to PNG on a Mac
build/host/sleeve tag song.mp3 [title="…"] [cover=art.jpg]   # show or change tags; works on the Kindle too
SLEEVE_TEXT=3 build/host/sleeve snapshot build/snap           # the same screens at the largest text
build/host/sleeve radio jazz            # search stations
build/host/sleeve stream <url> 10       # decode a station for 10 s, print its name and song
build/host/sleeve pod search <words>    # also: pod sub <feed>, pod list, pod eps <key>, pod get <pod:path>
```

To build a Last.fm API key in, so nobody has to enter one, add `-DSLEEVE_LASTFM_KEY='"…"' -DSLEEVE_LASTFM_SECRET='"…"'` to the flags in `build.sh`.

## Layout

| File | What it does |
|------|--------------|
| `src/ui.c` | Page layout, hit testing, gestures, main loop. The screens are in `src/ui_*.c`, which it includes |
| `src/daemon.c` | Playback: miniaudio decode, GStreamer `appsrc ! volume ! mixersink`, queue, Bluetooth, suspend lock |
| `src/gfx.c` | Cairo canvas, 16-level quantize, dirty-region e-ink updates, HarfBuzz text, icons |
| `src/library.c`, `src/tags.c` | Folder scan, ID3, FLAC/Vorbis-comment and MP4 tags (incl. ReplayGain), durations, cache, playlist read/write |
| `src/tags_write.c` | Writes tags and covers into a copy of the file, checks it, then swaps it in (included by `tags.c`) |
| `src/art.c` | Cover decode, resize, dithering, drawn covers |
| `src/input.c` | evdev multitouch and power key |
| `src/mp3index.c` | Finds frames in MP3s so long files seek at once (included by `decode.c`) |
| `src/keyboard.c` | On-screen keyboard and text fields (included by `ui.c`) |
| `src/stretch.c` | Playback speed without a pitch change (WSOLA) |
| `src/ui_listen.c` | Podcast and Radio tabs, show page, find screens (included into `ui.c`) |
| `src/ui_tags.c`, `src/ui_eq.c` | Tag editor; equalizer graph (included into `ui.c`) |
| `src/ui_marks.c`, `src/ui_sound.c`, `src/ui_found.c` | Bookmarks, sound presets, cover and lyrics lookup screens (included into `ui.c`) |
| `src/plays.c` | Play counts for the automatic playlists |
| `src/sound.c` | Sound presets and each pair of headphones' own sound |
| `src/backup.c` | Makes and restores the backup zips |
| `src/ui_update.c`, `package/install.sh` | Offers a newer Sleeve lying on the drive; installs it |
| `web/` | The browser demo: stand-ins for the Kindle and the player, the page, its library |
| `src/lookup.c` | Finds missing covers (Apple) and lyrics (LRCLIB) in the background |
| `src/stream.c` | Internet radio: HTTP ring buffer, ICY titles, playlists, reconnects |
| `src/podcast.c` | RSS reading, subscriptions, episode downloads, played state, directory search |
| `src/radio.c` | Saved stations and radio-browser.info search |
| `src/scrobble.c` | ListenBrainz and Last.fm (plus play reports to Subsonic servers): play counting, offline queue, sender thread |
| `src/remote.c` | Media servers (Jellyfin, Emby, Plex, Subsonic) and Sleeve Helper: sign-in, sync, streaming, keeps. Parts are in `src/remote_*.c`, which it includes |
| `src/qr.c` | QR codes, for connecting a helper with a phone |
| `src/settings.c` | `settings.conf` load/save shared by UI and daemon |
| `src/eq.c` | Equalizer bands: filter maths, reading and writing, AutoEq and Equalizer APO text |
| `src/dsp.c` | Equalizer, bass/treble, balance and mono applied to decoded PCM |
| `src/mp4dec.c` | AAC in M4A/M4B files and raw ADTS streams, via libfaad3 |
| `src/upload.c` | The Wi-Fi upload server (`/api/hello|list|f/…`) that runs while the Upload screen is open |
| `src/main.c` | Entry point and host CLI modes (`scan`, `ctl`, `pod`, `radio`, `stream`, `scrobble`, `remote`, `upload`, …) |
| `server/` | Sleeve Helper: Python companion serving YouTube Music, YouTube, Spotify, SoundCloud, Deezer, Qobuz and Tidal libraries |
| `connect/` | `sleeve-connect`, the Spotify Connect receiver: Rust, on librespot 0.8 |
| `src/connect.c`, `src/daemon_spotify.c` | Runs the receiver; the player's Spotify mode |
| `src/phone.c` | `/api/` calls behind the Wi-Fi upload page (podcasts, radio, scrobbling) |
| `package/launch.sh` | Pauses KOReader or the stock UI, saves and restores the screen |
| `package/sleeve.koplugin/` | KOReader plugin: opens Sleeve and remote-controls playback, volume and the sleep timer |

Fonts are under the SIL Open Font License (see `assets/fonts`). miniaudio and stb_image are public domain / MIT.
