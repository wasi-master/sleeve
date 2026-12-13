# Sleeve: a music player for jailbroken Kindles

Goal: a music player that looks like an iPod or a phone player was cut out of paper, built for e-ink instead of fighting it.

## The device (checked over SSH, 2026-12-11)

| Fact | Value |
|---|---|
| Model | Paperwhite 12th gen class, MediaTek Cortex-A7, 16 GB (11.7 GB user space) |
| Firmware | 5.20.2, armhf (kindlehf) |
| Screen | framebuffer 1272×1696 virtual, 8 bpp grayscale; about 1264×1680 visible at 300 ppi |
| Audio | Bluetooth only. `audiomgrd`, `btmanagerd`, `btd`, `acsbtfd` run. `/dev/snd` has no PCM device while nothing is paired. `/etc/asound.conf` defines `dmix0` over `hw:0,0` at 44100 Hz. |
| GStreamer | 1.0, plugins: alsa, playback, coreelements, audioconvert, audioresample, volume, app, mixersink, audiblesrc, ttssrc. No MP3, FLAC, Vorbis or AAC decoders. |
| UI stack | Xorg + awesome WM; libcairo present |

## What the existing players do

**KinAMP** (github.com/kbarni/KinAMP, C++/GTK2, GPL-3.0) is the one to learn from, because v3.0.0 already plays to Bluetooth on firmware 5.19+:

- Decodes in-process with miniaudio (MP3, FLAC, WAV, Vorbis) and FAAD2 (AAC), libraries bundled in `libs_hf/`.
- Writes S16LE stereo PCM to a named pipe and plays it with `filesrc ! audio/x-raw,format=S16LE,… ! queue ! mixersink`. `mixersink` is Amazon's sink; the Kindle accepts 16-bit only.
- Volume is done in software, which costs about a second of lag.
- Bluetooth through lipc on `com.lab126.btfd`: `BTenable "1:1"`, `ensureBTconnection 1`. Pairing opens Amazon's own `bt_wizard_dialog` via pillow.
- Sets `com.lab126.powerd preventScreenSaver 1` while in front. A minimal daemon keeps playing after the UI quits.
- Its ugliness comes from GTK2 widgets and the stock status bar, not from anything the platform forces.

**LARKPlayer** shares KinAMP's engine but says it supports only firmware below 5.19, because GStreamer changed in 5.19. **Sox player** is a KUAL menu with no real UI.

Other references: `audiobook.koplugin` (plays through `com.lab126.playermgr`), `kindle-bt-keepalive` (reconnects on `Disconnect_Result`, renews `deferSuspend 900` every 5 minutes).

MobileRead timed out during research, so claims sourced only from its search snippets are unverified.

## Architecture (proposed — historical)

> Superseded: the built app differs in places (the GStreamer pipeline gains a `volume` element, the SQLite cache became a TSV file, FBInk was dropped). See "App status" below and, for the current shape, the table in `docs/building.md`.

Two processes, so music survives the UI closing and the screen sleeping.

1. **`sleeved`, the playback daemon.** C. miniaudio + FAAD2 decode to 16-bit 44.1 kHz stereo, fed to GStreamer `appsrc ! mixersink` (KinAMP's pipe approach is the fallback if `appsrc` misbehaves). Owns the queue, the Bluetooth connection, and `deferSuspend` renewal. Exposes a small local socket or lipc interface: play, pause, seek, next, queue, state.
2. **`sleeve`, the UI.** Full-screen, drawn by us:
   - Pause pillow, the statusbar service and awesome the way KOReader's launcher does, and restore them on exit.
   - Render with Cairo + Pango into an 8-bit offscreen buffer, push only dirty rectangles through FBInk.
   - Waveforms per region: fast (DU/A2) for the progress bar and button presses, GC16 for album art and page turns, a full flash every few page turns to clear ghosting.
   - Touch from evdev, which also gives multi-finger gestures.
3. **Library index.** Scan `/mnt/us/music`, read tags and embedded art, cache in SQLite, pre-dither art to 16 grays (Floyd–Steinberg) at index time so drawing is instant.

Fallback UI if taking over the framebuffer causes trouble: an X window titled `L:A_N:application_PC:N_ID:…` (no bars) drawn with Cairo. Same look, but X decides refresh timing. Mesquite/Illusion HTML apps were ruled out: a Safari 5-era engine (no flexbox) and no refresh control.

## Design rules ("Sleeve" look)

- Only the 16 e-ink grays. Ink `#000`, secondary text `#444`/`#555`, rules `#bbb`/`#ddd`, paper `#fff` (Light theme; a Dark theme was added later — see Settings › Display).
- Fraunces (serif, titles) and Inter (UI). Both OFL, so they can ship on the device.
- Touch targets at least 96–112 px, about 8–9 mm at 300 ppi.
- Pages, never scrolling. Lists flip like book pages, with a "Page 1 of 4" control.
- The progress bar is the only thing that updates on a timer, every 2–5 seconds, fast waveform, nothing else repaints.
- The sleep screen shows the current album as a poster. It costs no power once drawn.

## Open questions

1. Does `appsrc ! mixersink` work, or does `mixersink` need KinAMP's exact caps and pipe? — Answered yes, with a `volume` element inserted: see the audio spike results below and `src/daemon.c`.
2. Can the UI stop awesome without upsetting the Bluetooth pairing dialog, which is a pillow dialog? — The built launcher pauses/restores the stock UI and KOReader instead; see `package/launch.sh` and the App status notes below.
3. Can the daemon redraw the sleep screen on track change while the device is in screensaver mode? — The UI draws the sleep poster (`draw_sleep` in `src/ui.c`); the daemon keeps playing behind it.
4. Toolchain: koxtoolchain `kindlehf` plus kindle-sdk needs a Linux host to loop-mount firmware, so on this Mac that means Docker or a VM. — Answered below: Zig cross-compiles on this Mac, no Docker or VM (`build.sh`).

## Audio spike results (2026-12-11)

Code in `spike/audio/`. `pcmdec.c` decodes any file miniaudio reads to S16LE 44.1 kHz stereo on stdout; `play.sh` pipes it into `fdsrc ! … ! queue ! mixersink`.

- Cross-compiling works with Zig, no Docker or VM: `zig cc -target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7`. The stripped binary is 503 KB and runs on the device unmodified.
- Decoding is cheap. A 12 s MP3 decodes in 0.07 s on the device, a 12 s 48 kHz FLAC (resampled to 44.1 kHz) in 0.12 s.
- `mixersink` accepts the stream and paces it in real time (12.09 s wall clock for 12 s of audio, 0.23 s of CPU) even with no headphones connected. No errors.
- `appsrc` is present on the device, so the daemon can feed GStreamer in-process later.
- Played over Bluetooth to true wireless headphones (`BTstate=2`): 12.29 s wall clock, 0.31 s CPU, exit 0. ALSA still lists no sound cards while connected, so `mixersink` is the only output path. Confirmed audible by ear on 2026-12-11.

## Screen spike results (2026-12-11)

Code in `spike/screen/`. `nowplaying.c` draws the Now Playing screen with the device's own Cairo 1.10 and HarfBuzz 1.1.2 (kerning and tabular figures through HarfBuzz, glyphs through cairo-ft), quantizes to 16 grays, writes `/dev/fb0` directly and refreshes through KOReader's `fbink` CLI. `run.sh` saves the framebuffer, SIGSTOPs KOReader, runs the renderer and restores both on exit, Ctrl-C or SSH drop. `device-nowplaying.png` is a dump of the real framebuffer.

- FBInk identifies the device as **PaperWhite 6 (Sangria)**, MTK `hwtcon_v2`, Y8 pixels, 300 dpi. The visible screen is **1272×1696**, not 1264×1680; the mockup is 8×16 px smaller than the panel.
- Building: Homebrew's headers plus the device's own `.so` files copied into `sysroot/usr/lib`, linked with `-Wl,--allow-shlib-undefined`. No SDK needed. Fonts: static Fraunces and Inter instances from Google Fonts (OFL), kept in `assets/fonts/`.
- Full screen: render 477 ms (first use of six fonts included), blit 23 ms, GC16 flashing refresh 295 ms.
- Progress-bar region (1272×86), averaged over 5 ticks; render+blit is 13–18 ms in every case:

| Waveform | Refresh incl. `fbink` fork | Notes |
|---|---|---|
| DU | 180 ms | black/white only, grays not updated cleanly |
| GL16 | 249 ms | full grays, no flash |
| REAGL | 249 ms | |
| GC16 | 297 ms | |

- Conclusion: the screen path works and is fast enough. GL16 at about a quarter second is the right default for the once-a-second progress tick; DU for touch feedback. Calling the CLI costs a fork per refresh, so the real app should link FBInk as a library and use `fbink_refresh` directly.
- Two caveats: KOReader keeps buffered touches while paused and acts on them after resuming, and the cover's halftone dots render heavier than in the mockup (radius 0.3 of the cell; the CSS works out to about 0.21).

## App status (2026-12-11 — historical, superseded by the checked-on-device notes immediately below and the dated sections that follow)

The whole app is written and builds for the device; nothing past the spikes has run on the Kindle yet.

- One binary, `bin/sleeve`, with modes at that date: `ui` (default), `daemon`, `scan`, `ctl <CMD>`, `flash`, `version`. Later modes (see `src/main.c`): `genres`, `probe`, `upload`, `remote`, `pod`, `radio`, `stream`, `scrobble`, and host-only `snapshot`.
- The UI starts the daemon on demand over `/tmp/sleeve.sock`. Music keeps playing after the UI closes; the daemon quits after 15 idle minutes.
- FBInk was dropped. `gfx.c` calls the MTK ioctls directly (structs from FBInk's `mtk-kindle.h`). The library is a TSV cache, not SQLite.
- `./build-host.sh` builds a desktop copy whose `snapshot <dir>` mode renders every screen to PNG. All screens were checked this way against a generated test library.

Checked on the device (2026-12-11): library scan (122 ms cold, 8 ms cached), `appsrc` playback with hand-set PTS, seek, gapless rollover, next/prev/pause, the MTK update ioctl, touch, the power key, and sound through Bluetooth headphones (the daemon reports the connected device name).

KOReader grabs every input device it opens (`EVIOCGRAB`) and keeps the grab while SIGSTOPped, so Sleeve got no touches. The KOReader plugin now closes KOReader's input devices, runs `launch.sh --fg` in the foreground, then reopens them and repaints. Set `SLEEVE_DEBUG_INPUT=1` to log raw touch events to `ui.log`.

Launching from KUAL with the stock UI also works: touch grabs cleanly, and on exit the stock UI comes back.

Still open at that date: suspend behaviour during long playback. The mechanism is now implemented — the daemon renews `deferSuspend 900` every four minutes while playing (`src/daemon.c`) — but no later entry here records a long-playback recheck.

## Sleeve Helper (2026-12-12)

The computer companion lives in `server/` (Python package `sleeve_helper`, product name "Sleeve Helper"). It reads the user's YouTube Music and YouTube libraries, downloads songs with yt-dlp into a mirror folder, and serves them over a Subsonic subset plus its own `/sleeve/*` calls. Run it with `cd server && uv venv .venv && uv pip install -e . && .venv/bin/sleeve-helper`; the settings page is http://localhost:4540 and only answers on the computer itself.

On the Kindle it is a separate server type, `SRV_HELPER` (key `helper` in servers.conf), set up from "Sleeve Helper" on the Media servers screen rather than "Add a server". The Kindle finds helpers with a UDP broadcast on port 4541, then pairs with the 6-digit code from the settings page; each Kindle gets its own user and password. `IS_SUB()` covers Subsonic and the helper wherever the API is shared.

- Status. `/sleeve/prepare?id=` reports the stage of a song the helper is getting (checking, downloading, cutting, converting, tagging). `remote_fetch` polls it before streaming, and the daemon passes the text to the UI as `fnote=` in STATUS, so Now Playing reads "Studio Mac: Cutting out the non-music parts". The servers screen shows what the computer is doing (`helper_status`, refreshed every 4 s while visible).
- Playlists. A helper sync writes `remote/<key>.lists` (playlists with their kind: liked, playlist, suggestion) and `remote/<key>.extra.tsv` (songs in those playlists that are not in the library). Those songs load as hidden tracks: playable from the playlist, absent from the Songs and Albums tabs (`lib->nsongs`, `lib->nalbums` count visible ones; `nalbums_all` counts all). Server playlists are read-only on the Kindle and offer "Keep on this Kindle", which downloads them and follows new songs after each sync (`remote/<key>.keep`).
- CLI for testing: `sleeve remote find`, `sleeve remote pair <url> <code>`, `sleeve remote playlist <n> <id>`.
- Checked 2026-12-12: pairing (wrong code refused), sync, playlists, playlist download into the music folder, and on-demand fetch with live stage notes, on the Mac and on the Kindle (FW 5.20.2).

Still to do at that point: internet search results on the Kindle (`/sleeve/search?online=1`), song radio and suggestions screens, Spotify and SoundCloud sources, packaging for macOS, Windows and Linux, and an on-Kindle version of the helper for people without a computer (python-build-standalone armv7 plus QuickJS for yt-dlp; no ffmpeg there, so skip SponsorBlock segments during playback instead of cutting files). The first three and the on-Kindle helper are done in the sections below; packaging beyond the wheel/`uv` install (and the on-Kindle bundle) remains open.

### Phase 2: internet search, song radio, suggestions (2026-12-12)

- Search ends with a "Search the internet for …" row when a helper is set up. It asks only on a tap, not on every key, to spare the battery. Results come from `/sleeve/search?online=1`, land in `remote/<key>.found.tsv` (the newest 400, hidden like `.extra.tsv`), and show as "From the internet" songs after a library reload that keeps you on the search screen (`online_poll`).
- "Song radio" in a song's long-press menu works for any song: helper songs by id, anything else by "artist title", which the helper looks up on YouTube Music. The radio replaces the queue and opens Now Playing.
- The Recent tab shows up to three of the helper's suggestion playlists under "FOR YOU".
- `library.c` drops duplicate server paths after loading (a song can be in the catalogue and in `.found.tsv`), keeping the shown copy. `fold_build` checks `lib_gen_`, not the lib pointer, because a reloaded library can reuse the old address.

### Phase 3: Sleeve Helper on the Kindle itself (2026-12-12)

For people with no computer. `./build-helper-kindle.sh` makes `dist/helper-kindle/extensions/sleeve/helper/` (64 MB): ARM Python 3.13 from python-build-standalone (trimmed, no symlinks because /mnt/us is FAT), QuickJS-NG 0.18 for yt-dlp's YouTube challenges (`SLEEVE_HELPER_JS=quickjs:…`), the helper with pure-Python packages, and `run.sh`. It is an optional extra beside Sleeve, not part of `build.sh`.

- Setup: "Run it on this Kindle" under NO COMPUTER on the Sleeve Helper screen. Sleeve starts `helper/run.sh`, which binds 0.0.0.0:4542 with no discovery (Sleeve itself uses 127.0.0.1:4542; the Kindle firewall keeps the port closed until the phone sign-in share opens it — see `package/helper-run.sh` and `src/remote.c`), reads the pairing code from `/mnt/us/.sleeve/helper/settings.json` and pairs as "This Kindle". It starts again whenever a song, search or sync needs it (`local_helper_ensure`), and stops when the UI closes. A routine sync doesn't wake it.
- No second copy: when the helper is on the Kindle, `/sleeve/prepare` returns the file's path and Sleeve plays it in place (`<cache>/<id>.where` remembers where). Mirroring is off by default on the Kindle; songs come on demand.
- No ffmpeg there. YouTube's DASH m4a is rewritten as a plain m4a by `sleeve_helper/fmp4.py` (no re-encoding; Sleeve's decoder can't open fragmented MP4). The non-music parts aren't cut: the helper asks SponsorBlock and writes `<file>.skip` ("start end" lines), and the daemon jumps over them while playing, adding a position segment so the time shown stays right.
- Measured on the Kindle: the helper starts in about 6 s, and one song takes about 50 s to download (mostly QuickJS solving YouTube's challenge).
- YouTube can answer "Sign in to confirm you're not a bot" when one address asks too often. The helper now keeps a failed song failed for 5 minutes (it used to retry on every poll, which made that worse), and the Kindle shows a plain explanation. Signing in avoids it. On the Kindle, sign-in is now built as a cookies.txt flow: "Sign in from your phone" on the Connect Sleeve Helper screen opens the helper's settings page to the phone (firewall opened for the share, key shown on the Kindle), where the cookies file is pasted (`sleeve_helper/web.py`, `cookies_form`); browser sign-in stays a computer option, and YouTube Music's OAuth would still need your own Google Cloud TV client.

### More services (2026-12-12)

- Spotify (`sources/spotify.py`): your own Spotify app with PKCE sign-in (redirect `http://127.0.0.1:<port>/settings/spotify/callback`), or a Spotify data export. Since February 2026 Spotify apps work only while their owner has Premium, and playlist contents come back only for playlists you own or collaborate on (`/playlists/{id}/items`, field `item`).
- SoundCloud (`sources/soundcloud.py`): likes and playlists through yt-dlp from the profile address; audio straight from SoundCloud.
- Tidal, Deezer, Qobuz (`sources/others.py`): favourites and playlists. Tidal signs in with tidalapi's device link, Deezer reads public profiles through api.deezer.com, Qobuz takes an email and password or a token and reads its app id from the web player's script (8 MB; read until found, then kept).
- Songs without audio of their own (Spotify, Tidal, Deezer, Qobuz) are found on YouTube Music when first needed (`match.py`: title, artist and length; below 0.62 the song is left out rather than matched wrongly). The match is kept across syncs.
- While YouTube Music is connected, plain YouTube adds nothing: YouTube Music already decides which likes and playlists are music. "Everything from YouTube" turns that off.
- Sleeve picks a helper on a computer for internet search and radio before the one on the Kindle, and refreshes helper catalogues every hour.

## Podcasts, radio and scrobbling (0.5.0, 2026-12-12)

- Queue paths: `pod:<feedkey>/<episode id>` for episodes, the plain `http(s)://` address for stations. The feed key is the FNV-1a hash of the feed address; the episode id hashes the GUID and enclosure address.
- Episodes stream to `podcasts/dl/<key>/<id>.<ext>` before they play (progress shows as for server songs), and the daemon fetches the next one in the queue while the current one plays. Resume works at any length; "near the end" is the smaller of 60 s and 10%.
- Stations decode through a miniaudio VFS over a 1 MB ring buffer. Seeking has to fail for SEEK_END and for SEEK_CUR 0, or opusfile thinks the stream can seek. The format is sniffed (Ogg pages say Opus or Vorbis; otherwise the content type or frame headers) and only that decoder is tried, with reads capped at 384 KB while it probes. Without that, an Ogg Vorbis station fell through to the MP3 decoder, which read the endless stream forever looking for a frame.
- AAC stations use the existing mp4dec backend in a raw ADTS mode with a 64 KB window.
- Measured on the Kindle: an MP3 station starts in about 2 s, AAC 192k in about 3 s, Ogg Vorbis in under 1 s. A 26 MB episode downloads in a few seconds over Wi-Fi.
- Scrobble rule: tracks over 30 s count after half their length or 4 minutes of actual listening; seeking doesn't add time. "Playing now" goes out once per track. The sender wakes every 2 minutes or when signalled, backs off up to 15 minutes after failures, and does nothing while `wlan0` is down. A rejected token or session key is cleared and the plays stay queued for the next sign-in.
- Last.fm needs an API key. None ships in the binary; build one in or enter it on the phone page.
- Bug found while testing: when the last episode in the queue played out, it was never marked played, because the finish check ran only when the queue moved on. `heard_to_end` now also runs when the queue finishes.

## Spotify Connect (2026-12-12)

- `connect/src/main.rs` builds `bin/sleeve-connect` (4.9 MB, about 5.5 MB of RAM while waiting) on the librespot 0.8.0 crates. The stock librespot program has no way to take commands, which the Kindle's buttons need, so this is a small program of our own. `Cargo.lock` started as librespot's: fresh resolution picks a `vergen` that doesn't compile.
- Samples go to stdout, events to the descriptor in `SLEEVE_EVENT_FD` (tab-separated lines), commands come in on stdin. On Linux it opens `/proc/self/fd/1` for the samples, since Rust's stdout is line-buffered.
- `src/connect.c` runs it inside the daemon while the setting is on and `wlan0` has an address, and restarts it when it ends or the address changes. Discovery listens on TCP 4543 and mDNS; both get an `iptables` rule while it runs.
- The sign-in comes from the app when you pick the Kindle and is kept in `.sleeve/spotify/credentials.json`. Losing Wi-Fi keeps it; only a refusal from Spotify removes it. The receiver runs from a copy in `/var/tmp`, as the daemon does, because replacing a running program on `/mnt/us` kills it; its log is `/var/tmp/sleeve-connect.log`.
- The volume is applied by the daemon, not by librespot, so the app's slider acts at once instead of after the buffered second.
- A skip or a seek drops the sound already in the pipe. A track that ends by itself doesn't, which keeps albums gapless: the receiver reports `end` before the next `track`.
- Sleeve leaves Spotify plays out of its own scrobbling, because Spotify can report them to Last.fm itself.

## Playback speed (2026-12-12)

- `stretch.c` sits between the decoder and `dsp.c`. Each timeline segment carries its rate, so positions, resume points and durations stay in the recording's own time.
- Podcasts use `pod_speed` in `settings.conf`. Audiobook speeds are in `speeds.tsv` (percent, tab, path), written by the UI and reread by the daemon on `SPEEDS`.
- A new speed takes effect in the running decoder. Reopening the file would mean a seek and a gap in the sound.
- MP3 seeks go through `mp3index.c`. miniaudio on its own decodes everything before the target, which took about 33 s for a seek to 7000 s on the Kindle. The index works out where a frame starts: by arithmetic in a constant bitrate file, from a walk over the frame headers in any other. With it, seeks in five downloaded episodes of 55 to 130 minutes took 2 to 14 ms on the Kindle. The last four files stay indexed in memory.
- In files with adverts spliced in, a seek can land one frame (26 ms) off.
- Crossfade is skipped when either track plays at another speed.
- With no headphones connected the sink takes audio as fast as it is decoded, so position against the clock says nothing about the speed.

## Keyboard

- `keyboard.c` edits one buffer at a time, picked by the screen on top (`kb_target`). If another part of the code changes that buffer, the caret moves to its end.
- `input.c` follows one finger. While a keyboard is on screen `input_rollover` changes that: a second finger landing ends the first press, so overlapping taps from two thumbs both type. Without it the second tap was lost.
- A key counts where the finger landed, up to 130 px of slide. Longer moves are still swipes.
- Holding a letter for 420 ms offers accents. Holding delete removes 12 characters, then whole words.

## Later additions not covered above (supplement)

These landed after the dated sections above; `docs/guide.md` and `docs/building.md` are the current summary, and the code is the authority.

- **Media servers**: Jellyfin, Emby, Plex and Subsonic (Navidrome and friends) alongside Sleeve Helper (`src/remote.c`, `src/remote.h`): sign-in per type, catalogue sync into `remote/`, server playlists (read-only, with "Keep on this Kindle"), covers fetched from the server, and play reports back to Subsonic servers only. The older "Sleeve Helper" section above describes the helper type specifically; where it says a server type it means that type.
- **Sound and playback settings**: five-band EQ with bass/treble shelves, balance and mono (`src/dsp.c`); ReplayGain levelling by track or album from tags read in `tags.c`; crossfade 0–12 s (skipped at other speeds, above). All are Settings rows (`src/settings.c`, `src/settings.h`) written to `settings.conf` and applied live via the daemon's `SETTINGS` command.
- **Library**: nine togglable tabs (Recent first, Genres off by default), per-tab sorts saved in `sort.conf`, queue Play Next / Add to queue with reorder and remove, and playlist create/edit/delete with M3U writing to `music/Playlists/`.
- **Sleep timer**: 15/30/45/60 minutes (timed modes fade out over 10 s), end of track or end of queue (`src/daemon.c` `sleep_tick`); exposed on Now Playing, in the KOReader plugin menu and in the KUAL/KUALA "Sleep timer" submenu.
- **Display**: Light/Dark theme, larger text, optional status bar, screen-sleep timeout and a slower Now Playing redraw rate (`src/settings.h`, `src/gfx.c`).

## Queue fixes, automatic playlists, bookmarks, headphone sounds, lookup (0.6.0, 2026-12-13)

Tested on a Mac only. Nothing in this section has run on the Kindle yet.

**Queue.** The audio thread used to keep its place in the queue in local variables, so a shuffle, move or remove left it pointing at whatever song had slid into that slot. Those places are now `dec_idx_`, `fade_idx_` and `open_idx_`, and `remap()` moves them along with the songs. Opening the next file happens without the lock, so the result is checked against the queue again before it is used. Other bugs fixed on the way:

- A broken file at a song change stopped the queue. It is skipped now. Three failed server songs in a row still stop it, as do a station or an episode that won't play.
- Any edit after the first song restarted the current one. `resync()` only does that when a later song is already decoded.
- A queue with repeat on and no playable file looped forever.
- A song added during the last moments of the queue never played.
- Shuffling with the "end of the queue" sleep timer set paused the music at once.
- Clearing history left the saved places in the player's memory, which wrote them back.

State files are written to a temporary file first. `commit_file()` keeps the old one if the write failed, for example on a full drive.

`tests/test_queue.c` includes `daemon.c` and runs the real audio thread against a fake GStreamer. Nine of its first thirteen tests failed before the fixes.

**Play counts.** The player appends a line to `plays.tsv` for each counted play and folds the file together at start once it passes 128 KB. Counting doesn't depend on scrobbling. Recently added goes by the file's date, so server songs aren't in it.

**Headphone sounds.** `settings.conf` always holds the sound in use. `sound.tsv` holds the presets (`P`), one line for each pair with its own sound (`D`, keyed by Bluetooth name) and the shared sound (`A`). The player swaps them when the name changes. An empty name from a poll is ignored, because only a disconnect event means the pair is gone. `snd=` in STATUS tells the UI to reread the sound.

**Lookup.** Matches are strict: the album or title must be equal once case, accents and punctuation are dropped, or equal apart from bracketed text. Timed lyrics are used only when the recording's length is within three seconds. A miss leaves a `.none` file, and automatic lookups don't ask again for 30 days. Apple's search allows about 20 requests a minute, so covers are spaced 3.2 seconds apart.

## Network and hosting (2026-12-13)

**Breaks.** `get_file` in `src/remote.c` resumes with `Range` and `If-Range`, checks the size, and gives up only when a try gets no further than the last. Small requests are tried up to three times. With Wi-Fi off, requests fail at once instead of timing out. The player's `next_ready()` skips songs that aren't on the Kindle while Wi-Fi is off, and the prefetcher starts again when it comes back. On a Mac build, the files `net-off` and `net-lost` in the data folder fake both states. `SLEEVE_TEST_CONNECT` and `SLEEVE_TEST_CA` send an https address to a local test server.

**Finding the helper.** `servers.conf` has two new fields, the library key and the away address, after on/off. `/sleeve/info` returns the helper's id and away address, and needs no sign-in. `base()` picks the address for each request. It asks `/sleeve/info` at the home address first (remembered for two minutes) and compares the id, because on another network that IP belongs to somebody else and the request would carry the sign-in. After going away it waits ten minutes before trying home again. A helper whose IP changed is found by id with the usual broadcast, and its songs keep their key.

**The front door.** `hub.py` and `portal.py` serve the internet side on port 4640, or 4540 under `sleeve-helper host`. Requests must come from a trusted proxy, over https, for the right host. The local settings page on 4540 is unchanged and still answers only on the computer itself. There is one owner, who signs in with a password alone. Accounts for other people are a switch (`accounts` in `host.json`), each with their own folder, store and downloads. Kindles connect with an 8-letter code or its QR code, which a signed-in person approves at `/link`.

`server/tests/test_hosted.py` covers the front door. The whole path was also run on a Mac against a TLS stand-in for the proxy. It hasn't been tried behind Cloudflare, Caddy or Tailscale.

## Changing a server (2026-12-13)

Each media server has a page (`src/ui_server.c`), drawn as a settings page with ids `PG_SERVER` and `PG_SRV_OPTS`. `servers.conf` has five more fields at the end: sound quality in kbps, hours between syncs (0 for the usual, -1 for never), the library's id and name, and the download folder.

A server's key comes from its address and user name, and names the cache and every `srv:` path. Changing either therefore writes the old key into the file first, so kept songs and playlists stay attached. Renaming fills in the download folder the same way, because albums already downloaded sit under the old name.

A new address is tried with the saved sign-in before it is stored. The helper is matched by id, and so is Plex when the sign-in recorded one. If the new sign-in turns out to be for a different server, it is added as another one and the old entry stays. Plex has no quality setting because Sleeve only plays its original files.

`/sleeve/settings` on the helper reads the options a Kindle may change, and sets one with `set` and `value`. Sign-ins, folders and cookies stay on the helper's own settings page. A helper older than this shows "Update the helper first".

`tests/run-servers.sh` taps through all of it on the Mac against small stand-ins for Jellyfin, Subsonic and Plex (`tests/fake_servers.py`) and a real helper. Emby and the real Plex sign-in were not tried, and neither was the Kindle.

## Battery (2026-12-13)

Measured on the Kindle with 0.5.0 open, untouched and silent, light off: 65 mA on average over a minute, with a floor of 48 mA. The battery holds 1451 mAh, so that is roughly a day. The player woke about 34 times a second. The current is in `/sys/class/power_supply/bd71827_bat/current_now`.

Processor time was small even then. Most of the floor is the cost of being awake, because `preventScreenSaver 1` stayed set for as long as Sleeve was open, including on its own sleep screen.

**Suspend** (`src/ui_power.c`). Once the sleep screen is up and nothing plays, the UI unloads Amazon's screensaver from `com.lab126.blanket`, clears `preventScreenSaver` and sets `powerButton 1`. From there powerd suspends the Kindle as usual. On waking, the UI sets `powerButton 1` again only if powerd is not active yet, since powerd may have seen the key too. It listens for `outOfScreenSaver` in case a cover woke the Kindle. `launch.sh` puts the screensaver back if the UI crashed meanwhile.

**Player, idle.** Every thread blocks until something happens. Thirty seconds after a pause the pipeline goes to NULL, and playing on reopens it at the same place. Clients can send `WATCH` and get a `*` line when the song, state or queue changes, so the UI no longer has to ask every few seconds.

**Player, playing.** Sound is decoded in bursts. With the screen in use the queue holds 0.35 to 0.75 seconds, so a new equalizer setting is heard soon. With the screen asleep (`SCREEN 0`) or Sleeve closed it holds 1.5 to 8 seconds. The Bluetooth name comes from events, with a poll every two minutes instead of a new process every five seconds. `deferSuspend` is 300 seconds instead of 900, so the Kindle can rest sooner after the music stops.

**No headphones.** The Kindle has no speaker, so playing with nothing connected only drains it. `alone_tick()` starts a minute's count, the main loop asks `ensureBTconnection` for the last pair, and if `BTstate` still isn't 2 the player pauses at the place where the count began. STATUS then says "No headphones connected" in `ferr=`.

**Helper on the Kindle.** It used 97% of one core for as long as it ran (108 mA in all). `sync.py` treated a sync as due until one succeeded, and with no account signed in none ever does, so the loop never waited. It now rests ten minutes after any try. `server/tests/test_sync_loop.py` covers it.

Checked on the Kindle on 2026-12-13 with 0.6.0: the power button brought up the sleep screen, and powerd suspended the Kindle just under two minutes later. It slept for 881 seconds and the battery counter, which moves in steps of 1 mAh, did not change. That puts suspend below about 4 mA, and the current read 1 mA on waking. The wake came from an alarm and a `powerButton` set by script, after which Sleeve took over again and Amazon's screensaver was back in place. The player woke 27 times in 90 seconds when idle, where 0.5.0 did so about 34 times a second. Current with the screen awake stayed near 48 mA, so suspend is where the saving is. A first try at playback over Bluetooth read 181 mA, and 204 mA after pausing, because the helper on the Kindle was fetching the next songs (over half a core) and somebody was using the screen. With 0.8.0, light off and nobody touching the screen, playing over Bluetooth drew 89 to 124 mA, about 104 on average (six 10-second samples). The same with the helper fetching a song on the Kindle drew about 153 mA for some 45 seconds. The player itself used about 1% of one core, so what is left is the Kindle being awake (about 50 mA) and Bluetooth audio. The "no headphones" pause has not been tried on the device.

**Fetching ahead.** Each YouTube song costs the helper on the Kindle 35 to 60 seconds of CPU. `cfg.ahead` (2) and `cfg.ahead_charging` say how many songs past the current one `prefetch_thread` gets. A song played costs one fetch whatever the number, so a lower one only saves the songs nobody reaches; fetching on the charger is what saves battery. With more set for charging, the thread looks at the charger every five minutes while there is a queue and it has nothing to do.

**Headphone buttons.** `cfg.button[spoken][HB_*]` holds an `HA_*` action, saved as numbers in `buttons=`, so new actions go at the end of the enum. Books, episodes and files of 20 minutes or more use the second set, where `HA_SAME` falls back to the first. AVRCP codes 0 and 1 both count as play, because the earbuds alternate them. A press waits 600 ms for a second one only when "Play button twice" does something. The player appends to `bookmarks.tsv` itself, and `marks_save()` reads the file again first if it changed.

## Tag editor, equalizer, text sizes (0.7.0, 2026-12-13)

**Writing tags** (`src/tags_write.c`). Every save writes a full copy to `.sleeve/tag.tmp.<ext>`, reads its tags back to check them, and renames it over the original. `tests/run-tags.sh` is what checks that the sound itself comes through unchanged in every format. A pulled plug leaves the old file or the new one. Nothing is changed in place, so a save needs free space for one whole song. The file's time moves on by two seconds, because FAT can't store less and the library looks at times to spot changes. Frames and comments Sleeve doesn't know are carried over. Fragmented M4A files, damaged tags and files whose name doesn't match their format are refused.

**Text sizes** (`gfx_set_zoom` in `src/gfx.c`). `W` and `H` are the page, not the panel. At 1.3 the page is 978 by 1304 and Cairo enlarges the drawing, so a layout only has to cope with a smaller page. Covers are the exception: `art.c` dithers them for the panel's pixels, so they are made at `gfx_px(size)` and painted with `gfx_paint`, never enlarged. Touches are divided by the zoom in the main loop. The quick panel and the sleep screen stay at their own size. After changing a layout, look at it with `SLEEVE_TEXT=3`; `tests/run-screens.sh` checks that buttons are on the screen and can be hit at each size. 0.6's "Larger text" turns into Large, and `text_large` is still written so an older Sleeve can read the file.

**Equalizer** (`src/eq.c`). Bands are kept in `settings.conf` as `eq_bands`, gains in tenths of a decibel and Q in hundredths. The old five `eq0` to `eq4` lines are read when that is missing. `eq_pre=999` means the preamp follows the loudest point of the curve. Filters keep their state when a band moves, so dragging doesn't click.

**Saving files.** Everything in `.sleeve` that matters goes through `commit_file()`: write beside, sync, rename.

**Refilling `sysroot/`.** It isn't in git. Copy libc, libm, libz.so.1, libpng16.so.16, libpixman-1.so.0, libfreetype.so.6, libfontconfig.so.1, libharfbuzz.so.0 and libcairo.so.2 from the Kindle's `/lib` and `/usr/lib` into `sysroot/usr/lib`, then add the plain `.so` links beside them.

**Deploying.** `./deploy.sh` copies the new version next to the old one, swaps them, and keeps the old app and the settings in `/mnt/us/.sleeve-backup`. It refuses to run while Sleeve is open, or when a source file is newer than the build.

## The helper on the Kindle (2026-12-13)

Internet search and song radio ask every helper that is on, computers first and This Kindle last (`online_helpers` in `src/remote.c`). Before this only the first one was asked, so a computer that was off made every search end in "No answer".

`./deploy.sh` leaves the helper on the Kindle alone, which is how it stayed at 0.1.0 while Sleeve moved on. `./deploy.sh helper` copies the new one, checks that it can start, and keeps the old one in `.sleeve-backup/helper`. `./build-helper-kindle.sh` also makes `dist/Sleeve-Helper-for-Kindle.zip`.

The phone sign-in link stores its key in a cookie and redirects. That cookie was `SameSite=Strict`, which browsers can hold back when the link was opened from the camera or another app. It is `Lax` now. The key changes each time the helper starts, and an old link says so.

## Backups, browser demo, installers (0.8.0, 2026-12-13)

**Backups** (`src/backup.c`) are stored zips with a note file, `sleeve-backup.txt`. Restoring writes every file beside the old one and renames at the end, then Sleeve starts itself again, because too much is held in memory to swap piecemeal. The player is stopped first or it would write its own state over the restored files.

**The upload page never worked before 0.8.0.** Its script declared `busy` twice, which is a syntax error, so no button did anything. `tests/run.sh` now runs the page's script through `node --check`.

**The browser demo** compiles `src/ui*.c` to WebAssembly with Zig's wasm32-wasi target. `web/compat.h` goes in front of every file and replaces threads, sockets and other programs; `web/os.c` answers the `lipc` commands; `web/player.c` stands in for the daemon with a clock and a queue. Cairo's calls and the text go to Canvas2D in `web/sleeve.js`, which also holds the files in memory. A thread runs from start to end between two turns of the loop; one that waits on a condition ends there and is started again on a signal. That is why `ui_main` is split into `ui_open`, `ui_wait` and `ui_turn`: a page can't block. New C files go in the list in `build-web.sh`, and a new `lipc` property in `web_popen`. M4A tags aren't read there.

**Installers.** `package/install.sh` does all the work and `package.sh` wraps it five ways. It reads itself whole before running, since an update replaces it. For an update from inside Sleeve the UI writes the zip's path to `.sleeve/update` and exits with 42; `launch.sh` installs it from a copy in `/var/tmp` and opens Sleeve again, with the reason in `.sleeve/update-failed` if it didn't work. `tests/test_install.sh` covers these on a made-up drive.

A `.kpkg` is a tar.gz with `manifest.json` at its root. KPM runs the old package's `uninstall.sh upgrade` before the new `install.sh upgrade`, so the first must do nothing. When `install.sh` fails, KPM runs the new package's `uninstall.sh`, which would remove the Sleeve already there; the `unfinished` file stops that. The package is listed in https://github.com/wasi-master/kpm-repo. Format: https://kindlemodding.org/kindle-dev/kpm/creating-a-package.html

Checked on the Kindle on 2026-12-13 with 0.8.0: installing over 0.6.0 with the tile's script and a zip on the drive (two seconds), an update from About, one sent to the upload page, a backup and its restore, text sizes, and closing back to the home screen. `ps w` there lists only its own session, so the "Sleeve is open" check had never worked; it uses `ps axw` now. `kpm install sleeve` and `kpm uninstall sleeve` also worked, into a separate folder. Not tried: `kpm upgrade` and the KOReader plugin's install entry.
