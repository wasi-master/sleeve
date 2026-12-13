<div align="center">

<img src="assets/icon/sleeve-icon.png" width="120" alt="">

# Sleeve

**A music player for jailbroken Kindles, drawn for e-ink.**

[![Release](https://img.shields.io/github/v/release/wasi-master/sleeve?style=flat-square&color=1c1b19)](https://github.com/wasi-master/sleeve/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/wasi-master/sleeve/total?style=flat-square&color=1c1b19)](https://github.com/wasi-master/sleeve/releases)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-1c1b19?style=flat-square)](LICENSE)

[Try it in your browser](https://wasi-master.github.io/sleeve/) · [Install](#install) · [Features](#features) · [Guide](docs/guide.md) · [Questions](#questions)

<a href="https://wasi-master.github.io/sleeve/"><img src="docs/pictures/sleeve.png" alt="Three Kindles showing Sleeve: the album library, Now Playing with a record half out of its sleeve, and the equalizer"></a>

</div>

Sleeve plays your music, podcasts, audiobooks and radio through Bluetooth headphones while the Kindle's screen shows the cover. Pages turn instead of scrolling, and buttons are sized for a thumb.

**See it before you install it.** The [browser demo](https://wasi-master.github.io/sleeve/) runs the real screens with a made-up library, on a computer or a phone. It makes no sound. Settings you change there can be saved as a backup and restored on your Kindle.

## Install

You need:

- a [jailbroken](https://kindlemodding.org) Kindle on firmware 5.16.3 or newer
- Bluetooth headphones or a speaker, paired in the Kindle's own settings
- about 40 MB of free space

Sleeve has been tested on one model, the Paperwhite 12th generation (firmware 5.20.2). Other Kindles may not draw correctly; if you try one, please [say how it went](https://github.com/wasi-master/sleeve/issues).

### From a computer

1. Download **Sleeve-0.8.0.zip** from the [latest release](https://github.com/wasi-master/sleeve/releases/latest).
2. Connect the Kindle by USB and unzip the file onto its drive. Merge the folders when asked.
3. Eject it and tap **Sleeve** in your library.

It also appears in KUAL, and in KOReader's Tools menu if you use KOReader.

### Other ways

<details>
<summary><b>Let the Kindle download it</b>: copy one small file, then tap it</summary>

<br>

Download [`Install-Sleeve.sh`](https://github.com/wasi-master/sleeve/releases/latest/download/Install-Sleeve.sh), copy it into the Kindle's `documents` folder and tap "Install Sleeve" in the library. It needs Wi-Fi, and removes itself when it is done. Jailbreaks that can run scripts from the library are needed for this one.

</details>

<details>
<summary><b>One command</b>: over SSH or in kterm</summary>

<br>

```sh
curl -fsSL https://github.com/wasi-master/sleeve/releases/latest/download/install.sh | sh
```

</details>

<details>
<summary><b>From KOReader</b>: add the plugin and let it fetch the rest</summary>

<br>

Unzip [`Sleeve-KOReader-plugin.zip`](https://github.com/wasi-master/sleeve/releases/latest/download/Sleeve-KOReader-plugin.zip) into `koreader/plugins/`, restart KOReader and choose Tools › Install Sleeve music player.

</details>

<details>
<summary><b>With KPM</b>, the KindleModding package manager</summary>

<br>

In kterm or over SSH, add [my repository](https://github.com/wasi-master/kpm-repo) once and install:

```sh
kpm add-repo https://wasi-master.github.io/kpm-repo/manifest.json
kpm update
kpm install sleeve
```

`kpm update` and `kpm upgrade` bring later versions. Close Sleeve first.

</details>

### Updating and removing

Install the new version the same way, or send its zip from your phone: open Settings › Add music › Upload over Wi-Fi, pick the file, and tap Install when Sleeve offers it. The new version is checked before it replaces the old one, and your settings stay.

To remove Sleeve, run this over SSH or in kterm. Your music, settings and history are left where they are.

```sh
sh /mnt/us/extensions/sleeve/install.sh --uninstall
```

## First steps

1. Copy music into the `music` folder on the Kindle's drive, one folder per album. You can also send songs from a phone: Settings › Add music › Upload over Wi-Fi.
2. Open Sleeve and tap an album.
3. Swipe down from the top edge for headphones, light, warmth and volume.

Hold a song or an album for more options. Swipe in from either side to go back.

## Features

<table>
<tr>
<td width="33%"><img src="docs/pictures/album.png" alt="An album page with its songs"></td>
<td width="33%"><img src="docs/pictures/dark-now.png" alt="Now Playing in the dark theme"></td>
<td width="33%"><img src="docs/pictures/panel.png" alt="The quick panel with Wi-Fi, Bluetooth, brightness, warmth and volume"></td>
</tr>
<tr>
<td width="33%"><img src="docs/pictures/library-recent.png" alt="The Recent tab with an audiobook to continue"></td>
<td width="33%"><img src="docs/pictures/set-sound.png" alt="Sound settings with equalizer sliders"></td>
<td width="33%"><img src="docs/pictures/tags-many.png" alt="Editing the tags of five songs at once"></td>
</tr>
<tr>
<td width="33%"><img src="docs/pictures/library-podcasts.png" alt="The Podcasts tab"></td>
<td width="33%"><img src="docs/pictures/library-radio.png" alt="The Radio tab"></td>
<td width="33%"><img src="docs/pictures/now-book.png" alt="An audiobook playing, with bookmark and speed buttons"></td>
</tr>
</table>

**Music**

- MP3, FLAC, AAC/M4A, Ogg Vorbis, Opus and WAV, with gapless playback, crossfade and volume levelling
- Albums, artists, songs, genres, folders and search
- Playlists you make, and automatic ones: most played, recently added, long tracks
- A queue you can reorder, shuffle, repeat and a sleep timer
- Lyrics, and covers and lyrics looked up online when yours are missing
- A tag editor for one song or a whole album

**Sound**

- An equalizer with up to ten bands you can drag, and AutoEq files for your headphones
- Presets, balance, mono, and separate sound for each pair of headphones
- Headphone buttons that do what you choose, with their own set for podcasts and books

**Podcasts, audiobooks and radio**

- Podcast search, subscriptions, OPML import and downloads
- Speed from 0.75× to 2.5× without changing the pitch, named bookmarks, and resuming where you stopped
- Internet radio with station search

**Other places your music is**

- Jellyfin, Emby, Plex, Navidrome and other Subsonic servers
- Spotify Connect, so the Kindle shows up as a speaker in the Spotify app (needs Premium)
- [Sleeve Helper](#sleeve-helper) for YouTube Music, YouTube, SoundCloud, Deezer, Qobuz and Tidal
- Scrobbling to ListenBrainz and Last.fm

**On the Kindle**

- Light and dark themes, and four text sizes
- The cover as a poster when the screen sleeps
- The Kindle goes to sleep by itself when nothing plays
- Upload songs from a phone, and back up your settings and playlists to one file

The [guide](docs/guide.md) explains each of these and where to find it.

## Sleeve Helper

Sleeve Helper is an optional program for your computer. It signs in to your streaming accounts and hands their liked songs and playlists to the Kindle, finding the songs on YouTube Music when a service doesn't give out its own audio. With [uv](https://docs.astral.sh/uv/) installed:

```sh
uvx --from "git+https://github.com/wasi-master/sleeve#subdirectory=server" sleeve-helper
```

Then open http://localhost:4540 to connect your accounts. On the Kindle, go to Settings › Add music › Media servers › Sleeve Helper and enter the code from that page.

You can also reach it [away from home or run it on a server](server/HOSTING.md). Use it with music you have the right to download, and within the terms of the services you connect.

## Questions

<details>
<summary><b>I hear nothing.</b></summary>

<br>

Kindles have no speaker. Pair Bluetooth headphones in the Kindle's settings, then connect them from Sleeve's top panel. If you press play with none connected, Sleeve tries the last pair for a minute and then pauses.

</details>

<details>
<summary><b>Can I read while it plays?</b></summary>

<br>

Yes. Close Sleeve with the X and the music carries on. The KOReader plugin and the KUAL menu can pause, skip, change the volume and stop it.

</details>

<details>
<summary><b>What does it do to the battery?</b></summary>

<br>

With nothing playing, Sleeve lets the Kindle sleep after five minutes. In one test it slept for 15 minutes without using a measurable amount of charge. Drain while music plays hasn't been measured yet.

</details>

<details>
<summary><b>What does it send over the internet?</b></summary>

<br>

There is no account and no tracking. Sleeve goes online for the things you turn on or ask for: podcasts, radio, your servers, Spotify, scrobbling, and looking up missing covers and lyrics, which sends the artist, album, title and length to Apple and LRCLIB. Automatic lookup is off until you turn it on.

</details>

<details>
<summary><b>Will a Kindle update remove it?</b></summary>

<br>

An update can remove the jailbreak that Sleeve needs. Follow your jailbreak's advice on blocking updates, and keep a backup from Settings › Storage › Backup.

</details>

<details>
<summary><b>Something broke.</b></summary>

<br>

[Open an issue](https://github.com/wasi-master/sleeve/issues) with your Kindle model, its firmware version and what you tapped. The logs `ui.log`, `daemon.log` and `launch.log` are in the hidden folder `.sleeve` on the drive. Read them before posting, since they can contain song names and network addresses.

</details>

## Building

Sleeve is written in C and builds on a Mac with [Zig](https://ziglang.org), with no Docker or Kindle SDK:

```sh
git clone https://github.com/wasi-master/sleeve
cd sleeve
./build-web.sh && python3 -m http.server -d dist/web 8000   # the browser demo
```

Building for the Kindle also needs a few libraries copied from your own device. [docs/building.md](docs/building.md) covers that, the tests and what each file does, and [NOTES.md](NOTES.md) has what was learned about the hardware along the way.

Bug reports and pull requests are welcome. For a larger change, open an issue first so we can agree on it.

## Licence

Sleeve is under the [MIT licence](LICENSE). It includes work by others, under their own terms:

- [miniaudio](https://miniaud.io), [stb](https://github.com/nothings/stb), [minimp4](https://github.com/lieff/minimp4) and [cJSON](https://github.com/DaveGamble/cJSON)
- [Opus, opusfile](https://opus-codec.org) and [libogg](https://xiph.org/ogg/)
- libfaad3 and libfaam from FreewareAdvancedAudio's faac, under the LGPL 2.1, as separate library files
- [librespot](https://github.com/librespot-org/librespot) for Spotify Connect
- [Fraunces](https://github.com/undercasetype/Fraunces) and [Inter](https://rsms.me/inter/), under the SIL Open Font License

[KinAMP](https://github.com/kbarni/KinAMP), [KOReader](https://github.com/koreader/koreader) and [FBInk](https://github.com/NiLuJe/FBInk) showed how to reach the Kindle's sound and screen.

Sleeve isn't connected with Amazon, Spotify or any other service named here. Kindle is a trademark of Amazon.
