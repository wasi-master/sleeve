# Using Sleeve

The short version is in the [README](../README.md). This page has every feature and where to find it.

## Your music

Put albums in the `music` folder at the top of the drive, one folder per album. Folders may nest. Albums are grouped by their tags, with the folder name only as a fallback. MP3, FLAC, WAV, Ogg Vorbis, Opus and AAC (M4A, M4B and AAC files) are read. M3U and M3U8 files become playlists, and playlists made in Sleeve are written to `music/Playlists/`.

Cover art comes from the picture inside the file, or else from `cover.jpg`, `folder.jpg`, `front.jpg`, `cover.png`, `folder.png` or `AlbumArt.jpg` in the album folder. Server albums fetch their covers from the server. Albums without art get a drawn sleeve.

## Getting around

Tap an album, artist, song or playlist. Swipe sideways to turn pages. The Library tabs are Albums, Artists, Songs, Playlists, Folders, Recent, Genres, Podcasts and Radio. Turn them on or off and pick which one Sleeve opens on in Settings › Library (Genres starts off). Tap the A–Z label on a tab row to sort that tab (Albums and Songs also sort by Artist/Album, Recently added and Longest).

Long-press a song or album for its menu: play next, add to queue, add to (or create) a playlist, go to album/artist, song radio, file info and more. The queue screen can reorder and remove entries.

On Now Playing, tap "Playing from" at the top to open the album, playlist, folder or search the music came from. The three dots have the song's menu. Swipe left or right to skip and down to go back. Tap the cover to pause. A sleep timer (15/30/45/60 minutes, with a fade-out; or end of track/queue) is on the Now Playing sheet, in the KOReader menu and in KUAL/KUALA.

The power button puts up a poster of the current song and turns the light off; press it again to wake. Music keeps playing.

Closing Sleeve with the X hands the screen back to KUAL/KUALA or KOReader. Music carries on; use Stop music in the Sleeve KUAL/KUALA menu (or the KOReader plugin's menu) to stop it. The daemon also quits on its own after 15 idle minutes.

## Playlists

The Playlists tab starts with Favourites and three lists Sleeve keeps itself: Most played, Recently added and Long tracks (ten minutes or more). A song counts as played after half its length or four minutes. These lists can't be edited, but their songs can be added to your own.

## Sound

Settings › Sound has an equalizer with bass and treble shelves, balance and mono. "Edit the bands" opens a graph where up to ten bands can be dragged, added, removed or switched off; tap a number to type an exact frequency, amount or Q. "Load…" reads AutoEq and Equalizer APO text files from `music/Equalizer`, and the Wi-Fi upload page has a box to paste one into. The preamp sets itself so boosts don't clip, unless you choose a value. Settings › Playback has crossfade (0–12 s), ReplayGain volume levelling (off, by track or by album) and resume for long files. Display offers a light or dark theme, four text sizes that enlarge the whole page, an optional status bar (time, Wi-Fi, Bluetooth, battery), screen sleep timeout and a slower Now Playing clock to save battery.

Settings › Sound › Preset has Flat, More bass, Voice and More treble, plus up to six of your own. Turn on "Own sound for these headphones" while a pair is connected and its equalizer, balance and mono setting come back whenever that pair does. Every other pair shares one sound.

## Headphone buttons

Choose what play, play pressed twice, next and previous do, under Settings › Playback › Headphone buttons. They can skip by seconds, change the volume, shuffle, add a bookmark or start the sleep timer, and podcasts and audiobooks can have their own set.

## Podcasts, radio and audiobooks

Podcasts and Radio are library tabs. "Find podcasts" searches Apple's directory or shows the top chart; "Find stations" searches radio-browser.info by name or genre. New episodes download on their own when Sleeve checks a show (every 3 hours while you look at the tab), and an episode heard to the end is marked played and deleted. Settings › Playback changes both, along with the skip buttons (15 s back, 30 s forward).

The Wi-Fi upload page can also subscribe to a podcast by feed address, import an OPML file from another podcast app, and add a station by its stream address.

Radio plays MP3, AAC, Ogg Vorbis and Opus streams, including .pls, .m3u/.m3u8, .asx and .xspf playlist links. HLS stations aren't supported and say so.

Playback speed runs from 0.75× to 2.5× and voices keep their pitch. The button sits at the bottom of Now Playing for podcasts and audiobooks. Podcasts share one speed; each audiobook keeps its own. Sleeve treats a song as an audiobook when it is an M4B file, has an audiobook or spoken-word genre, lies in an "Audiobooks" folder, runs 20 minutes or more, or belongs to an album whose files average 15 minutes.

Bookmarks keep named places in audiobooks, long files and podcast episodes. Tap the bookmark on Now Playing, then "Add one here"; the name is optional. Tap a bookmark to play from it, or hold it to rename or delete it. All of them are also listed in the Recent tab.

## Tags, covers and lyrics

Edit tags is in the long-press menu of songs, albums, artists, folders and playlists, and on the File info page. It changes title, artist, album, album artist, genre, year, track, disc and the cover in MP3, FLAC, Ogg Vorbis, Opus and M4A files. Open an album to change all its songs at once; fields that differ show "Mixed" and stay as they are unless you type something. "Fill in…" takes titles and numbers from file names, or album and artist from folders. Nothing is written until you tap Save, and the last save can be undone until Sleeve closes. WAV and raw AAC files, and songs on a server, can't be edited.

Missing covers and lyrics can be looked up. Hold an album and tap "Find a cover", or hold a song and tap "Find lyrics". Settings › Library can get missing lyrics and missing covers by itself as songs play (two switches, both off at first), or look for every missing cover at once. Lyrics are looked up for songs on your servers too. Covers come from Apple's catalogue and lyrics from LRCLIB, which are sent the artist, album, title and length. Your music folder isn't changed, and a wrong match can be removed from the same menu.

## Media servers and Sleeve Helper

Media servers (Settings › Add music › Media servers): Jellyfin, Emby, Plex and Navidrome/Subsonic servers can be added, browsed and synced into the library, and their playlists can be kept on the Kindle. Tap a server to change its name, address or account, pick one music library, set the sound quality and how often it syncs, clear its kept songs or remove it. Sleeve Helper is the companion program in `server/`, for a computer or the Kindle itself. It is a server type of its own: it serves your YouTube Music, YouTube, Spotify, SoundCloud, Deezer, Qobuz and Tidal libraries (set it up from "Sleeve Helper" on the Media servers screen). It can also be reached away from home, or run on a rented server, for one person or several: see [HOSTING.md](../server/HOSTING.md). On the Kindle it runs from the optional `./build-helper-kindle.sh` build, bound to 0.0.0.0:4542 with the firewall closed until phone sign-in setup, and signs in to YouTube with a cookies.txt file pasted from a phone.

## Spotify Connect

Spotify Connect (Settings › Spotify Connect, off at first) makes the Kindle a speaker in the Spotify app. With the phone on the same Wi-Fi, open Devices in the app and pick Kindle. Needs Spotify Premium. The Kindle shows up while Sleeve is open or playing, and for 15 minutes after. Your own queue pauses and stays where it was; the buttons on the Kindle and the headphones control Spotify until you play something in Sleeve or move playback elsewhere.

## Scrobbling

Scrobbling sends what you play to ListenBrainz, Last.fm or both. Connect on the Wi-Fi upload page from a phone: paste a ListenBrainz token, or enter a Last.fm API key and secret and approve Sleeve on last.fm. Settings › Scrobbling shows what's connected and sent, and can pause or disconnect. Plays wait in a queue while the Kindle is offline. Podcasts and radio aren't scrobbled. Plays of songs from a Subsonic server (Navidrome and friends) are also reported to that server.

## Backups

Settings › Storage › Backup saves your settings, favourites, playlists, history, bookmarks, podcasts and stations as one zip in `Sleeve backups` on the drive, and puts one back. The state before a restore is saved first. Server and scrobbling passwords are left out unless you turn on "Include sign-ins", and then anyone with the file can read them. Addresses of private podcast feeds are always in it. The Wi-Fi upload page can save and send backups too, without sign-ins.

## Battery

When nothing has played and nobody has touched the screen for 5 minutes, Sleeve shows its sleep screen and lets the Kindle suspend. The power button wakes it. Pressing the power button yourself does the same sooner. After a pause with headphones connected, the Kindle stays awake for 5 minutes so their button still works. Downloads, syncs and uploads finish first. Change the time in Settings › Display › Sleep when nothing plays. If you press play with no headphones connected, Sleeve tries the last pair for a minute, then pauses where you started. While music plays and the screen is left alone, the clock on Now Playing moves every half minute, and a touch brings it back to normal. When a server's songs are fetched is up to you as well: Settings › Storage, or the helper's own settings, has how many songs to get ahead, with a separate number for while the Kindle is charging.

## Without Wi-Fi

Without Wi-Fi, Sleeve plays what is on the Kindle and skips server songs that aren't. A download that breaks off carries on where it stopped, and Media servers has a button to turn Wi-Fi on.

## Files on the Kindle

Data lives in `.sleeve/` on the drive: `settings.conf`, `servers.conf`, the library cache (`library.tsv`), cover cache (`art/`), favourites, the queue, play order, speeds (`speeds.tsv`), bookmarks (`bookmarks.tsv`), play counts (`plays.tsv`), presets and headphone sounds (`sound.tsv`), looked-up covers and lyrics (`found/`), resume points, history and sort choices, `remote/` (server catalogues, covers and the song cache), `spotify/` (Connect credentials), `helper/` (the on-Kindle helper's files, when used), `podcasts/` (feeds, episode lists, downloads in `podcasts/dl`), `radio/stations.tsv`, `scrobble.conf` with its queues in `scrobble/`, and logs (`ui.log`, `daemon.log`, `launch.log`).
