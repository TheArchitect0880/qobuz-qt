use std::path::{Path, PathBuf};
use std::sync::{atomic::{AtomicBool, Ordering}, Arc};
use std::time::Duration;

use aes::Aes128;
use anyhow::{Context, Result};
use ctr::cipher::{KeyIvInit, StreamCipher};
use ctr::Ctr128BE;
use id3::{frame::{Comment, Picture, PictureType}, TagLike, Version};
use metaflac::block::PictureType as FlacPictureType;
use serde::{Deserialize, Serialize};
use tokio::fs;
use tokio::io::AsyncWriteExt;

use crate::api::{AlbumDto, Format, GenreDto, TrackDto, TrackFileUrlDto};

const DEFAULT_FOLDER_FORMAT: &str = "{albumartist} - {title} ({year}) [{container}] [{bit_depth}B-{sampling_rate}kHz]";
const DEFAULT_TRACK_FORMAT: &str = "{tracknumber:02}. {artist} - {title}{explicit}";
pub const CANCELLED_ERROR: &str = "download cancelled";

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
    pub year: String,
    pub genre: Option<String>,
    pub composer: Option<String>,
    pub comment: Option<String>,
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

pub fn build_tag_metadata(
    settings: &DownloadSettings,
    track: &TrackDto,
    title: &str,
    album_disc_total: i32,
    track_total: i32,
    playlist_name: Option<&str>,
    playlist_position: Option<usize>,
) -> TagMetadata {
    let artist = track
        .performer
        .as_ref()
        .and_then(|a| a.name.as_deref())
        .unwrap_or("Unknown")
        .to_string();
    let track_album = track.album.as_ref();
    let mut album = track_album
        .and_then(|a| a.title.as_deref())
        .unwrap_or("Unknown")
        .to_string();
    let mut album_artist = track_album
        .and_then(|a| a.artist.as_ref())
        .and_then(|a| a.name.as_deref())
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

    TagMetadata {
        title: title.to_string(),
        artist,
        album,
        album_artist,
        track_number,
        track_total,
        disc_number: track.media_number.unwrap_or(1).max(1),
        disc_total: album_disc_total.max(1),
        year: track_album
            .and_then(|a| a.release_date_original.as_deref())
            .map(year_from_date)
            .unwrap_or_else(|| "Unknown".to_string()),
        genre: track_album.and_then(|a| genre_name(a.genre.as_ref())),
        composer: track
            .composer
            .as_ref()
            .and_then(|c| c.name.as_deref())
            .map(ToOwned::to_owned),
        comment: Some("Downloaded with qobuz-qt".to_string()),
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

pub async fn download_to_file<F>(url: &str, output: &Path, cancel: Option<&Arc<AtomicBool>>, mut on_progress: F) -> Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    let first = download_to_file_once(url, output, cancel, &mut on_progress).await;
    if first.is_ok() {
        return first;
    }
    eprintln!(
        "[download] retrying direct download after error: {}",
        first.unwrap_err()
    );
    download_to_file_once(url, output, cancel, &mut on_progress).await
}

async fn download_to_file_once<F>(url: &str, output: &Path, cancel: Option<&Arc<AtomicBool>>, on_progress: &mut F) -> Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    let client = reqwest::Client::new();
    let mut response = client
        .get(url)
        .send()
        .await
        .map_err(|err| anyhow::Error::new(err.without_url()))
        .context("request failed")?
        .error_for_status()
        .map_err(|err| anyhow::Error::new(err.without_url()))
        .context("bad response")?;

    let total = response.content_length();
    if let Some(parent) = output.parent() {
        fs::create_dir_all(parent).await?;
    }

    let file_name = output
        .file_name()
        .and_then(|name| name.to_str())
        .unwrap_or("download");
    let tmp_path = output.with_file_name(format!("{}.part", file_name));
    if fs::try_exists(&tmp_path).await.unwrap_or(false) {
        let _ = fs::remove_file(&tmp_path).await;
    }

    let mut file = fs::File::create(&tmp_path).await?;
    let mut downloaded = 0u64;
    while let Some(chunk) = response.chunk().await? {
        if cancel.is_some_and(|flag| flag.load(Ordering::Relaxed)) {
            drop(file);
            let _ = fs::remove_file(&tmp_path).await;
            anyhow::bail!(CANCELLED_ERROR);
        }
        file.write_all(&chunk).await?;
        downloaded += chunk.len() as u64;
        on_progress(downloaded, total);
    }
    if let Some(expected) = total {
        if downloaded != expected {
            anyhow::bail!("unexpected EOF: downloaded {downloaded} of {expected} bytes");
        }
    }
    file.flush().await?;
    drop(file);

    if fs::try_exists(output).await.unwrap_or(false) {
        let _ = fs::remove_file(output).await;
    }
    fs::rename(&tmp_path, output).await?;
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
    let file_name = output
        .file_name()
        .and_then(|name| name.to_str())
        .unwrap_or("download");
    let tmp_path = output.with_file_name(format!("{}.part", file_name));
    if fs::try_exists(&tmp_path).await.unwrap_or(false) {
        let _ = fs::remove_file(&tmp_path).await;
    }

    let mut file = fs::File::create(&tmp_path).await?;
    let mut downloaded = 0u64;

    let init_url = template.replace("$SEGMENT$", "0");
    let init = download_segment(&init_url, cancel).await?;
    let init_data = extract_flac_header(&init).unwrap_or(init);
    file.write_all(&init_data).await?;
    downloaded += init_data.len() as u64;
    on_progress(downloaded, None);

    for segment in 1..=n_segments {
        if cancel.is_some_and(|flag| flag.load(Ordering::Relaxed)) {
            drop(file);
            let _ = fs::remove_file(&tmp_path).await;
            anyhow::bail!(CANCELLED_ERROR);
        }

        let url = template.replace("$SEGMENT$", &segment.to_string());
        let mut data = download_segment(&url, cancel).await?;
        let frames = decrypt_and_extract_frames(&mut data, key.as_ref());
        file.write_all(&frames).await?;
        downloaded += frames.len() as u64;
        on_progress(downloaded, None);
    }

    file.flush().await?;
    drop(file);

    if fs::try_exists(output).await.unwrap_or(false) {
        let _ = fs::remove_file(output).await;
    }
    fs::rename(&tmp_path, output).await?;
    Ok(())
}

pub async fn download_artwork(url: &str, folder: &Path) -> Result<Option<PathBuf>> {
    let output = folder.join("cover.jpg");
    if fs::try_exists(&output).await.unwrap_or(false) {
        return Ok(Some(output));
    }
    download_to_file(url, &output, None, |_, _| {}).await?;
    Ok(Some(output))
}

async fn download_segment(url: &str, cancel: Option<&Arc<AtomicBool>>) -> Result<Vec<u8>> {
    let client = reqwest::Client::new();
    let mut last_error = String::from("unknown segment download error");
    for attempt in 0..3 {
        if cancel.is_some_and(|flag| flag.load(Ordering::Relaxed)) {
            anyhow::bail!(CANCELLED_ERROR);
        }
        if attempt > 0 {
            tokio::time::sleep(Duration::from_millis(500 * attempt as u64)).await;
        }

        match client.get(url).send().await {
            Ok(resp) => {
                let status = resp.status();
                if !status.is_success() {
                    last_error = format!("HTTP {status}");
                    continue;
                }
                let expected = resp.content_length();
                match resp.bytes().await {
                    Ok(bytes) => {
                        if let Some(expected) = expected {
                            if bytes.len() as u64 != expected {
                                last_error = format!(
                                    "unexpected EOF: downloaded {} of {expected} bytes",
                                    bytes.len()
                                );
                                continue;
                            }
                        }
                        return Ok(bytes.to_vec());
                    }
                    Err(err) => last_error = err.without_url().to_string(),
                }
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
            return (body.len() > 4).then_some(&body[4..]);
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

fn decrypt_and_extract_frames(data: &mut [u8], key: Option<&[u8; 16]>) -> Vec<u8> {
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
    frames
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
    }
    if meta.disc_total > 0 {
        tag.set_total_discs(meta.disc_total as u32);
    }
    if let Ok(year) = meta.year.parse::<i32>() {
        tag.set_year(year);
    }
    if let Some(genre) = &meta.genre {
        tag.set_genre(genre);
    }
    if let Some(composer) = &meta.composer {
        tag.set_text("TCOM", composer.clone());
    }
    if let Some(comment) = &meta.comment {
        tag.add_frame(Comment {
            lang: "eng".to_string(),
            description: String::new(),
            text: comment.clone(),
        });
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
    }
    if meta.disc_total > 0 {
        tag.set_vorbis("DISCTOTAL", vec![meta.disc_total.to_string()]);
    }
    if meta.year != "Unknown" {
        tag.set_vorbis("DATE", vec![meta.year.clone()]);
    }
    if let Some(genre) = &meta.genre {
        tag.set_vorbis("GENRE", vec![genre.clone()]);
    }
    if let Some(composer) = &meta.composer {
        tag.set_vorbis("COMPOSER", vec![composer.clone()]);
    }
    if let Some(comment) = &meta.comment {
        tag.set_vorbis("COMMENT", vec![comment.clone()]);
    }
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
    if cleaned.is_empty() {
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
