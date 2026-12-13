//! sleeve-connect: the Kindle as a Spotify Connect speaker.
//!
//! Started by the Sleeve daemon. It shows up in the Spotify app on the same
//! Wi-Fi (zeroconf), plays what that app sends, and hands everything back:
//!
//!   stdout  raw PCM, signed 16-bit little-endian, 44.1 kHz, stereo
//!   events  one per line, fields split by tabs, on the descriptor named by
//!           SLEEVE_EVENT_FD, or stderr without it (see `report`)
//!   stdin   commands, one per line: play, pause, toggle, next, prev,
//!           seek <ms>, volume <0-65535>, shuffle <0|1>, repeat <0 off|1 all|2 one>, quit
//!
//! The volume isn't applied here: the app's slider arrives as a `volume` event
//! and the daemon turns its own volume, which takes effect at once.
//!
//! Usage: sleeve-connect <name> <cache dir> <zeroconf port> <bitrate 96|160|320>
//!                       <volume 0-65535> <levelling off|track|album> <id seed>

use std::{
    env,
    fs::File,
    io::Write,
    os::fd::FromRawFd,
    pin::Pin,
    process::exit,
    sync::{Arc, Mutex},
    time::{Duration, Instant},
};

use futures_util::StreamExt;
use librespot_connect::{ConnectConfig, Spirc};
use librespot_core::{
    authentication::Credentials, cache::Cache, config::DeviceType, config::SessionConfig, error::ErrorKind,
    session::Session,
};
use librespot_metadata::audio::UniqueFields;
use librespot_playback::{
    audio_backend,
    config::{AudioFormat, Bitrate, NormalisationType, PlayerConfig},
    mixer::{self, MixerConfig, NoOpVolume},
    player::{Player, PlayerEvent},
};
use log::{error, info, warn};
use tokio::io::{AsyncBufReadExt, BufReader};

#[derive(Clone)]
struct Out(Arc<Mutex<Box<dyn Write + Send>>>);

impl Out {
    fn new() -> Self {
        let w: Box<dyn Write + Send> = match env::var("SLEEVE_EVENT_FD").ok().and_then(|v| v.parse().ok()) {
            // SAFETY: the daemon opened this descriptor for us, and nothing else here uses it.
            Some(fd) => Box::new(unsafe { File::from_raw_fd(fd) }),
            None => Box::new(std::io::stderr()),
        };
        Out(Arc::new(Mutex::new(w)))
    }

    fn send(&self, fields: &[&str]) {
        let clean: Vec<String> = fields.iter().map(|f| f.replace(['\t', '\n', '\r'], " ")).collect();
        let mut w = self.0.lock().unwrap();
        if writeln!(w, "{}", clean.join("\t")).and_then(|_| w.flush()).is_err() {
            // the daemon went away: nobody to play for
            exit(0);
        }
    }
}

/// Where the PCM goes. On Linux the pipe is opened by path: Rust's own stdout
/// is line-buffered and would cut the samples up at every byte that looks like
/// a newline.
fn pcm_device() -> Option<String> {
    cfg!(target_os = "linux").then(|| "/proc/self/fd/1".to_string())
}

/// Seconds to wait before the nth attempt in a row to reach Spotify.
fn backoff(attempt: u32) -> Duration {
    Duration::from_secs([2, 5, 10, 20, 40, 60][attempt.min(5) as usize])
}

fn device_id(seed: &str) -> String {
    // stable across restarts, so the Spotify app keeps seeing the same speaker
    let mut h: u64 = 0xcbf29ce484222325;
    for b in seed.bytes().chain(*b"sleeve-connect") {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    format!("{:016x}{:016x}{:08x}", h, h.rotate_left(29) ^ 0x9e3779b97f4a7c15, (h >> 7) as u32)
}

fn report(out: &Out, ev: PlayerEvent) {
    match ev {
        PlayerEvent::TrackChanged { audio_item } => {
            let (artist, album) = match &audio_item.unique_fields {
                UniqueFields::Track { artists, album, .. } => {
                    (artists.0.iter().map(|a| a.name.clone()).collect::<Vec<_>>().join(", "), album.clone())
                }
                UniqueFields::Local { artists, album, .. } => {
                    (artists.clone().unwrap_or_default(), album.clone().unwrap_or_default())
                }
                UniqueFields::Episode { show_name, .. } => (show_name.clone(), String::new()),
            };
            // the biggest picture; the daemon shrinks it
            let cover = audio_item.covers.iter().max_by_key(|c| c.width).map(|c| c.url.clone()).unwrap_or_default();
            out.send(&[
                "track",
                &audio_item.uri,
                &audio_item.name,
                &artist,
                &album,
                &audio_item.duration_ms.to_string(),
                &cover,
            ]);
        }
        PlayerEvent::Playing { position_ms, .. } => out.send(&["playing", &position_ms.to_string()]),
        PlayerEvent::Paused { position_ms, .. } => out.send(&["paused", &position_ms.to_string()]),
        PlayerEvent::Seeked { position_ms, .. } => out.send(&["seeked", &position_ms.to_string()]),
        PlayerEvent::PositionCorrection { position_ms, .. } => out.send(&["position", &position_ms.to_string()]),
        PlayerEvent::EndOfTrack { .. } => out.send(&["end"]),
        PlayerEvent::Loading { .. } => out.send(&["loading"]),
        PlayerEvent::Stopped { .. } => out.send(&["stopped"]),
        PlayerEvent::Unavailable { .. } => out.send(&["unavailable"]),
        PlayerEvent::VolumeChanged { volume } => out.send(&["volume", &volume.to_string()]),
        PlayerEvent::SessionConnected { user_name, .. } => out.send(&["connected", &user_name]),
        PlayerEvent::SessionDisconnected { .. } => out.send(&["disconnected"]),
        PlayerEvent::SessionClientChanged { client_name, .. } => out.send(&["client", &client_name]),
        PlayerEvent::ShuffleChanged { shuffle } => out.send(&["shuffle", if shuffle { "1" } else { "0" }]),
        PlayerEvent::RepeatChanged { context, track } => {
            out.send(&["repeat", if track { "2" } else if context { "1" } else { "0" }])
        }
        _ => {}
    }
}

fn command(spirc: &Spirc, line: &str) -> bool {
    let mut it = line.split_whitespace();
    let (cmd, arg) = (it.next().unwrap_or(""), it.next().unwrap_or(""));
    let r = match cmd {
        "play" => spirc.play(),
        "pause" => spirc.pause(),
        "toggle" => spirc.play_pause(),
        "next" => spirc.next(),
        "prev" => spirc.prev(),
        "seek" => spirc.set_position_ms(arg.parse().unwrap_or(0)),
        "volume" => spirc.set_volume(arg.parse().unwrap_or(32768)),
        "shuffle" => spirc.shuffle(arg == "1"),
        "repeat" => spirc.repeat(arg == "1").and_then(|_| spirc.repeat_track(arg == "2")),
        "quit" => return false,
        _ => Ok(()),
    };
    if let Err(e) = r {
        warn!("{cmd}: {e}");
    }
    true
}

#[tokio::main(flavor = "current_thread")]
async fn main() {
    env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("info,librespot_audio=warn")).init();
    let args: Vec<String> = env::args().collect();
    if args.len() < 8 {
        eprintln!("usage: sleeve-connect <name> <cache dir> <port> <bitrate> <volume> <off|track|album> <id seed>");
        exit(2);
    }
    let name = args[1].clone();
    let cache_dir = args[2].clone();
    let port: u16 = args[3].parse().unwrap_or(0);
    let bitrate = match args[4].as_str() {
        "96" => Bitrate::Bitrate96,
        "320" => Bitrate::Bitrate320,
        _ => Bitrate::Bitrate160,
    };
    let out = Out::new();

    let session_config = SessionConfig { device_id: device_id(&args[7]), ..SessionConfig::default() };
    // the sign-in only: song files aren't kept, the Kindle's flash is small enough
    let cache = Cache::new(Some(&cache_dir), None, None, None).ok();
    let mut last_credentials: Option<Credentials> = cache.as_ref().and_then(Cache::credentials);

    let connect_config = ConnectConfig {
        name: name.clone(),
        device_type: DeviceType::Speaker,
        initial_volume: args[5].parse().unwrap_or(u16::MAX / 2),
        ..ConnectConfig::default()
    };
    let player_config = PlayerConfig {
        bitrate,
        gapless: true,
        normalisation: args[6] != "off",
        normalisation_type: if args[6] == "album" { NormalisationType::Album } else { NormalisationType::Track },
        ..PlayerConfig::default()
    };

    let mut discovery = match librespot_discovery::Discovery::builder(
        session_config.device_id.clone(),
        session_config.client_id.clone(),
    )
    .name(name.clone())
    .device_type(DeviceType::Speaker)
    .port(port)
    .launch()
    {
        Ok(d) => Some(d),
        Err(e) => {
            error!("discovery: {e}");
            out.send(&["error", &format!("Can't announce the Kindle on Wi-Fi: {e}")]);
            None
        }
    };
    if discovery.is_none() && last_credentials.is_none() {
        exit(1);
    }
    out.send(&["ready", &name]);

    let mixer = match mixer::find(None).expect("soft mixer")(MixerConfig::default()) {
        Ok(m) => m,
        Err(e) => {
            error!("mixer: {e}");
            exit(1);
        }
    };
    let backend = audio_backend::find(Some("pipe".into())).expect("pipe backend");
    let mut session = Session::new(session_config.clone(), cache.clone());
    let player = Player::new(player_config, session.clone(), Box::new(NoOpVolume), move || {
        backend(pcm_device(), AudioFormat::S16)
    });

    let mut events = player.get_player_event_channel();
    let mut stdin = BufReader::new(tokio::io::stdin()).lines();
    let mut spirc: Option<Spirc> = None;
    let mut spirc_task: Option<Pin<Box<dyn std::future::Future<Output = ()> + Send>>> = None;
    let mut connecting = last_credentials.is_some();
    // the Kindle's Wi-Fi comes and goes: keep the sign-in and keep trying, more and more slowly
    let mut attempt: u32 = 0;
    let mut wait = Duration::ZERO;
    let mut since = Instant::now();

    loop {
        tokio::select! {
            creds = async { discovery.as_mut().unwrap().next().await }, if discovery.is_some() => {
                match creds {
                    Some(c) => {
                        info!("discovery: new sign-in");
                        last_credentials = Some(c);
                        attempt = 0;
                        wait = Duration::ZERO;
                        if let Some(s) = spirc.take() { let _ = s.shutdown(); }
                        if let Some(t) = spirc_task.take() { tokio::spawn(t); }
                        if !session.is_invalid() { session.shutdown(); }
                        connecting = true;
                    }
                    None => { discovery = None; }
                }
            },
            _ = tokio::time::sleep(wait), if connecting && last_credentials.is_some() => {
                connecting = false;
                if session.is_invalid() {
                    session = Session::new(session_config.clone(), cache.clone());
                    player.set_session(session.clone());
                }
                match Spirc::new(connect_config.clone(), session.clone(), last_credentials.clone().unwrap(),
                                 player.clone(), mixer.clone()).await {
                    Ok((s, t)) => {
                        spirc = Some(s);
                        spirc_task = Some(Box::pin(t));
                        since = Instant::now();
                        out.send(&["online"]);
                    }
                    Err(e) if e.kind == ErrorKind::PermissionDenied => {
                        // a stale sign-in: wait for the app to hand over a new one
                        error!("sign-in refused: {e}");
                        out.send(&["signin"]);
                        last_credentials = None;
                        let _ = std::fs::remove_file(format!("{cache_dir}/credentials.json"));
                    }
                    Err(e) => {
                        warn!("can't reach Spotify: {e}");
                        out.send(&["offline"]);
                        if !session.is_invalid() { session.shutdown(); }
                        wait = backoff(attempt);
                        attempt += 1;
                        connecting = true;
                    }
                }
            },
            _ = async { spirc_task.as_mut().unwrap().await }, if spirc_task.is_some() && !connecting => {
                spirc_task = None;
                spirc = None;
                warn!("spirc ended");
                out.send(&["disconnected"]);
                if !session.is_invalid() { session.shutdown(); }
                if since.elapsed() > Duration::from_secs(120) { attempt = 0; }
                wait = backoff(attempt);
                attempt += 1;
                connecting = last_credentials.is_some();
            },
            ev = events.recv() => match ev {
                Some(ev) => report(&out, ev),
                None => { error!("player ended"); exit(1); }
            },
            line = stdin.next_line() => match line {
                Ok(Some(l)) => {
                    let go_on = match &spirc { Some(s) => command(s, &l), None => l.trim() != "quit" };
                    if !go_on { break; }
                }
                _ => break,   // the daemon closed our input: it's gone or wants us gone
            },
        }
    }

    info!("shutting down");
    if let Some(s) = spirc {
        let _ = s.shutdown();
        if let Some(t) = spirc_task {
            let _ = tokio::time::timeout(Duration::from_secs(3), t).await;
        }
    }
    if let Some(d) = discovery {
        let _ = tokio::time::timeout(Duration::from_secs(2), d.shutdown()).await;
    }
}
