use std::path::{Path, PathBuf};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Mutex, OnceLock,
};
use std::time::{Duration, Instant};

use aes::Aes128;
use anyhow::{Context, Result};
use ctr::cipher::{KeyIvInit, StreamCipher};
use ctr::Ctr128BE;
use id3::{frame::{Comment, ExtendedText, Lyrics as Id3Lyrics, Picture, PictureType, SynchronisedLyrics, SynchronisedLyricsType, TimestampFormat}, TagLike, Version};
use metaflac::block::PictureType as FlacPictureType;
use serde::{Deserialize, Serialize};
use tokio::fs;
use tokio::io::{AsyncWriteExt, BufWriter};
use symphonia::core::{
    codecs::DecoderOptions, formats::FormatOptions, io::MediaSourceStream,
    meta::MetadataOptions, probe::Hint,
};

use crate::api::{AlbumDto, Format, GenreDto, TrackDto, TrackFileUrlDto};

const DEFAULT_FOLDER_FORMAT: &str = "{albumartist} - {title} ({year}) [{container}] [{bit_depth}B-{sampling_rate}kHz]";
const DEFAULT_TRACK_FORMAT: &str = "{tracknumber:02}. {artist} - {title}{explicit}";
pub const CANCELLED_ERROR: &str = "download cancelled";
const PROGRESS_INTERVAL: Duration = Duration::from_millis(125);
const WRITE_BUFFER_BYTES: usize = 256 * 1024;

static TEMP_FILE_COUNTER: AtomicU64 = AtomicU64::new(1);

fn http_client() -> &'static reqwest::Client {
    static CLIENT: OnceLock<reqwest::Client> = OnceLock::new();
    CLIENT.get_or_init(|| {
        reqwest::Client::builder()
            .connect_timeout(Duration::from_secs(15))
            .read_timeout(Duration::from_secs(30))
            .pool_idle_timeout(Duration::from_secs(90))
            .build()
            .expect("failed to build reqwest client")
    })
}


async fn wait_cancelled(cancel: &Arc<AtomicBool>) {
    while !cancel.load(Ordering::Relaxed) {
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
}

pub(crate) async fn cancellable<T, F>(future: F, cancel: Option<&Arc<AtomicBool>>) -> Result<T>
where
    F: std::future::Future<Output = T>,
{
    match cancel {
        None => Ok(future.await),
        Some(flag) => {
            tokio::select! {
                result = future => Ok(result),
                _ = wait_cancelled(flag) => Err(anyhow::anyhow!(CANCELLED_ERROR)),
            }
        }
    }
}

fn is_cancelled(cancel: Option<&Arc<AtomicBool>>) -> bool {
    cancel.is_some_and(|flag| flag.load(Ordering::Relaxed))
}

/// Unique, short sibling path so staging never exceeds filesystem filename
/// limits and concurrent transfers cannot truncate each other's partial file.
fn temp_download_path(output: &Path) -> PathBuf {
    let sequence = TEMP_FILE_COUNTER.fetch_add(1, Ordering::Relaxed);
    let parent = output.parent().unwrap_or_else(|| Path::new("."));
    parent.join(format!(".qobuz-{}-{}.part", std::process::id(), sequence))
}

pub fn staged_download_path(output: &Path) -> PathBuf {
    temp_download_path(output)
}

static PUBLISH_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

/// Publish a fully downloaded and tagged file. Existing destinations are kept
/// aside until the replacement rename succeeds so tagging/download failures
/// can never remove the previous good copy.
pub fn publish_staged(staged: &Path, output: &Path) -> Result<()> {
    let lock = PUBLISH_LOCK.get_or_init(|| Mutex::new(()));
    let _guard = lock.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(parent) = output.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let backup = if std::fs::symlink_metadata(output).is_ok() {
        let backup = temp_download_path(output).with_extension("bak");
        std::fs::rename(output, &backup)?;
        Some(backup)
    } else {
        None
    };
    match std::fs::rename(staged, output) {
        Ok(()) => {
            if let Some(backup) = backup {
                let _ = std::fs::remove_file(backup);
            }
            Ok(())
        }
        Err(err) => {
            if let Some(backup) = backup {
                let _ = std::fs::rename(&backup, output);
            }
            Err(anyhow::Error::new(err))
        }
    }
}

pub fn validate_audio_file(path: &Path, ext: &str) -> Result<()> {
    let metadata = std::fs::metadata(path)?;
    if metadata.len() == 0 {
        anyhow::bail!("downloaded audio file is empty");
    }
    let file = std::fs::File::open(path)?;
    let mss = MediaSourceStream::new(Box::new(file), Default::default());
    let mut hint = Hint::new();
    hint.with_extension(ext);
    let mut format = symphonia::default::get_probe()
        .format(
            &hint,
            mss,
            &FormatOptions::default(),
            &MetadataOptions::default(),
        )
        .map_err(|err| anyhow::anyhow!("downloaded audio could not be opened: {err}"))?
        .format;
    let track = format
        .tracks()
        .iter()
        .find(|track| track.codec_params.codec != symphonia::core::codecs::CODEC_TYPE_NULL)
        .cloned()
        .ok_or_else(|| anyhow::anyhow!("downloaded audio contains no decodable track"))?;
    let mut decoder = symphonia::default::get_codecs()
        .make(&track.codec_params, &DecoderOptions::default())
        .map_err(|err| anyhow::anyhow!("downloaded audio codec invalid: {err}"))?;
    let mut saw_audio = false;
    for _ in 0..8 {
        let packet = match format.next_packet() {
            Ok(packet) => packet,
            Err(_) => break,
        };
        if packet.track_id() != track.id {
            continue;
        }
        if decoder.decode(&packet).is_ok() {
            saw_audio = true;
            break;
        }
    }
    if !saw_audio {
        anyhow::bail!("downloaded audio contains no decoded samples");
    }
    Ok(())
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DownloadSettings {
    pub folder: String,
    pub source_subdirectories: bool,
    pub disc_subdirectories: bool,
    pub add_singles_to_folder: bool,
    pub renumber_playlist_tracks: bool,
    pub set_playlist_to_album: bool,
    pub restrict_characters: bool,
    pub truncate_to: usize,
    pub folder_format: String,
    pub track_format: String,
    pub save_artwork: bool,
    pub embed_artwork: bool,
    #[serde(default = "default_true")]
    pub fetch_lyrics: bool,
}

fn default_true() -> bool {
    true
}

impl Default for DownloadSettings {
    fn default() -> Self {
        let folder = dirs::home_dir()
            .map(|p| p.join("StreamripDownloads").to_string_lossy().into_owned())
            .unwrap_or_else(|| "StreamripDownloads".to_string());
        Self {
            folder,
            source_subdirectories: false,
            disc_subdirectories: true,
            add_singles_to_folder: false,
            renumber_playlist_tracks: true,
            set_playlist_to_album: true,
            restrict_characters: false,
            truncate_to: 120,
            folder_format: DEFAULT_FOLDER_FORMAT.to_string(),
            track_format: DEFAULT_TRACK_FORMAT.to_string(),
            save_artwork: true,
            embed_artwork: true,
            fetch_lyrics: true,
        }
    }
}

impl DownloadSettings {
    pub fn normalized(mut self) -> Self {
        let defaults = Self::default();
        if self.folder.trim().is_empty() {
            self.folder = defaults.folder;
        }
        if self.folder_format.trim().is_empty() {
            self.folder_format = defaults.folder_format;
        }
        if self.track_format.trim().is_empty() {
            self.track_format = defaults.track_format;
        }
        self
    }

    pub fn base_folder(&self, source: &str) -> PathBuf {
        let mut base = PathBuf::from(self.folder.trim());
        if self.source_subdirectories {
            base.push(title_case(source));
        }
        base
    }
}

#[derive(Debug, Clone)]
pub struct AudioProfile {
    pub container: String,
    pub bit_depth: i32,
    pub sampling_rate: String,
}

#[derive(Debug, Clone)]
pub struct TagMetadata {
    pub title: String,
    pub artist: String,
    pub album: String,
    pub album_artist: String,
    pub track_number: i32,
    pub track_total: i32,
    pub disc_number: i32,
    pub disc_total: i32,
    pub date: String,
    pub genre: Option<String>,
    pub composer: Option<String>,
    pub comment: Option<String>,
    pub description: Option<String>,
    pub lyrics: Option<String>,
    pub copyright: Option<String>,
    pub isrc: Option<String>,
    pub label: Option<String>,
    pub barcode: Option<String>,
    pub work: Option<String>,
    pub replaygain_track_gain: Option<String>,
    pub replaygain_album_gain: Option<String>,
    pub replaygain_track_peak: Option<String>,
    pub replaygain_album_peak: Option<String>,
    pub source_platform: String,
    pub source_track_id: String,
    pub source_album_id: Option<String>,
    pub source_artist_id: Option<String>,
}

pub fn build_audio_profile(url: &TrackFileUrlDto, album: Option<&AlbumDto>, format: Format) -> AudioProfile {
    let bit_depth = url
        .bit_depth
        .or_else(|| album.and_then(|a| a.maximum_bit_depth))
        .unwrap_or(match format {
            Format::Mp3 | Format::Cd => 16,
            Format::HiRes96 | Format::HiRes192 => 24,
        });

    let sampling_rate = rate_string(
        url.sampling_rate
            .or_else(|| album.and_then(|a| a.maximum_sampling_rate))
            .unwrap_or(match format {
                Format::Mp3 | Format::Cd => 44.1,
                Format::HiRes96 => 96.0,
                Format::HiRes192 => 192.0,
            }),
    );

    AudioProfile {
        container: container_from_url_dto(url, format),
        bit_depth,
        sampling_rate,
    }
}

fn non_empty(value: Option<&str>) -> Option<String> {
    value
        .map(str::trim)
        .filter(|value| !value.is_empty())
        .map(ToOwned::to_owned)
}

fn parse_lrc_timestamp(tag: &str) -> Option<u32> {
    let (minutes, seconds) = tag.trim().split_once(':')?;
    let minutes: u32 = minutes.trim().parse().ok()?;
    let seconds = seconds.trim();
    let fraction_separator = seconds.find(|c| c == '.' || c == ',');
    let (seconds_part, fraction) = match fraction_separator {
        Some(index) => (&seconds[..index], &seconds[index + 1..]),
        None => (seconds, ""),
    };
    let seconds: u32 = seconds_part.trim().parse().ok()?;
    if seconds >= 60 || fraction.len() > 3 || !fraction.chars().all(|c| c.is_ascii_digit()) {
        return None;
    }
    let millis = match fraction.len() {
        0 => 0,
        1 => fraction.parse::<u32>().ok()? * 100,
        2 => fraction.parse::<u32>().ok()? * 10,
        3 => fraction.parse::<u32>().ok()?,
        _ => return None,
    };
    Some(minutes * 60_000 + seconds * 1000 + millis)
}

/// Extract timed lines from an LRC transcript for ID3 SYLT frames.
fn parse_lrc_timestamps(lyrics: &str) -> Vec<(u32, String)> {
    let mut entries: Vec<(u32, String)> = Vec::new();
    for raw in lyrics.lines() {
        let mut rest = raw.trim();
        let mut stamps: Vec<u32> = Vec::new();
        while let Some(stripped) = rest.strip_prefix('[') {
            let Some(end) = stripped.find(']') else {
                break;
            };
            let tag = &stripped[..end];
            let Some(ms) = parse_lrc_timestamp(tag) else {
                stamps.clear();
                break;
            };
            stamps.push(ms);
            rest = stripped[end + 1..].trim_start();
        }
        let text = rest.trim().to_string();
        if stamps.is_empty() || text.is_empty() {
            continue;
        }
        for ms in stamps {
            entries.push((ms, text.clone()));
        }
    }
    entries.sort_by_key(|(ms, _)| *ms);
    entries
}

fn format_replaygain_gain(value: f64) -> Option<String> {
    if !value.is_finite() {
        return None;
    }
    Some(format!("{} dB", value))
}

fn format_replaygain_peak(value: f64) -> Option<String> {
    if !value.is_finite() {
        return None;
    }
    Some(value.to_string())
}

fn normalize_copyright(input: &str) -> String {
    input
        .replace("(c)", "©")
        .replace("(C)", "©")
        .replace("(p)", "℗")
        .replace("(P)", "℗")
}

pub fn build_tag_metadata(
    settings: &DownloadSettings,
    track: &TrackDto,
    title: &str,
    album_disc_total: i32,
    track_total: i32,
    playlist_name: Option<&str>,
    playlist_position: Option<usize>,
    lyrics: Option<&str>,
) -> TagMetadata {
    let album_meta = track.album.as_ref();
    let artist = track
        .performer
        .as_ref()
        .and_then(|a| a.name.as_deref())
        .filter(|name| !name.trim().is_empty())
        .unwrap_or("Unknown")
        .to_string();
    let mut album = album_meta
        .and_then(|a| a.title.as_deref())
        .unwrap_or("Unknown")
        .to_string();
    let mut album_artist = album_meta
        .and_then(|a| a.artist.as_ref())
        .and_then(|a| a.name.as_deref())
        .filter(|name| !name.trim().is_empty())
        .unwrap_or(artist.as_str())
        .to_string();

    if let Some(playlist_name) = playlist_name.filter(|_| settings.set_playlist_to_album) {
        album = playlist_name.to_string();
        album_artist = "Various Artists".to_string();
    }

    let track_number = playlist_position
        .filter(|_| settings.renumber_playlist_tracks)
        .map(|p| p as i32)
        .unwrap_or_else(|| track.track_number.unwrap_or(0));
    let omit_disc_tags = playlist_position.is_some() && settings.renumber_playlist_tracks;
    let (disc_number, disc_total) = if omit_disc_tags {
        (0, 0)
    } else {
        (
            track.media_number.unwrap_or(1).max(1),
            album_disc_total.max(1),
        )
    };

    let date = non_empty(track.release_date_original.as_deref())
        .or_else(|| non_empty(album_meta.and_then(|a| a.release_date_original.as_deref())))
        .unwrap_or_default();
    let composer = non_empty(
        track
            .composer
            .as_ref()
            .and_then(|c| c.name.as_deref()),
    )
    .or_else(|| {
        non_empty(
            album_meta
                .and_then(|a| a.composer.as_ref())
                .and_then(|c| c.name.as_deref()),
        )
    });
    let description = non_empty(track.description.as_deref())
        .or_else(|| non_empty(album_meta.and_then(|a| a.description.as_deref())));
    let copyright = non_empty(track.copyright.as_deref())
        .or_else(|| non_empty(album_meta.and_then(|a| a.copyright.as_deref())))
        .map(|value| normalize_copyright(&value));
    let isrc = non_empty(track.isrc.as_deref());
    let label = non_empty(
        album_meta
            .and_then(|a| a.label.as_ref())
            .and_then(|label| label.name.as_deref()),
    );
    let barcode = non_empty(album_meta.and_then(|a| a.upc.as_deref()));
    let work = non_empty(track.work.as_deref());
    let lyrics = non_empty(lyrics);

    let audio_info = track.audio_info.as_ref();
    let replaygain_track_gain = audio_info
        .and_then(|info| info.replaygain_track_gain)
        .and_then(format_replaygain_gain);
    let replaygain_track_peak = audio_info
        .and_then(|info| info.replaygain_track_peak)
        .and_then(format_replaygain_peak);
    let replaygain_album_gain = album_meta
        .and_then(|album| album.replaygain_album_gain)
        .and_then(format_replaygain_gain);
    let replaygain_album_peak = album_meta
        .and_then(|album| album.replaygain_album_peak)
        .and_then(format_replaygain_peak);

    let source_album_id = non_empty(album_meta.and_then(|a| a.id.as_deref()));
    let source_artist_id = track
        .performer
        .as_ref()
        .and_then(|a| a.id)
        .or_else(|| {
            album_meta
                .and_then(|a| a.artist.as_ref())
                .and_then(|a| a.id)
        })
        .map(|id| id.to_string());

    TagMetadata {
        title: title.to_string(),
        artist,
        album,
        album_artist,
        track_number,
        track_total,
        disc_number,
        disc_total,
        date,
        genre: album_meta.and_then(|a| genre_name(a.genre.as_ref())),
        composer,
        comment: Some("Downloaded with qobuz-qt".to_string()),
        description,
        lyrics,
        copyright,
        isrc,
        label,
        barcode,
        work,
        replaygain_track_gain,
        replaygain_album_gain,
        replaygain_track_peak,
        replaygain_album_peak,
        source_platform: "QOBUZ".to_string(),
        source_track_id: track.id.to_string(),
        source_album_id,
        source_artist_id,
    }
}

pub fn album_folder_path(
    settings: &DownloadSettings,
    source: &str,
    album_id: &str,
    album_title: &str,
    album_artist: &str,
    year: &str,
    audio: &AudioProfile,
) -> PathBuf {
    let values = [
        ("albumartist", album_artist.to_string()),
        ("title", album_title.to_string()),
        ("year", year.to_string()),
        ("bit_depth", audio.bit_depth.to_string()),
        ("sampling_rate", audio.sampling_rate.clone()),
        ("id", album_id.to_string()),
        ("container", audio.container.clone()),
        ("codec", audio.container.clone()),
        ("quality", audio.container.clone()),
        ("bitrate", "Unknown".to_string()),
        ("albumcomposer", "Unknown".to_string()),
    ];
    let folder_name = clean_name(
        &format_template(&settings.folder_format, &values),
        settings.restrict_characters,
        settings.truncate_to,
    );
    settings.base_folder(source).join(folder_name)
}

pub fn playlist_folder_path(settings: &DownloadSettings, source: &str, playlist_name: &str) -> PathBuf {
    settings.base_folder(source).join(clean_name(
        playlist_name,
        settings.restrict_characters,
        settings.truncate_to,
    ))
}

pub fn track_output_path(
    settings: &DownloadSettings,
    source: &str,
    track: &TrackDto,
    title: &str,
    ext: &str,
    album_folder: Option<&Path>,
    album_disc_total: i32,
    playlist_position: Option<usize>,
    audio: Option<&AudioProfile>,
) -> PathBuf {
    let mut base = settings.base_folder(source);

    if album_folder.is_none() && settings.add_singles_to_folder {
        if let (Some(album), Some(audio)) = (track.album.as_ref(), audio) {
            let album_title = album.title.as_deref().unwrap_or("Unknown");
            let album_id = album.id.as_deref().unwrap_or("Unknown");
            let album_artist = album
                .artist
                .as_ref()
                .and_then(|a| a.name.as_deref())
                .or_else(|| track.performer.as_ref().and_then(|a| a.name.as_deref()))
                .unwrap_or("Unknown");
            let year = album
                .release_date_original
                .as_deref()
                .map(year_from_date)
                .unwrap_or_else(|| "Unknown".to_string());
            base = album_folder_path(settings, source, album_id, album_title, album_artist, &year, audio);
        }
    } else if let Some(folder) = album_folder {
        base = folder.to_path_buf();
        if settings.disc_subdirectories && album_disc_total > 1 {
            let disc_number = track.media_number.unwrap_or(1).max(1);
            base.push(format!("Disc {}", disc_number));
        }
    }

    let track_number = playlist_position
        .filter(|_| settings.renumber_playlist_tracks)
        .map(|p| p as i32)
        .unwrap_or_else(|| track.track_number.unwrap_or(0));
    let artist = track
        .performer
        .as_ref()
        .and_then(|a| a.name.as_deref())
        .unwrap_or("Unknown");
    let album_artist = track
        .album
        .as_ref()
        .and_then(|a| a.artist.as_ref())
        .and_then(|a| a.name.as_deref())
        .unwrap_or(artist);
    let values = [
        ("id", track.id.to_string()),
        ("tracknumber", track_number.to_string()),
        ("artist", artist.to_string()),
        ("albumartist", album_artist.to_string()),
        (
            "composer",
            track
                .composer
                .as_ref()
                .and_then(|c| c.name.as_deref())
                .unwrap_or("Unknown")
                .to_string(),
        ),
        ("title", title.to_string()),
        ("albumcomposer", "Unknown".to_string()),
        ("explicit", explicit_suffix(track).to_string()),
    ];
    let file_name = clean_name(
        &format_template(&settings.track_format, &values),
        settings.restrict_characters,
        settings.truncate_to,
    );
    base.join(format!("{}.{}", file_name, ext))
}

pub fn cover_art_url(album: Option<&AlbumDto>) -> Option<String> {
    album
        .and_then(|a| a.image.as_ref())
        .and_then(|img| img.large.clone().or_else(|| img.small.clone()))
        .filter(|s| !s.trim().is_empty())
}

pub fn track_title(track: &TrackDto) -> String {
    let title = track.title.as_deref().unwrap_or("Unknown").trim();
    let version = track.version.as_deref().unwrap_or("").trim();
    if version.is_empty() {
        title.to_string()
    } else {
        format!("{} ({})", title, version)
    }
}

pub fn file_extension(url: &TrackFileUrlDto, format: Format) -> String {
    let candidates = [url.url.as_deref(), url.url_template.as_deref()];
    for candidate in candidates.into_iter().flatten() {
        let trimmed = candidate.split('?').next().unwrap_or(candidate);
        if trimmed.ends_with(".flac") {
            return "flac".to_string();
        }
        if trimmed.ends_with(".mp3") {
            return "mp3".to_string();
        }
        if trimmed.ends_with(".m4a") {
            return "m4a".to_string();
        }
    }

    let mime = url.mime_type.as_deref().unwrap_or("").to_ascii_lowercase();
    if mime.contains("flac") {
        return "flac".to_string();
    }
    if mime.contains("mpeg") || mime.contains("mp3") {
        return "mp3".to_string();
    }

    match url.format_id.unwrap_or(format.id()) {
        5 => "mp3".to_string(),
        _ => "flac".to_string(),
    }
}

pub async fn download_to_file<F>(
    url: &str,
    output: &Path,
    cancel: Option<&Arc<AtomicBool>>,
    mut on_progress: F,
) -> Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    if is_cancelled(cancel) {
        anyhow::bail!(CANCELLED_ERROR);
    }
    let first = download_to_file_once(url, output, cancel, &mut on_progress).await;
    match first {
        Ok(()) => return Ok(()),
        Err(err) if is_cancelled(cancel) || err.to_string().contains(CANCELLED_ERROR) => {
            return Err(err);
        }
        Err(err) => {
            eprintln!(
                "[download] retrying direct download after error: {err}"
            );
        }
    }
    download_to_file_once(url, output, cancel, &mut on_progress).await
}

async fn download_to_file_once<F>(
    url: &str,
    output: &Path,
    cancel: Option<&Arc<AtomicBool>>,
    on_progress: &mut F,
) -> Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    if is_cancelled(cancel) {
        anyhow::bail!(CANCELLED_ERROR);
    }
    let mut response = cancellable(http_client().get(url).send(), cancel)
        .await?
        .map_err(|err| anyhow::Error::new(err.without_url()))
        .context("request failed")?
        .error_for_status()
        .map_err(|err| anyhow::Error::new(err.without_url()))
        .context("bad response")?;

    let total = response.content_length();
    if let Some(parent) = output.parent() {
        fs::create_dir_all(parent).await?;
    }

    let tmp_path = temp_download_path(output);
    let transfer = async {
        let mut file = BufWriter::with_capacity(
            WRITE_BUFFER_BYTES,
            fs::File::create(&tmp_path).await?,
        );
        let mut downloaded = 0u64;
        let mut reported = None;
        let mut last_report = Instant::now() - PROGRESS_INTERVAL;
        loop {
            let chunk = cancellable(response.chunk(), cancel)
                .await?
                .map_err(|err| anyhow::Error::new(err.without_url()))?;
            let Some(chunk) = chunk else {
                break;
            };
            if is_cancelled(cancel) {
                anyhow::bail!(CANCELLED_ERROR);
            }
            file.write_all(&chunk).await?;
            downloaded += chunk.len() as u64;
            let now = Instant::now();
            if now.duration_since(last_report) >= PROGRESS_INTERVAL
                || total.is_some_and(|expected| downloaded >= expected)
            {
                on_progress(downloaded, total);
                reported = Some(downloaded);
                last_report = now;
            }
        }
        if is_cancelled(cancel) {
            anyhow::bail!(CANCELLED_ERROR);
        }
        if let Some(expected) = total {
            if downloaded != expected {
                anyhow::bail!(
                    "unexpected EOF: downloaded {downloaded} of {expected} bytes"
                );
            }
        }
        if reported != Some(downloaded) {
            on_progress(downloaded, total);
        }
        file.flush().await?;
        Ok::<(), anyhow::Error>(())
    }
    .await;

    if let Err(err) = transfer {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(err);
    }

    if let Err(err) = publish_staged(&tmp_path, output) {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(err);
    }
    Ok(())
}

pub async fn download_qobuz_backup_to_file<F>(
    file_url: &TrackFileUrlDto,
    output: &Path,
    cancel: Option<&Arc<AtomicBool>>,
    mut on_progress: F,
) -> Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    if is_cancelled(cancel) {
        anyhow::bail!(CANCELLED_ERROR);
    }
    if file_url.n_segments.unwrap_or(0) == 0 {
        if let Some(url) = file_url.url.as_deref().filter(|url| !url.trim().is_empty()) {
            return download_to_file(url, output, cancel, on_progress).await;
        }
    }

    let template = file_url
        .url_template
        .as_deref()
        .filter(|url| !url.trim().is_empty())
        .ok_or_else(|| anyhow::anyhow!("backup download URL missing"))?;
    let n_segments = file_url
        .n_segments
        .filter(|n| *n > 0)
        .ok_or_else(|| anyhow::anyhow!("backup download has no segments"))?;
    let key = parse_qobuz_backup_key(file_url.key.as_deref());

    if let Some(parent) = output.parent() {
        fs::create_dir_all(parent).await?;
    }
    let tmp_path = temp_download_path(output);

    let transfer = async {
        let mut file = BufWriter::with_capacity(
            WRITE_BUFFER_BYTES,
            fs::File::create(&tmp_path).await?,
        );
        let mut downloaded = 0u64;

        if is_cancelled(cancel) {
            anyhow::bail!(CANCELLED_ERROR);
        }
        let init_url = template.replace("$SEGMENT$", "0");
        let init = download_segment(&init_url, cancel).await?;
        let init_data = extract_flac_header(&init).unwrap_or(init);
        file.write_all(&init_data).await?;
        downloaded += init_data.len() as u64;
        on_progress(downloaded, None);
        let mut last_report = Instant::now();

        for segment in 1..=n_segments {
            if is_cancelled(cancel) {
                anyhow::bail!(CANCELLED_ERROR);
            }

            let url = template.replace("$SEGMENT$", &segment.to_string());
            let mut data = download_segment(&url, cancel).await?;
            let frames = decrypt_and_extract_frames(&mut data, key.as_ref())?;
            file.write_all(&frames).await?;
            downloaded += frames.len() as u64;
            let now = Instant::now();
            if segment == n_segments
                || now.duration_since(last_report) >= PROGRESS_INTERVAL
            {
                on_progress(downloaded, None);
                last_report = now;
            }
        }

        file.flush().await?;
        Ok::<(), anyhow::Error>(())
    }
    .await;

    if let Err(err) = transfer {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(err);
    }

    if let Err(err) = publish_staged(&tmp_path, output) {
        let _ = fs::remove_file(&tmp_path).await;
        return Err(err);
    }
    Ok(())
}

pub async fn download_artwork(
    url: &str,
    folder: &Path,
    cancel: Option<&Arc<AtomicBool>>,
) -> Result<Option<PathBuf>> {
    let output = folder.join("cover.jpg");
    // Always fetch the requested album's cover. Reusing an existing cover.jpg
    // embeds the wrong album art for flat single-track download folders.
    download_to_file(url, &output, cancel, |_, _| {}).await?;
    Ok(Some(output))
}

async fn download_segment(url: &str, cancel: Option<&Arc<AtomicBool>>) -> Result<Vec<u8>> {
    let client = http_client();
    let mut last_error = String::from("unknown segment download error");
    for attempt in 0..3 {
        if is_cancelled(cancel) {
            anyhow::bail!(CANCELLED_ERROR);
        }
        if attempt > 0 {
            tokio::time::sleep(Duration::from_millis(500 * attempt as u64)).await;
        }

        match cancellable(client.get(url).send(), cancel).await? {
            Ok(mut resp) => {
                let status = resp.status();
                if !status.is_success() {
                    last_error = format!("HTTP {status}");
                    continue;
                }
                let expected = resp.content_length();
                let capacity = expected
                    .unwrap_or(0)
                    .min(16 * 1024 * 1024) as usize;
                let mut bytes = Vec::with_capacity(capacity);
                let mut body_error = None;
                loop {
                    match cancellable(resp.chunk(), cancel).await? {
                        Ok(Some(chunk)) => {
                            if is_cancelled(cancel) {
                                anyhow::bail!(CANCELLED_ERROR);
                            }
                            bytes.extend_from_slice(&chunk);
                        }
                        Ok(None) => break,
                        Err(err) => {
                            body_error = Some(err.without_url().to_string());
                            break;
                        }
                    }
                }
                if let Some(err) = body_error {
                    last_error = err;
                    continue;
                }
                if is_cancelled(cancel) {
                    anyhow::bail!(CANCELLED_ERROR);
                }
                if let Some(expected) = expected {
                    if bytes.len() as u64 != expected {
                        last_error = format!(
                            "unexpected EOF: downloaded {} of {expected} bytes",
                            bytes.len()
                        );
                        continue;
                    }
                }
                return Ok(bytes);
            }
            Err(err) => last_error = err.without_url().to_string(),
        }
    }
    anyhow::bail!("backup segment download failed: {last_error}")
}

const QBZ1_UUID: [u8; 16] = [
    0x3b, 0x42, 0x12, 0x92, 0x56, 0xf3, 0x5f, 0x75, 0x92, 0x36, 0x63, 0xb6, 0x9a, 0x1f, 0x52, 0xb2,
];

fn read_u32_be(data: &[u8], offset: usize) -> u32 {
    u32::from_be_bytes(data[offset..offset + 4].try_into().unwrap())
}

fn read_u24_be(data: &[u8], offset: usize) -> u32 {
    ((data[offset] as u32) << 16) | ((data[offset + 1] as u32) << 8) | (data[offset + 2] as u32)
}

fn parse_qobuz_backup_key(encryption_key: Option<&str>) -> Option<[u8; 16]> {
    let bytes = hex::decode(encryption_key?).ok()?;
    (bytes.len() == 16).then(|| bytes.try_into().unwrap())
}

fn extract_flac_header(data: &[u8]) -> Option<Vec<u8>> {
    let blocks = find_dfla_blocks(data)?;
    let mut out = Vec::with_capacity(4 + blocks.len());
    out.extend_from_slice(b"fLaC");
    out.extend_from_slice(blocks);
    Some(out)
}

fn find_dfla_blocks(data: &[u8]) -> Option<&[u8]> {
    let mut pos = 0usize;
    while pos + 8 <= data.len() {
        let size = read_u32_be(data, pos) as usize;
        if size < 8 || pos + size > data.len() {
            break;
        }
        let box_type = &data[pos + 4..pos + 8];
        if box_type == b"dfLa" {
            let body = &data[pos + 8..pos + size];
            if body.len() <= 4 {
                return None;
            }
            return Some(&body[4..]);
        }

        let inner = match box_type {
            b"moov" | b"trak" | b"mdia" | b"minf" | b"stbl" => Some(&data[pos + 8..pos + size]),
            b"stsd" if pos + 16 <= pos + size => Some(&data[pos + 16..pos + size]),
            b"fLaC" if pos + 36 <= pos + size => Some(&data[pos + 36..pos + size]),
            _ => None,
        };
        if let Some(inner) = inner {
            if let Some(result) = find_dfla_blocks(inner) {
                return Some(result);
            }
        }
        pos += size;
    }
    None
}

fn decrypt_and_extract_frames(data: &mut [u8], key: Option<&[u8; 16]>) -> Result<Vec<u8>> {
    let mut frames = Vec::new();
    let mut pos = 0usize;
    while pos + 8 <= data.len() {
        let box_size = read_u32_be(data, pos) as usize;
        if box_size < 8 || pos + box_size > data.len() {
            break;
        }

        if data[pos + 4..pos + 8] == *b"uuid"
            && box_size >= 36
            && data[pos + 8..pos + 24] == QBZ1_UUID
        {
            let body = pos + 24;
            if body + 12 > data.len() {
                pos += box_size;
                continue;
            }

            let raw_offset = read_u32_be(data, body + 4) as usize;
            let num_samples = read_u24_be(data, body + 9) as usize;
            if num_samples == 0 || num_samples > 10000 {
                pos += box_size;
                continue;
            }
            let sample_data_start = pos + raw_offset;
            let table_start = body + 12;

            let mut offset = sample_data_start;
            for i in 0..num_samples {
                let entry = table_start + i * 16;
                if entry + 16 > data.len() || offset >= data.len() {
                    break;
                }
                let size = read_u32_be(data, entry) as usize;
                let encrypted = u16::from_be_bytes([data[entry + 6], data[entry + 7]]) != 0;
                let end = offset + size;
                if end > data.len() {
                    break;
                }
                if encrypted {
                    if let Some(key) = key {
                        let mut iv = [0u8; 16];
                        iv[..8].copy_from_slice(&data[entry + 8..entry + 16]);
                        Ctr128BE::<Aes128>::new(key.into(), (&iv).into())
                            .apply_keystream(&mut data[offset..end]);
                    }
                }
                frames.extend_from_slice(&data[offset..end]);
                offset = end;
            }
        }
        pos += box_size;
    }
    Ok(frames)
}

pub fn tag_audio_file(path: &Path, ext: &str, meta: &TagMetadata, cover_path: Option<&Path>) -> Result<()> {
    match ext {
        "flac" => tag_flac_file(path, meta, cover_path),
        "mp3" => tag_mp3_file(path, meta, cover_path),
        _ => Ok(()),
    }
}

pub fn year_from_date(date: &str) -> String {
    let prefix: String = date.chars().take(4).collect();
    if prefix.len() == 4 && prefix.chars().all(|ch| ch.is_ascii_digit()) {
        prefix
    } else {
        "Unknown".to_string()
    }
}

pub fn max_disc_number(tracks: &[TrackDto]) -> i32 {
    tracks
        .iter()
        .map(|track| track.media_number.unwrap_or(1).max(1))
        .max()
        .unwrap_or(1)
}

fn set_id3_text_if(tag: &mut id3::Tag, id: &str, value: Option<&str>) {
    if let Some(value) = value.map(str::trim).filter(|value| !value.is_empty()) {
        tag.set_text(id, value.to_string());
    }
}

fn set_id3_extended_if(tag: &mut id3::Tag, description: &str, value: Option<&str>) {
    if let Some(value) = value.map(str::trim).filter(|value| !value.is_empty()) {
        tag.add_frame(ExtendedText {
            description: description.to_string(),
            value: value.to_string(),
        });
    }
}

fn tag_mp3_file(path: &Path, meta: &TagMetadata, cover_path: Option<&Path>) -> Result<()> {
    let mut tag = id3::Tag::read_from_path(path).unwrap_or_else(|_| id3::Tag::new());
    tag.set_title(&meta.title);
    tag.set_artist(&meta.artist);
    tag.set_album(&meta.album);
    tag.set_album_artist(&meta.album_artist);
    if meta.track_number > 0 {
        tag.set_track(meta.track_number as u32);
    }
    if meta.track_total > 0 {
        tag.set_total_tracks(meta.track_total as u32);
    }
    if meta.disc_number > 0 {
        tag.set_disc(meta.disc_number as u32);
    } else {
        tag.remove("TPOS");
    }
    if meta.disc_total > 0 {
        tag.set_total_discs(meta.disc_total as u32);
    }
    if !meta.date.trim().is_empty() {
        tag.remove("TYER");
        tag.set_text("TDRC", meta.date.clone());
    }
    if let Some(genre) = &meta.genre {
        tag.set_genre(genre);
    }
    if let Some(composer) = &meta.composer {
        tag.set_text("TCOM", composer.clone());
    }
    set_id3_text_if(&mut tag, "TCOP", meta.copyright.as_deref());
    set_id3_text_if(&mut tag, "TSRC", meta.isrc.as_deref());
    set_id3_text_if(&mut tag, "TPUB", meta.label.as_deref());
    if let Some(comment) = &meta.comment {
        tag.add_frame(Comment {
            lang: "eng".to_string(),
            description: String::new(),
            text: comment.clone(),
        });
    }
    set_id3_extended_if(&mut tag, "DESCRIPTION", meta.description.as_deref());
    set_id3_extended_if(&mut tag, "BARCODE", meta.barcode.as_deref());
    set_id3_extended_if(&mut tag, "WORK", meta.work.as_deref());
    if let Some(work) = &meta.work {
        tag.set_text("TIT1", work.clone());
    }
    set_id3_extended_if(
        &mut tag,
        "REPLAYGAIN_TRACK_GAIN",
        meta.replaygain_track_gain.as_deref(),
    );
    set_id3_extended_if(
        &mut tag,
        "REPLAYGAIN_ALBUM_GAIN",
        meta.replaygain_album_gain.as_deref(),
    );
    set_id3_extended_if(
        &mut tag,
        "REPLAYGAIN_TRACK_PEAK",
        meta.replaygain_track_peak.as_deref(),
    );
    set_id3_extended_if(
        &mut tag,
        "REPLAYGAIN_ALBUM_PEAK",
        meta.replaygain_album_peak.as_deref(),
    );
    set_id3_extended_if(
        &mut tag,
        "SOURCE_PLATFORM",
        Some(meta.source_platform.as_str()),
    );
    set_id3_extended_if(
        &mut tag,
        "SOURCE_TRACK_ID",
        Some(meta.source_track_id.as_str()),
    );
    set_id3_extended_if(
        &mut tag,
        "SOURCE_ALBUM_ID",
        meta.source_album_id.as_deref(),
    );
    set_id3_extended_if(
        &mut tag,
        "SOURCE_ARTIST_ID",
        meta.source_artist_id.as_deref(),
    );
    if let Some(lyrics) = &meta.lyrics {
        tag.remove_all_lyrics();
        tag.remove("SYLT");
        tag.add_frame(Id3Lyrics {
            lang: "eng".to_string(),
            description: String::new(),
            text: lyrics.clone(),
        });
        let synced = parse_lrc_timestamps(lyrics);
        if !synced.is_empty() {
            tag.add_frame(SynchronisedLyrics {
                lang: "eng".to_string(),
                timestamp_format: TimestampFormat::Ms,
                content_type: SynchronisedLyricsType::Lyrics,
                description: String::new(),
                content: synced,
            });
        }
    }
    tag.remove_all_pictures();
    if let Some(cover_path) = cover_path {
        let data = std::fs::read(cover_path)?;
        tag.add_frame(Picture {
            mime_type: "image/jpeg".to_string(),
            picture_type: PictureType::CoverFront,
            description: String::new(),
            data,
        });
    }
    tag.write_to_path(path, Version::Id3v24)?;
    Ok(())
}

fn set_vorbis_if(tag: &mut metaflac::Tag, key: &str, value: Option<&str>) {
    if let Some(value) = value.map(str::trim).filter(|value| !value.is_empty()) {
        tag.set_vorbis(key, vec![value.to_string()]);
    }
}

fn tag_flac_file(path: &Path, meta: &TagMetadata, cover_path: Option<&Path>) -> Result<()> {
    let mut tag = metaflac::Tag::read_from_path(path).unwrap_or_else(|_| metaflac::Tag::new());
    tag.set_vorbis("TITLE", vec![meta.title.clone()]);
    tag.set_vorbis("ARTIST", vec![meta.artist.clone()]);
    tag.set_vorbis("ALBUM", vec![meta.album.clone()]);
    tag.set_vorbis("ALBUMARTIST", vec![meta.album_artist.clone()]);
    if meta.track_number > 0 {
        tag.set_vorbis("TRACKNUMBER", vec![meta.track_number.to_string()]);
    }
    if meta.track_total > 0 {
        tag.set_vorbis("TRACKTOTAL", vec![meta.track_total.to_string()]);
    }
    if meta.disc_number > 0 {
        tag.set_vorbis("DISCNUMBER", vec![meta.disc_number.to_string()]);
    } else {
        tag.remove_vorbis("DISCNUMBER");
    }
    if meta.disc_total > 0 {
        tag.set_vorbis("DISCTOTAL", vec![meta.disc_total.to_string()]);
    } else {
        tag.remove_vorbis("DISCTOTAL");
    }
    set_vorbis_if(&mut tag, "DATE", Some(meta.date.as_str()));
    set_vorbis_if(&mut tag, "GENRE", meta.genre.as_deref());
    set_vorbis_if(&mut tag, "COMPOSER", meta.composer.as_deref());
    set_vorbis_if(&mut tag, "COMMENT", meta.comment.as_deref());
    set_vorbis_if(&mut tag, "DESCRIPTION", meta.description.as_deref());
    set_vorbis_if(&mut tag, "LYRICS", meta.lyrics.as_deref());
    set_vorbis_if(&mut tag, "COPYRIGHT", meta.copyright.as_deref());
    set_vorbis_if(&mut tag, "ISRC", meta.isrc.as_deref());
    set_vorbis_if(&mut tag, "LABEL", meta.label.as_deref());
    set_vorbis_if(&mut tag, "BARCODE", meta.barcode.as_deref());
    set_vorbis_if(&mut tag, "WORK", meta.work.as_deref());
    set_vorbis_if(&mut tag, "GROUPING", meta.work.as_deref());
    set_vorbis_if(
        &mut tag,
        "REPLAYGAIN_TRACK_GAIN",
        meta.replaygain_track_gain.as_deref(),
    );
    set_vorbis_if(
        &mut tag,
        "REPLAYGAIN_ALBUM_GAIN",
        meta.replaygain_album_gain.as_deref(),
    );
    set_vorbis_if(
        &mut tag,
        "REPLAYGAIN_TRACK_PEAK",
        meta.replaygain_track_peak.as_deref(),
    );
    set_vorbis_if(
        &mut tag,
        "REPLAYGAIN_ALBUM_PEAK",
        meta.replaygain_album_peak.as_deref(),
    );
    set_vorbis_if(
        &mut tag,
        "SOURCE_PLATFORM",
        Some(meta.source_platform.as_str()),
    );
    set_vorbis_if(
        &mut tag,
        "SOURCE_TRACK_ID",
        Some(meta.source_track_id.as_str()),
    );
    set_vorbis_if(&mut tag, "SOURCE_ALBUM_ID", meta.source_album_id.as_deref());
    set_vorbis_if(
        &mut tag,
        "SOURCE_ARTIST_ID",
        meta.source_artist_id.as_deref(),
    );
    tag.remove_picture_type(FlacPictureType::CoverFront);
    if let Some(cover_path) = cover_path {
        let data = std::fs::read(cover_path)?;
        tag.add_picture("image/jpeg", FlacPictureType::CoverFront, data);
    }
    tag.write_to_path(path)?;
    Ok(())
}

fn genre_name(genre: Option<&GenreDto>) -> Option<String> {
    genre.and_then(|g| g.name.clone()).filter(|s| !s.trim().is_empty())
}

fn explicit_suffix(track: &TrackDto) -> &'static str {
    if track.parental_warning.unwrap_or(false) {
        " (Explicit)"
    } else {
        ""
    }
}

fn title_case(source: &str) -> String {
    let mut chars = source.chars();
    match chars.next() {
        Some(first) => first.to_ascii_uppercase().to_string() + chars.as_str(),
        None => String::new(),
    }
}

fn container_from_url_dto(url: &TrackFileUrlDto, format: Format) -> String {
    match file_extension(url, format).as_str() {
        "mp3" => "MP3".to_string(),
        "m4a" => "M4A".to_string(),
        _ => "FLAC".to_string(),
    }
}

fn rate_string(rate: f64) -> String {
    if rate.fract() == 0.0 {
        format!("{}", rate as i32)
    } else {
        let mut s = format!("{rate:.4}");
        while s.contains('.') && s.ends_with('0') {
            s.pop();
        }
        if s.ends_with('.') {
            s.pop();
        }
        s
    }
}

fn clean_name(input: &str, restrict_characters: bool, truncate_to: usize) -> String {
    let mut out = String::with_capacity(input.len());
    for ch in input.trim().chars() {
        let invalid = matches!(ch, '<' | '>' | ':' | '"' | '/' | '\\' | '|' | '?' | '*')
            || ch.is_control();
        let safe = if invalid { '_' } else { ch };
        if restrict_characters && !((' '..='~').contains(&safe)) {
            continue;
        }
        out.push(safe);
    }

    let mut cleaned = out.trim().to_string();
    if truncate_to > 0 {
        cleaned = cleaned.chars().take(truncate_to).collect();
        cleaned = cleaned.trim().to_string();
    }
    // Never allow a sanitized component to resolve to the parent directory.
    // Keep UTF-8 filenames within common 255-byte filesystem component limits
    // while leaving room for an extension and numbered prefix.
    while cleaned.len() > 236 {
        cleaned.pop();
    }
    cleaned = cleaned.trim_end_matches([' ', '.']).to_string();
    if cleaned.is_empty() || cleaned.chars().all(|c| c == '.') {
        "Unknown".to_string()
    } else {
        cleaned
    }
}

fn format_template(template: &str, values: &[(&str, String)]) -> String {
    let mut out = String::with_capacity(template.len() + 16);
    let chars: Vec<char> = template.chars().collect();
    let mut idx = 0usize;

    while idx < chars.len() {
        if chars[idx] != '{' {
            out.push(chars[idx]);
            idx += 1;
            continue;
        }

        let Some(end) = chars[idx + 1..].iter().position(|&ch| ch == '}') else {
            out.push(chars[idx]);
            idx += 1;
            continue;
        };
        let end = idx + 1 + end;
        let token: String = chars[idx + 1..end].iter().collect();
        let mut parts = token.splitn(2, ':');
        let key = parts.next().unwrap_or("");
        let width = parts.next().and_then(|v| v.trim_start_matches('0').parse::<usize>().ok());
        let mut value = values
            .iter()
            .find_map(|(name, value)| (*name == key).then(|| value.clone()))
            .unwrap_or_default();
        if let Some(width) = width {
            if let Ok(number) = value.parse::<i32>() {
                value = format!("{number:0width$}");
            }
        }
        out.push_str(&value);
        idx = end + 1;
    }

    out
}

#[cfg(test)]
mod metadata_tests {
    use super::*;
    use serde_json::json;

    fn rich_track() -> TrackDto {
        serde_json::from_value(json!({
            "id": 42,
            "title": "Song",
            "isrc": "USABC1234567",
            "copyright": "(P) 2020 Example Records",
            "work": "Polovtsian Dances",
            "release_date_original": "2020-05-01",
            "track_number": 5,
            "media_number": 2,
            "performer": { "id": 7, "name": "Artist" },
            "composer": { "id": 8, "name": "Composer" },
            "audio_info": {
                "replaygain_track_gain": -8.68,
                "replaygain_track_peak": 0.977264
            },
            "album": {
                "id": "abc123",
                "title": "Album",
                "artist": { "id": 9, "name": "Album Artist" },
                "label": { "id": 3, "name": "Label" },
                "upc": "0602488154758",
                "description": "Album description",
                "release_date_original": "2020-05-01",
                "media_count": 2,
                "genre": { "id": 1, "name": "Jazz" },
                "replaygain_album_gain": -8.1,
                "replaygain_album_peak": 1.001
            }
        }))
        .unwrap()
    }

    #[test]
    fn builds_rich_tag_metadata() {
        let settings = DownloadSettings::default();
        let track = rich_track();
        let meta = build_tag_metadata(
            &settings,
            &track,
            "Song",
            2,
            12,
            None,
            None,
            Some("[00:01.00]Hello"),
        );
        assert_eq!(meta.date, "2020-05-01");
        assert_eq!(meta.genre.as_deref(), Some("Jazz"));
        assert_eq!(meta.composer.as_deref(), Some("Composer"));
        assert_eq!(meta.description.as_deref(), Some("Album description"));
        assert_eq!(meta.lyrics.as_deref(), Some("[00:01.00]Hello"));
        assert_eq!(meta.copyright.as_deref(), Some("℗ 2020 Example Records"));
        assert_eq!(meta.isrc.as_deref(), Some("USABC1234567"));
        assert_eq!(meta.label.as_deref(), Some("Label"));
        assert_eq!(meta.barcode.as_deref(), Some("0602488154758"));
        assert_eq!(meta.work.as_deref(), Some("Polovtsian Dances"));
        assert_eq!(meta.replaygain_track_gain.as_deref(), Some("-8.68 dB"));
        assert_eq!(meta.replaygain_album_gain.as_deref(), Some("-8.1 dB"));
        assert_eq!(meta.replaygain_track_peak.as_deref(), Some("0.977264"));
        assert_eq!(meta.replaygain_album_peak.as_deref(), Some("1.001"));
        assert_eq!(meta.source_platform, "QOBUZ");
        assert_eq!(meta.source_track_id, "42");
        assert_eq!(meta.source_album_id.as_deref(), Some("abc123"));
        assert_eq!(meta.source_artist_id.as_deref(), Some("7"));
        assert_eq!(meta.disc_number, 2);
        assert_eq!(meta.disc_total, 2);
    }

    #[test]
    fn playlist_override_renumbers_and_omits_disc_tags() {
        let settings = DownloadSettings::default();
        let track = rich_track();
        let meta = build_tag_metadata(
            &settings,
            &track,
            "Song",
            2,
            20,
            Some("Road Trip"),
            Some(3),
            None,
        );
        assert_eq!(meta.album, "Road Trip");
        assert_eq!(meta.album_artist, "Various Artists");
        assert_eq!(meta.track_number, 3);
        assert_eq!(meta.track_total, 20);
        assert_eq!(meta.disc_number, 0);
        assert_eq!(meta.disc_total, 0);
        // Track-level metadata still survives the playlist overrides.
        assert_eq!(meta.isrc.as_deref(), Some("USABC1234567"));
        assert_eq!(meta.date, "2020-05-01");
    }

    #[test]
    fn normalizes_copyright_markers() {
        assert_eq!(normalize_copyright("(c) test (P) other"), "© test ℗ other");
    }

    #[test]
    fn parses_lrc_timestamps_for_native_synced_tags() {
        let entries = parse_lrc_timestamps(
            "[00:01.00]Hello\n[00:05.250]World\n[00:05.25][00:09.5]Again\n[00:07.00]",
        );
        assert_eq!(
            entries,
            vec![
                (1000, "Hello".to_string()),
                (5250, "World".to_string()),
                (5250, "Again".to_string()),
                (9500, "Again".to_string()),
            ]
        );
    }

    #[test]
    fn temporary_download_paths_are_unique_and_local() {
        let output = std::path::Path::new("/music/Album/Song.flac");
        let first = temp_download_path(output);
        let second = temp_download_path(output);
        assert_ne!(first, second);
        assert_eq!(first.parent(), output.parent());
        assert!(first.to_string_lossy().ends_with(".part"));
    }

    #[tokio::test]
    async fn cancelled_download_stops_before_network_or_retry() {
        let dir = std::env::temp_dir().join(format!(
            "qobuz-qt-cancel-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_nanos())
                .unwrap_or(0)
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let output = dir.join("song.flac");
        let cancel = Arc::new(AtomicBool::new(true));
        let err = download_to_file(
            "http://127.0.0.1:1/never-contacted",
            &output,
            Some(&cancel),
            |_, _| {},
        )
        .await
        .unwrap_err();
        assert!(err.to_string().contains(CANCELLED_ERROR));
        assert!(!output.exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn publish_preserves_existing_file_when_staged_publish_fails() {
        let dir = std::env::temp_dir().join(format!(
            "qobuz-qt-publish-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_nanos())
                .unwrap_or(0)
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let output = dir.join("song.flac");
        std::fs::write(&output, b"old-good-audio").unwrap();
        let missing = dir.join("missing.part");
        assert!(publish_staged(&missing, &output).is_err());
        assert_eq!(std::fs::read(&output).unwrap(), b"old-good-audio");

        let staged = dir.join("ready.part");
        std::fs::write(&staged, b"new-good-audio").unwrap();
        publish_staged(&staged, &output).unwrap();
        assert_eq!(std::fs::read(&output).unwrap(), b"new-good-audio");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn validation_rejects_empty_and_non_audio_files() {
        let dir = std::env::temp_dir().join(format!(
            "qobuz-qt-validate-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_nanos())
                .unwrap_or(0)
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let empty = dir.join("empty.flac");
        std::fs::write(&empty, b"").unwrap();
        assert!(validate_audio_file(&empty, "flac").is_err());
        let invalid = dir.join("invalid.flac");
        std::fs::write(&invalid, b"not audio bytes").unwrap();
        assert!(validate_audio_file(&invalid, "flac").is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn sanitized_dot_names_stay_inside_download_root() {
        let settings = DownloadSettings::default();
        let folder = playlist_folder_path(&settings, "qobuz", "..");
        assert_eq!(folder.file_name().and_then(|n| n.to_str()), Some("Unknown"));
        assert!(folder.starts_with(settings.base_folder("qobuz")));
        assert_eq!(clean_name("...", false, 120), "Unknown");
    }

    #[test]
    fn writes_rich_tags_to_mp3_and_flac() {
        use id3::TagLike;
        use std::process::Command;

        if Command::new("ffmpeg").arg("-version").output().is_err() {
            return;
        }
        let dir = std::env::temp_dir().join(format!(
            "qobuz-qt-tag-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_nanos())
                .unwrap_or(0)
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let flac_path = dir.join("sample.flac");
        let mp3_path = dir.join("sample.mp3");

        let make_file = |path: &std::path::Path, codec: &str| {
            Command::new("ffmpeg")
                .args([
                    "-y",
                    "-hide_banner",
                    "-loglevel",
                    "error",
                    "-f",
                    "lavfi",
                    "-i",
                    "anullsrc=r=44100:cl=mono",
                    "-t",
                    "0.2",
                    "-c:a",
                    codec,
                ])
                .arg(path)
                .status()
                .map(|status| status.success())
                .unwrap_or(false)
        };

        let track = rich_track();
        let settings = DownloadSettings::default();
        let meta = build_tag_metadata(
            &settings,
            &track,
            "Song",
            2,
            12,
            None,
            None,
            Some("[00:01.00]Hello"),
        );

        if make_file(&flac_path, "flac") {
            tag_audio_file(&flac_path, "flac", &meta, None).unwrap();
            let tag = metaflac::Tag::read_from_path(&flac_path).unwrap();
            let vorbis = |key: &str| {
                tag.get_vorbis(key)
                    .and_then(|mut values| values.next().map(str::to_string))
            };
            assert_eq!(vorbis("DATE").as_deref(), Some("2020-05-01"));
            assert_eq!(vorbis("ISRC").as_deref(), Some("USABC1234567"));
            assert_eq!(vorbis("COPYRIGHT").as_deref(), Some("℗ 2020 Example Records"));
            assert_eq!(vorbis("LABEL").as_deref(), Some("Label"));
            assert_eq!(vorbis("BARCODE").as_deref(), Some("0602488154758"));
            assert_eq!(vorbis("WORK").as_deref(), Some("Polovtsian Dances"));
            assert_eq!(vorbis("GROUPING").as_deref(), Some("Polovtsian Dances"));
            assert_eq!(vorbis("LYRICS").as_deref(), Some("[00:01.00]Hello"));
            assert_eq!(vorbis("REPLAYGAIN_TRACK_GAIN").as_deref(), Some("-8.68 dB"));
            assert_eq!(vorbis("SOURCE_PLATFORM").as_deref(), Some("QOBUZ"));
            assert_eq!(vorbis("SOURCE_TRACK_ID").as_deref(), Some("42"));
        }

        if make_file(&mp3_path, "libmp3lame") {
            tag_audio_file(&mp3_path, "mp3", &meta, None).unwrap();
            let tag = id3::Tag::read_from_path(&mp3_path).unwrap();
            assert_eq!(tag.title(), Some("Song"));
            assert_eq!(
                tag.get("TDRC").and_then(|frame| frame.content().text()),
                Some("2020-05-01")
            );
            assert_eq!(
                tag.get("TCOP").and_then(|frame| frame.content().text()),
                Some("℗ 2020 Example Records")
            );
            assert_eq!(
                tag.get("TSRC").and_then(|frame| frame.content().text()),
                Some("USABC1234567")
            );
            assert_eq!(
                tag.get("TPUB").and_then(|frame| frame.content().text()),
                Some("Label")
            );
            assert_eq!(
                tag.get("TIT1").and_then(|frame| frame.content().text()),
                Some("Polovtsian Dances")
            );
            assert_eq!(
                tag.lyrics().next().map(|lyrics| lyrics.text.as_str()),
                Some("[00:01.00]Hello")
            );
            let synced = tag.synchronised_lyrics().next().unwrap();
            assert_eq!(synced.timestamp_format, TimestampFormat::Ms);
            assert_eq!(synced.content, vec![(1000, "Hello".to_string())]);
            assert!(tag.extended_texts().any(|text| {
                text.description == "BARCODE" && text.value == "0602488154758"
            }));
            assert!(tag.extended_texts().any(|text| {
                text.description == "SOURCE_PLATFORM" && text.value == "QOBUZ"
            }));
        }

        let _ = std::fs::remove_dir_all(&dir);
    }
}
