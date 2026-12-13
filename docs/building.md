# Building Sleeve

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

## The browser demo

`./build-web.sh` makes `dist/web`, a page where the real screens run on a computer or phone with a made-up library. Any web server can hand out the files:

    ./build-web.sh && python3 -m http.server -d dist/web 8000

There is no sound and nothing goes online. A backup saved there carries only settings, and can be restored on the Kindle.

`./publish-web.sh` puts that folder online, on the `gh-pages` branch.

## Making a release

1. Change the version in `src/common.h` and `package/config.xml`.
2. Run `./build.sh`, then the tests above.
3. Upload everything in `dist/release` to a GitHub release tagged `v<version>`.

The installers read `latest.txt` from the newest release, so all the files have to be there together. The address they use is in `package/releases.txt`.

The README's pictures come from `build/host/sleeve snapshot <folder>` and then `docs/make-pictures.py <folder>`.

## Where things are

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

[NOTES.md](../NOTES.md) has the measurements, the things that went wrong and the reasons behind the odd parts.
