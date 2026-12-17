//! qobuz-backend: C-ABI library consumed by the Qt frontend.
#![allow(clippy::missing_safety_doc)]

mod api;
mod download;
mod player;
mod storage;

use std::{
    collections::{BTreeMap, HashMap, HashSet},
    ffi::{CStr, CString},
    os::raw::{c_char, c_int, c_void},
    path::Path,
    sync::{atomic::{AtomicBool, AtomicU64, Ordering}, Arc},
};

use api::{is_auth_failure, AuthEvent, Format, QobuzClient};
use download::{
    album_folder_path, build_audio_profile, build_tag_metadata, cover_art_url, download_artwork,
    download_qobuz_backup_to_file, download_to_file, file_extension, max_disc_number,
    playlist_folder_path, publish_staged, staged_download_path, tag_audio_file,
    track_output_path, track_title, validate_audio_file, year_from_date,
    DownloadSettings, TagMetadata, CANCELLED_ERROR,
};
use player::{Player, PlayerState};
use tokio::runtime::Runtime;
use tokio::sync::Mutex;

// ---------- Send-safe raw pointer wrapper ----------

#[derive(Clone, Copy)]
struct SendPtr(*mut c_void);
unsafe impl Send for SendPtr {}
unsafe impl Sync for SendPtr {}

// ---------- Event type constants ----------

pub const EV_LOGIN_OK: c_int = 0;
pub const EV_LOGIN_ERR: c_int = 1;
pub const EV_SEARCH_OK: c_int = 2;
pub const EV_SEARCH_ERR: c_int = 3;
pub const EV_ALBUM_OK: c_int = 4;
pub const EV_ALBUM_ERR: c_int = 5;
pub const EV_ARTIST_OK: c_int = 6;
pub const EV_ARTIST_ERR: c_int = 7;
pub const EV_PLAYLIST_OK: c_int = 8;
pub const EV_PLAYLIST_ERR: c_int = 9;
pub const EV_FAV_TRACKS_OK: c_int = 10;
pub const EV_FAV_ALBUMS_OK: c_int = 11;
pub const EV_FAV_ARTISTS_OK: c_int = 12;
pub const EV_PLAYLISTS_OK: c_int = 13;
pub const EV_TRACK_CHANGED: c_int = 14;
pub const EV_STATE_CHANGED: c_int = 15;
pub const EV_POSITION: c_int = 16;
pub const EV_TRACK_URL_OK: c_int = 17;
pub const EV_TRACK_URL_ERR: c_int = 18;
pub const EV_GENERIC_ERR: c_int = 19;
pub const EV_AUTH_REFRESH_OK: c_int = 40;
pub const EV_ARTIST_RELEASES_OK: c_int = 24;
pub const EV_DEEP_SHUFFLE_OK: c_int = 25;
pub const EV_MOST_POPULAR_OK: c_int = 26;
pub const EV_GENRES_OK: c_int = 27;
pub const EV_FEATURED_ALBUMS_OK: c_int = 28;
pub const EV_DYNAMIC_SUGGEST_OK: c_int = 29;
pub const EV_FEATURED_PLAYLISTS_OK: c_int = 30;
pub const EV_DISCOVER_PLAYLISTS_OK: c_int = 31;
pub const EV_PLAYLIST_SEARCH_OK: c_int = 32;
pub const EV_PLAYLIST_SUBSCRIBED: c_int = 33;
pub const EV_PLAYLIST_UNSUBSCRIBED: c_int = 34;
pub const EV_DOWNLOAD_STARTED: c_int = 35;
pub const EV_DOWNLOAD_PROGRESS: c_int = 36;
pub const EV_DOWNLOAD_FINISHED: c_int = 37;
pub const EV_DOWNLOAD_FAILED: c_int = 38;
pub const EV_DOWNLOAD_CANCELLED: c_int = 39;
pub const EV_PLAYBACK_STARTED: c_int = 41;
pub const EV_PLAYBACK_FINISHED: c_int = 42;
pub const EV_PREFETCH_READY: c_int = 43;
pub const EV_PREFETCH_FAILED: c_int = 44;
pub const EV_AUTH_EXPIRED: c_int = 45;
pub const EV_AUTH_REFRESH_FAILED: c_int = 46;
pub const EV_ARTIST_RELEASES_ERR: c_int = 47;
pub const EV_PLAYLIST_UPDATED: c_int = 48;
pub const EV_PLAYLIST_DUPLICATED: c_int = 49;
pub const EV_AWARDS_OK: c_int = 50;
pub const EV_AWARDS_ERR: c_int = 51;
pub const EV_AWARD_ALBUMS_OK: c_int = 52;
pub const EV_AWARD_ALBUMS_ERR: c_int = 53;
pub const EV_FAV_TRACKS_ERR: c_int = 54;
pub const EV_FAV_ALBUMS_ERR: c_int = 55;
pub const EV_FAV_ARTISTS_ERR: c_int = 56;
pub const EV_TRACK_LYRICS_OK: c_int = 57;
pub const EV_TRACK_LYRICS_ERR: c_int = 58;

// ---------- Callback ----------

pub type EventCallback = unsafe extern "C" fn(*mut c_void, c_int, *const c_char);

// ---------- Backend ----------

struct BackendInner {
    client: Arc<QobuzClient>,
    player: Player,
    rt: Runtime,
    cb: EventCallback,
    ud: SendPtr,
    replaygain_enabled: std::sync::Arc<std::sync::atomic::AtomicBool>,
    latest_play_request: std::sync::Arc<AtomicU64>,
    next_transfer_id: AtomicU64,
    download_cancels: Arc<Mutex<HashMap<u64, Arc<AtomicBool>>>>,
    download_plans: Arc<Mutex<BTreeMap<u64, StoredDownloadPlan>>>,
    login_lock: Arc<tokio::sync::Mutex<()>>,
    active_login_request: Arc<AtomicU64>,
    session_epoch: Arc<AtomicU64>,
}

pub struct Backend(BackendInner);

// ---------- Helpers ----------

fn call_cb(cb: EventCallback, ud: SendPtr, ev: c_int, json: &str) {
    let safe = json.replace('\0', "");
    let cstr = CString::new(safe).unwrap_or_else(|_| CString::new("{}").unwrap());
    unsafe { cb(ud.0, ev, cstr.as_ptr()) };
}

fn call_cb_leased(
    epoch: &AtomicU64,
    lease: u64,
    cb: EventCallback,
    ud: SendPtr,
    ev: c_int,
    json: &str,
) {
    if epoch.load(Ordering::Acquire) == lease {
        call_cb(cb, ud, ev, json);
    }
}

fn err_json(msg: &str) -> String {
    serde_json::json!({ "error": msg }).to_string()
}

fn auth_json(token: &str, refresh_token: &str, expires_at: u64) -> String {
    serde_json::json!({
        "token": token,
        "refresh_token": refresh_token,
        "expires_at": expires_at,
    })
    .to_string()
}

fn parse_download_settings(json: &str) -> DownloadSettings {
    serde_json::from_str::<DownloadSettings>(json)
        .unwrap_or_default()
        .normalized()
}

fn album_for_track_metadata(album: &api::models::AlbumDto) -> api::models::AlbumDto {
    let mut album = album.clone();
    album.tracks = None;
    album
}

fn track_with_album_metadata(
    track: &api::models::TrackDto,
    album: &api::models::AlbumDto,
) -> api::models::TrackDto {
    let mut track = track.clone();
    track.album = Some(album_for_track_metadata(album));
    track
}

fn has_album_metadata(track: &api::models::TrackDto) -> bool {
    let Some(album) = track.album.as_ref() else {
        return false;
    };
    album
        .title
        .as_deref()
        .is_some_and(|title| !title.trim().is_empty())
        && album
            .artist
            .as_ref()
            .and_then(|artist| artist.name.as_deref())
            .is_some_and(|artist| !artist.trim().is_empty())
}

fn album_has_rich_metadata(album: &api::models::AlbumDto) -> bool {
    album.title.as_deref().is_some_and(|title| !title.trim().is_empty())
        && album
            .artist
            .as_ref()
            .and_then(|artist| artist.name.as_deref())
            .is_some_and(|artist| !artist.trim().is_empty())
        && album
            .label
            .as_ref()
            .and_then(|label| label.name.as_deref())
            .is_some_and(|label| !label.trim().is_empty())
        && album
            .upc
            .as_deref()
            .is_some_and(|upc| !upc.trim().is_empty())
        && album
            .release_date_original
            .as_deref()
            .is_some_and(|date| !date.trim().is_empty())
}

fn has_rich_album_metadata(track: &api::models::TrackDto) -> bool {
    track
        .album
        .as_ref()
        .is_some_and(album_has_rich_metadata)
}

async fn enrich_track_album_metadata(
    client: &Arc<QobuzClient>,
    track: api::models::TrackDto,
) -> api::models::TrackDto {
    if has_rich_album_metadata(&track) {
        return track;
    }
    let Some(album_id) = track
        .album
        .as_ref()
        .and_then(|album| album.id.clone())
        .filter(|id| !id.trim().is_empty())
    else {
        return track;
    };
    match client.get_album(&album_id).await {
        Ok(album) => track_with_album_metadata(&track, &album),
        Err(_) => track,
    }
}

fn fallback_file_url(format: Format) -> api::models::TrackFileUrlDto {
    api::models::TrackFileUrlDto {
        track_id: None,
        duration: None,
        url: None,
        url_template: None,
        n_segments: None,
        format_id: Some(format.id()),
        mime_type: None,
        sampling_rate: None,
        bit_depth: None,
        key: None,
    }
}

struct StagedDownload {
    path: std::path::PathBuf,
    published: bool,
}

impl StagedDownload {
    fn new(output: &Path) -> Self {
        Self {
            path: staged_download_path(output),
            published: false,
        }
    }

    fn path(&self) -> &Path {
        &self.path
    }

    fn publish(&mut self, output: &Path) -> anyhow::Result<()> {
        publish_staged(&self.path, output)?;
        self.published = true;
        Ok(())
    }
}

impl Drop for StagedDownload {
    fn drop(&mut self) {
        if !self.published {
            let _ = std::fs::remove_file(&self.path);
        }
    }
}

#[allow(clippy::too_many_arguments)]
fn finalize_download_file(
    staged: &mut StagedDownload,
    output: &Path,
    ext: &str,
    meta: &TagMetadata,
    cover: Option<&Path>,
) -> anyhow::Result<()> {
    validate_audio_file(staged.path(), ext)?;
    tag_audio_file(staged.path(), ext, meta, cover)?;
    validate_audio_file(staged.path(), ext)?;
    staged.publish(output)
}

async fn download_audio_with_backup<F>(
    client: Arc<QobuzClient>,
    track_id: i64,
    format: Format,
    ext: &str,
    direct_url: Option<&str>,
    output: &Path,
    cancel: &Arc<AtomicBool>,
    mut on_progress: F,
) -> anyhow::Result<()>
where
    F: FnMut(u64, Option<u64>),
{
    let direct_result = match direct_url.map(str::trim).filter(|url| !url.is_empty()) {
        Some(url) => match download_to_file(url, output, Some(cancel), &mut on_progress).await {
            Ok(()) => validate_audio_file(output, ext).map_err(Into::into),
            Err(err) => Err(err),
        },
        None => Err(anyhow::anyhow!("direct download URL missing")),
    };
    match direct_result {
        Ok(()) => Ok(()),
        Err(direct_err) => {
            if is_cancelled_error(&direct_err) {
                return Err(direct_err);
            }
            let _ = tokio::fs::remove_file(output).await;
            eprintln!(
                "[download] direct download failed after retry for track {track_id}: {direct_err}; trying backup flow"
            );
            let backup = download::cancellable(
                async { client.get_track_url(track_id, format).await },
                Some(cancel),
            )
            .await??;
            download_qobuz_backup_to_file(&backup, output, Some(cancel), on_progress).await?;
            validate_audio_file(output, ext)
        }
    }
}

#[derive(Clone, Debug, serde::Serialize)]
struct FailedDownloadTrack {
    track_id: i64,
    #[serde(skip_serializing_if = "Option::is_none")]
    playlist_track_id: Option<i64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    original_index: Option<usize>,
    title: String,
    error: String,
}

#[derive(Clone)]
struct PlanTrack {
    original_index: usize,
    track: api::TrackDto,
}

#[derive(Clone)]
struct AlbumDownloadPlan {
    album_id: String,
    album: api::AlbumDto,
    tracks: Vec<PlanTrack>,
    settings: DownloadSettings,
    format: Format,
    original_total_tracks: usize,
    folder: std::path::PathBuf,
    album_title: String,
    disc_total: i32,
}

#[derive(Clone)]
struct PlaylistDownloadPlan {
    playlist_id: i64,
    name: String,
    folder: std::path::PathBuf,
    settings: DownloadSettings,
    format: Format,
    original_total_tracks: usize,
    tracks: Vec<PlanTrack>,
}

#[derive(Clone)]
struct PreparedTrackDownload {
    track: api::models::TrackDto,
    title: String,
    ext: String,
    out_path: std::path::PathBuf,
}

#[derive(Clone)]
struct TrackDownloadPlan {
    track_id: i64,
    format: Format,
    settings: DownloadSettings,
    prepared: Option<PreparedTrackDownload>,
}

#[derive(Clone)]
enum StoredDownloadPlan {
    Album(AlbumDownloadPlan),
    Playlist(PlaylistDownloadPlan),
    Track(TrackDownloadPlan),
}

#[derive(Default)]
struct PlaylistRetrySelection {
    track_ids: Vec<i64>,
    playlist_track_ids: Vec<i64>,
    original_indices: Vec<usize>,
}

#[derive(Debug)]
struct DownloadAbort {
    message: String,
    cancelled: bool,
    total_tracks: usize,
    failed_tracks: usize,
    failed_items: Vec<FailedDownloadTrack>,
    path: std::path::PathBuf,
    label: String,
}

impl std::fmt::Display for DownloadAbort {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.message)
    }
}
impl std::error::Error for DownloadAbort {}

fn emit_download_started(
    cb: EventCallback,
    ud: SendPtr,
    kind: &str,
    id: &str,
    transfer_id: u64,
    label: &str,
    total_tracks: usize,
    format_id: i32,
) {
    call_cb(
        cb,
        ud,
        EV_DOWNLOAD_STARTED,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "label": label,
            "status": "running",
            "total_tracks": total_tracks,
            "format_id": format_id,
        })
        .to_string(),
    );
}

fn emit_download_progress(
    cb: EventCallback,
    ud: SendPtr,
    kind: &str,
    id: &str,
    transfer_id: u64,
    current: usize,
    total_tracks: usize,
    track_id: i64,
    title: &str,
    downloaded: u64,
    total_bytes: Option<u64>,
    failed_tracks: usize,
) {
    call_cb(
        cb,
        ud,
        EV_DOWNLOAD_PROGRESS,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "status": "running",
            "current": current,
            "total_tracks": total_tracks,
            "track_id": track_id,
            "track_title": title,
            "downloaded_bytes": downloaded,
            "total_bytes": total_bytes,
            "failed_tracks": failed_tracks,
        })
        .to_string(),
    );
}

fn emit_download_finished(
    cb: EventCallback,
    ud: SendPtr,
    kind: &str,
    id: &str,
    transfer_id: u64,
    label: &str,
    path: &str,
    total_tracks: usize,
    failed_tracks: usize,
    failed_items: &[FailedDownloadTrack],
) {
    call_cb(
        cb,
        ud,
        EV_DOWNLOAD_FINISHED,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "label": label,
            "status": if total_tracks > 0 && failed_tracks >= total_tracks { "failed" } else { "completed" },
            "error": if total_tracks > 0 && failed_tracks >= total_tracks { "All tracks failed" } else { "" },
            "path": path,
            "current": total_tracks,
            "total_tracks": total_tracks,
            "failed_tracks": failed_tracks,
            "failed_items": failed_items,
        })
        .to_string(),
    );
}

fn emit_download_failed(cb: EventCallback, ud: SendPtr, kind: &str, id: &str, transfer_id: u64, error: &str) {
    call_cb(
        cb,
        ud,
        EV_DOWNLOAD_FAILED,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "status": "failed",
            "error": error,
        })
        .to_string(),
    );
}

fn emit_download_cancelled(cb: EventCallback, ud: SendPtr, kind: &str, id: &str, transfer_id: u64, label: &str) {
    call_cb(
        cb,
        ud,
        EV_DOWNLOAD_CANCELLED,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "status": "cancelled",
            "label": label,
        })
        .to_string(),
    );
}

fn emit_download_aborted(cb: EventCallback, ud: SendPtr, kind: &str, id: &str, transfer_id: u64, abort: &DownloadAbort) {
    let event = if abort.cancelled { EV_DOWNLOAD_CANCELLED } else { EV_DOWNLOAD_FAILED };
    let status = if abort.cancelled { "cancelled" } else { "failed" };
    call_cb(
        cb,
        ud,
        event,
        &serde_json::json!({
            "kind": kind,
            "id": id,
            "transfer_id": transfer_id,
            "status": status,
            "label": abort.label,
            "path": abort.path.to_string_lossy(),
            "error": abort.message,
            "total_tracks": abort.total_tracks,
            "failed_tracks": abort.failed_tracks,
            "failed_items": abort.failed_items,
        })
        .to_string(),
    );
}

fn spawn<F>(inner: &BackendInner, f: F)
where
    F: std::future::Future<Output = ()> + Send + 'static,
{
    inner.rt.spawn(f);
}

async fn wait_generation_changed(counter: &Arc<AtomicU64>, expected: u64) {
    while counter.load(Ordering::Acquire) == expected {
        tokio::time::sleep(std::time::Duration::from_millis(50)).await;
    }
}

fn is_cancelled_error(err: &anyhow::Error) -> bool {
    err.to_string().contains(CANCELLED_ERROR)
}

async fn prepare_cover_art(
    url: Option<String>,
    target_folder: &std::path::Path,
    temp_name: &str,
    keep_saved_copy: bool,
    cancel: Option<&Arc<AtomicBool>>,
) -> Option<std::path::PathBuf> {
    let url = url?;
    if keep_saved_copy {
        return download_artwork(&url, target_folder, cancel)
            .await
            .ok()
            .flatten();
    }

    static COVER_TEMP_COUNTER: AtomicU64 = AtomicU64::new(1);
    let sequence = COVER_TEMP_COUNTER.fetch_add(1, Ordering::Relaxed);
    let temp_path = std::env::temp_dir().join(format!(
        "qobuz-qt-{}-{}-{}",
        std::process::id(),
        sequence,
        temp_name
    ));
    if download_to_file(&url, &temp_path, cancel, |_, _| {})
        .await
        .is_ok()
    {
        Some(temp_path)
    } else {
        None
    }
}

async fn enrich_track_album_metadata_cached(
    client: &Arc<QobuzClient>,
    track: api::models::TrackDto,
    album_cache: &mut HashMap<String, api::models::AlbumDto>,
) -> api::models::TrackDto {
    if has_rich_album_metadata(&track) {
        return track;
    }
    let Some(album_id) = track
        .album
        .as_ref()
        .and_then(|album| album.id.clone())
        .filter(|id| !id.trim().is_empty())
    else {
        return track;
    };
    if let Some(album) = album_cache.get(&album_id) {
        return track_with_album_metadata(&track, album);
    }
    match client.get_album(&album_id).await {
        Ok(album) => {
            album_cache.insert(album_id, album.clone());
            track_with_album_metadata(&track, &album)
        }
        Err(_) => track,
    }
}

async fn cleanup_temporary_cover_art(path: Option<std::path::PathBuf>, keep_saved_copy: bool) {
    if keep_saved_copy {
        return;
    }
    if let Some(path) = path {
        let _ = tokio::fs::remove_file(path).await;
    }
}

// ---------- Construction / destruction ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_new(
    event_cb: EventCallback,
    userdata: *mut c_void,
) -> *mut Backend {
    let rt = match Runtime::new() {
        Ok(r) => r,
        Err(_) => return std::ptr::null_mut(),
    };
    let mut client = match QobuzClient::new() {
        Ok(c) => c,
        Err(_) => return std::ptr::null_mut(),
    };
    let auth_cb = event_cb;
    let auth_ud = SendPtr(userdata);
    client.set_auth_notifier(Arc::new(move |event| match event {
        AuthEvent::Refreshed {
            token,
            refresh_token,
            expires_at,
        } => call_cb(
            auth_cb,
            auth_ud,
            EV_AUTH_REFRESH_OK,
            &auth_json(&token, &refresh_token, expires_at),
        ),
        AuthEvent::Expired { message } => call_cb(
            auth_cb,
            auth_ud,
            EV_AUTH_EXPIRED,
            &serde_json::json!({ "error": message }).to_string(),
        ),
        AuthEvent::RefreshFailed { message } => call_cb(
            auth_cb,
            auth_ud,
            EV_AUTH_REFRESH_FAILED,
            &serde_json::json!({ "error": message }).to_string(),
        ),
    }));
    let client = Arc::new(client);
    let player = Player::new(event_cb, SendPtr(userdata));
    let latest_play_request = player.status.latest_play_request.clone();

    Box::into_raw(Box::new(Backend(BackendInner {
        client,
        player,
        rt,
        cb: event_cb,
        ud: SendPtr(userdata),
        replaygain_enabled: std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false)),
        latest_play_request,
        next_transfer_id: AtomicU64::new(1),
        download_cancels: Arc::new(Mutex::new(HashMap::new())),
        download_plans: Arc::new(Mutex::new(BTreeMap::new())),
        login_lock: Arc::new(tokio::sync::Mutex::new(())),
        active_login_request: Arc::new(AtomicU64::new(0)),
        session_epoch: Arc::new(AtomicU64::new(1)),
    })))
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_free(ptr: *mut Backend) {
    if !ptr.is_null() {
        drop(Box::from_raw(ptr));
    }
}

// ---------- Auth ----------

unsafe fn start_login(
    ptr: *mut Backend,
    email: *const c_char,
    password: *const c_char,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let email = CStr::from_ptr(email).to_string_lossy().into_owned();
    let password = CStr::from_ptr(password).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let active_login = inner.active_login_request.clone();
    let login_lock = inner.login_lock.clone();
    if request_id != 0 {
        inner.active_login_request.store(request_id, Ordering::SeqCst);
    }

    spawn(inner, async move {
        let _login_guard = login_lock.lock().await;
        let current = || request_id == 0 || active_login.load(Ordering::SeqCst) == request_id;
        let result = client.login(&email, &password).await;
        if !current() {
            // A rejected login attempt must not leave a usable session behind.
            if result.is_ok() {
                client.clear_auth_state();
            }
            return;
        }
        let (ev, json) = match result {
            Ok(resp) => {
                let (token, refresh_token, expires_at) = client.auth_state();
                let user_val = resp.user.as_ref()
                    .map(|u| serde_json::to_value(u).unwrap_or_default())
                    .unwrap_or_default();
                (
                    EV_LOGIN_OK,
                    serde_json::json!({
                        "token": token.unwrap_or_default(),
                        "refresh_token": refresh_token.unwrap_or_default(),
                        "expires_at": expires_at.unwrap_or(0),
                        "user": user_val,
                        "_request_id": request_id,
                    })
                    .to_string(),
                )
            }
            Err(e) => (
                EV_LOGIN_ERR,
                serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                })
                .to_string(),
            ),
        };
        // A cancellation can race the final callback; check again after lock.
        if !current() {
            if ev == EV_LOGIN_OK {
                client.clear_auth_state();
            }
            return;
        }
        call_cb(cb, ud, ev, &json);
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_login(
    ptr: *mut Backend,
    email: *const c_char,
    password: *const c_char,
) {
    start_login(ptr, email, password, 0);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_login_request(
    ptr: *mut Backend,
    email: *const c_char,
    password: *const c_char,
    request_id: u64,
) {
    start_login(ptr, email, password, request_id);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_cancel_login(ptr: *mut Backend) {
    (*ptr).0.active_login_request.store(0, Ordering::SeqCst);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_set_token(ptr: *mut Backend, token: *const c_char) {
    let inner = &(*ptr).0;
    let token = CStr::from_ptr(token).to_string_lossy().into_owned();
    inner.client.set_auth_token(token);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_restore_session(
    ptr: *mut Backend,
    token: *const c_char,
    refresh_token: *const c_char,
    expires_at: u64,
) {
    let inner = &(*ptr).0;
    let token = CStr::from_ptr(token).to_string_lossy().into_owned();
    let refresh_token = CStr::from_ptr(refresh_token).to_string_lossy().into_owned();
    inner.client.set_auth_state(
        (!token.is_empty()).then_some(token),
        (!refresh_token.is_empty()).then_some(refresh_token),
        (expires_at > 0).then_some(expires_at),
    );
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_logout(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    inner.active_login_request.store(0, Ordering::SeqCst);
    inner.session_epoch.fetch_add(1, Ordering::SeqCst);
    inner.client.clear_auth_state();
    // Stop in-flight account work and drop retained failures so another
    // account cannot observe or retry the previous session's downloads.
    for cancel in inner.download_cancels.blocking_lock().values() {
        cancel.store(true, Ordering::Relaxed);
    }
    inner.download_plans.blocking_lock().clear();
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_refresh_auth(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();

    spawn(inner, async move {
        // Success/failure is emitted through the AuthEvent notifier.
        let _ = client.refresh_oauth_token().await;
    });
}

// ---------- Credential storage (OS keyring) ----------

fn string_to_c_ptr(value: String) -> *mut c_char {
    let safe = value.replace('\0', "");
    CString::new(safe)
        .unwrap_or_else(|_| CString::new("").unwrap())
        .into_raw()
}

fn error_to_c_ptr(message: String) -> *mut c_char {
    if message.is_empty() {
        std::ptr::null_mut()
    } else {
        string_to_c_ptr(message)
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_store_auth(
    token: *const c_char,
    refresh_token: *const c_char,
    expires_at: u64,
) -> *mut c_char {
    let token = if token.is_null() {
        String::new()
    } else {
        CStr::from_ptr(token).to_string_lossy().into_owned()
    };
    let refresh_token = if refresh_token.is_null() {
        String::new()
    } else {
        CStr::from_ptr(refresh_token).to_string_lossy().into_owned()
    };
    match storage::store(&token, &refresh_token, expires_at) {
        Ok(()) => std::ptr::null_mut(),
        Err(err) => error_to_c_ptr(err),
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_load_auth() -> *mut c_char {
    let json = match storage::load() {
        storage::LoadAuthResult::Ok(storage::LoadedAuth::Found(stored)) => serde_json::json!({
            "status": "ok",
            "token": stored.token,
            "refresh_token": stored.refresh_token,
            "expires_at": stored.expires_at,
        }),
        storage::LoadAuthResult::Ok(storage::LoadedAuth::NotFound) => {
            serde_json::json!({ "status": "none" })
        }
        storage::LoadAuthResult::Error(err) => {
            serde_json::json!({ "status": "error", "error": err })
        }
    };
    string_to_c_ptr(json.to_string())
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_delete_auth() -> *mut c_char {
    match storage::delete() {
        Ok(()) => std::ptr::null_mut(),
        Err(err) => error_to_c_ptr(err),
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        let _ = CString::from_raw(ptr);
    }
}

// ---------- Search ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_search(
    ptr: *mut Backend,
    query: *const c_char,
    offset: u32,
    limit: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let query = CStr::from_ptr(query).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client.search(&query, offset, limit).await;
        match result {
            Ok(r) => {
                let mut v = serde_json::to_value(&r).unwrap_or_default();
                if let Some(obj) = v.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(cb, ud, EV_SEARCH_OK, &serde_json::to_string(&v).unwrap_or_default());
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                    "_kind": "search",
                });
                call_cb(cb, ud, EV_SEARCH_ERR, &payload.to_string());
            }
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_most_popular_search(
    ptr: *mut Backend,
    query: *const c_char,
    limit: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let query = CStr::from_ptr(query).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client
            .get_most_popular(&query, 0, limit)
            .await;
        match result {
            Ok(mut r) => {
                if let Some(obj) = r.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(
                    cb,
                    ud,
                    EV_MOST_POPULAR_OK,
                    &serde_json::to_string(&r).unwrap_or_default(),
                );
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                    "_kind": "most_popular",
                });
                call_cb(cb, ud, EV_SEARCH_ERR, &payload.to_string());
            }
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_dynamic_suggestions(
    ptr: *mut Backend,
    listened_track_ids_json: *const c_char,
    tracks_to_analyze_json: *const c_char,
    limit: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    let listened_str = CStr::from_ptr(listened_track_ids_json)
        .to_string_lossy()
        .into_owned();
    let analyze_str = CStr::from_ptr(tracks_to_analyze_json)
        .to_string_lossy()
        .into_owned();

    let listened: serde_json::Value = match serde_json::from_str(&listened_str) {
        Ok(v) => v,
        Err(e) => {
            call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
            return;
        }
    };

    let to_analyze: serde_json::Value = match serde_json::from_str(&analyze_str) {
        Ok(v) => v,
        Err(e) => {
            call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
            return;
        }
    };

    spawn(inner, async move {
        let result = client
            .get_dynamic_suggestions(limit, listened, to_analyze)
            .await;
        match result {
            Ok(mut r) => {
                if let Some(obj) = r.as_object_mut() {
                    obj.insert(
                        "_request_id".to_string(),
                        serde_json::Value::from(request_id),
                    );
                } else {
                    r = serde_json::json!({ "items": r, "_request_id": request_id });
                }
                call_cb(
                    cb,
                    ud,
                    EV_DYNAMIC_SUGGEST_OK,
                    &serde_json::to_string(&r).unwrap_or_default(),
                );
            }
            Err(e) => {
                call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
                let empty = serde_json::json!({
                    "items": [],
                    "_request_id": request_id,
                });
                call_cb(cb, ud, EV_DYNAMIC_SUGGEST_OK, &empty.to_string());
            }
        }
    });
}

// ---------- Lyrics ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_track_lyrics(
    ptr: *mut Backend,
    track_id: i64,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_track_lyrics(track_id).await;
        match result {
            Ok(lyrics) => {
                let out = serde_json::json!({
                    "track_id": track_id,
                    "lyrics": lyrics,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_TRACK_LYRICS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => {
                let out = serde_json::json!({
                    "track_id": track_id,
                    "error": e.to_string(),
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_TRACK_LYRICS_ERR,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
        }
    });
}

// ---------- Album ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_album(
    ptr: *mut Backend,
    album_id: *const c_char,
    background: bool,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let album_id = CStr::from_ptr(album_id).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client.get_album(&album_id).await;
        match result {
            Ok(r) => {
                let mut v = serde_json::to_value(&r).unwrap_or_default();
                if let Some(obj) = v.as_object_mut() {
                    obj.insert("_background".to_string(), serde_json::Value::Bool(background));
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(cb, ud, EV_ALBUM_OK, &serde_json::to_string(&v).unwrap_or_default());
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_background": background,
                    "_request_id": request_id,
                });
                call_cb(cb, ud, EV_ALBUM_ERR, &payload.to_string());
            }
        }
    });
}

// ---------- Artist ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_artist(
    ptr: *mut Backend,
    artist_id: i64,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client.get_artist_page(artist_id).await;
        match result {
            Ok(mut r) => {
                if let Some(obj) = r.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(cb, ud, EV_ARTIST_OK, &serde_json::to_string(&r).unwrap_or_default());
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                });
                call_cb(cb, ud, EV_ARTIST_ERR, &payload.to_string());
            }
        }
    });
}

// ---------- Artist releases ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_artist_releases(
    ptr: *mut Backend,
    artist_id: i64,
    release_type: *const c_char,
    limit: u32,
    offset: u32,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let rtype = CStr::from_ptr(release_type).to_string_lossy().into_owned();

    spawn(inner, async move {
        let result = client
            .get_artist_releases_list(artist_id, &rtype, limit, offset)
            .await;
        match result {
            Ok(r) => {
                let obj = r.as_object().cloned().unwrap_or_default();
                let items = obj
                    .get("items")
                    .and_then(|v| v.as_array())
                    .cloned()
                    .unwrap_or_default();
                let has_more = obj
                    .get("has_more")
                    .and_then(|v| v.as_bool())
                    .unwrap_or(false);
                let out = serde_json::json!({
                    "artist_id": artist_id,
                    "release_type": rtype,
                    "items": items,
                    "has_more": has_more,
                    "offset": offset
                });
                call_cb(
                    cb,
                    ud,
                    EV_ARTIST_RELEASES_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => {
                let out = serde_json::json!({
                    "artist_id": artist_id,
                    "release_type": rtype,
                    "offset": offset,
                    "error": e.to_string()
                });
                call_cb(
                    cb,
                    ud,
                    EV_ARTIST_RELEASES_ERR,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
        }
    });
}

// ---------- Deep shuffle (fetch tracks from multiple albums) ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_albums_tracks(
    ptr: *mut Backend,
    album_ids_json: *const c_char,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let ids_str = CStr::from_ptr(album_ids_json)
        .to_string_lossy()
        .into_owned();

    let album_ids: Vec<String> = match serde_json::from_str(&ids_str) {
        Ok(v) => v,
        Err(e) => {
            call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
            return;
        }
    };

    spawn(inner, async move {
        let mut all_tracks: Vec<serde_json::Value> = Vec::new();
        for id in &album_ids {
            let result = client.get_album(id).await;
            if let Ok(album) = result {
                if let Some(tracks) = album.tracks.as_ref().and_then(|t| t.items.as_ref()) {
                    for t in tracks {
                        if let Ok(mut tv) = serde_json::to_value(t) {
                            if let Some(obj) = tv.as_object_mut() {
                                if obj.get("album").is_none() || obj["album"].is_null() {
                                    obj.insert(
                                        "album".to_string(),
                                        serde_json::json!({
                                            "id": album.id,
                                            "title": album.title,
                                            "artist": album.artist,
                                            "image": album.image,
                                        }),
                                    );
                                }
                            }
                            all_tracks.push(tv);
                        }
                    }
                }
            }
        }
        let result = serde_json::json!({
            "tracks": all_tracks,
            "_request_id": request_id
        });
        call_cb(
            cb,
            ud,
            EV_DEEP_SHUFFLE_OK,
            &serde_json::to_string(&result).unwrap_or_default(),
        );
    });
}

// ---------- Playlist ----------

// ---------- Awards ----------

fn value_to_string(value: &serde_json::Value) -> Option<String> {
    match value {
        serde_json::Value::String(s) if !s.is_empty() => Some(s.clone()),
        serde_json::Value::Number(n) => Some(n.to_string()),
        _ => None,
    }
}

fn extract_search_items(body: &serde_json::Value) -> Vec<serde_json::Value> {
    if let Some(items) = body.as_array() {
        return items.clone();
    }
    for path in [
        &["items"][..],
        &["albums", "items"][..],
        &["awards", "items"][..],
        &["albums", "albums", "items"][..],
    ] {
        if let Some(items) = body.pointer(&format!("/{}", path.join("/"))).and_then(|v| v.as_array()) {
            return items.clone();
        }
    }
    for key in ["awards", "albums"] {
        if let Some(items) = body.get(key).and_then(|v| v.as_array()) {
            return items.clone();
        }
    }
    Vec::new()
}

fn extract_has_more(body: &serde_json::Value, limit: u32, offset: u32, total: Option<i64>) -> bool {
    for path in [
        &["has_more"][..],
        &["albums", "has_more"][..],
        &["awards", "has_more"][..],
    ] {
        if let Some(value) = body.pointer(&format!("/{}", path.join("/"))).and_then(|v| v.as_bool()) {
            return value;
        }
    }
    if let Some(total) = total {
        return (offset as i64) + (limit as i64) < total;
    }
    false
}

fn extract_total(body: &serde_json::Value) -> Option<i64> {
    for path in [&["total"][..], &["albums", "total"][..], &["awards", "total"][..]] {
        if let Some(total) = body.pointer(&format!("/{}", path.join("/"))).and_then(|v| v.as_i64()) {
            return Some(total);
        }
    }
    None
}

fn normalize_award(value: &serde_json::Value) -> serde_json::Value {
    let obj = value.as_object();
    let get = |key: &str| obj.and_then(|o| o.get(key));
    let id = get("id")
        .or_else(|| get("award_id"))
        .and_then(value_to_string);
    let name = get("name")
        .or_else(|| get("title"))
        .and_then(|v| v.as_str())
        .map(str::to_string);
    let slug = get("slug")
        .or_else(|| get("award_slug"))
        .and_then(|v| v.as_str())
        .map(str::to_string);
    let magazine = get("magazine");
    let publication = get("publication");
    let publication_id = magazine
        .and_then(|m| m.get("id"))
        .or_else(|| publication.and_then(|p| p.get("id")))
        .or_else(|| get("publication_id"))
        .and_then(value_to_string);
    let publication_name = magazine
        .and_then(|m| m.get("name"))
        .and_then(|v| v.as_str())
        .map(str::to_string)
        .or_else(|| {
            publication
                .and_then(|p| p.get("name"))
                .and_then(|v| v.as_str())
                .map(str::to_string)
        })
        .or_else(|| {
            get("publication_name")
                .and_then(|v| v.as_str())
                .map(str::to_string)
        })
        .or_else(|| publication.and_then(|p| p.as_str()).map(str::to_string));
    let publication_slug = magazine
        .and_then(|m| m.get("slug"))
        .and_then(|v| v.as_str())
        .map(str::to_string)
        .or_else(|| {
            publication
                .and_then(|p| p.get("slug"))
                .and_then(|v| v.as_str())
                .map(str::to_string)
        })
        .or_else(|| {
            get("publication_slug")
                .and_then(|v| v.as_str())
                .map(str::to_string)
        });
    let description = get("description")
        .or_else(|| get("catchline"))
        .and_then(|v| v.as_str())
        .map(str::to_string);
    let mut out = serde_json::json!({
        "id": id,
        "name": name,
        "slug": slug,
        "publication_id": publication_id,
        "publication_name": publication_name,
        "publication_slug": publication_slug,
        "description": description,
    });
    if let Some(image) = get("image").or_else(|| get("images")) {
        out["image"] = image.clone();
    }
    if let Some(raw) = value.as_object() {
        // Preserve a couple of fields used for display badges if present.
        if let Some(logo) = raw.get("logo") {
            out["logo"] = logo.clone();
        }
    }
    out
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_awards(
    ptr: *mut Backend,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_awards(limit, offset).await;
        match result {
            Ok(body) => {
                let raw_items = extract_search_items(&body);
                let items: Vec<serde_json::Value> =
                    raw_items.iter().map(normalize_award).collect();
                let total = extract_total(&body);
                let has_more = extract_has_more(&body, limit, offset, total);
                let out = serde_json::json!({
                    "items": items,
                    "has_more": has_more,
                    "total": total,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_AWARDS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(
                cb,
                ud,
                EV_AWARDS_ERR,
                &serde_json::json!({
                    "error": e.to_string(),
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                })
                .to_string(),
            ),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_award_albums(
    ptr: *mut Backend,
    award_id: *const c_char,
    genre_ids: *const c_char,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let award_id = CStr::from_ptr(award_id).to_string_lossy().into_owned();
    let genre_ids = CStr::from_ptr(genre_ids).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client
            .get_award_albums(&award_id, &genre_ids, limit, offset)
            .await;
        match result {
            Ok(body) => {
                let raw_items = extract_search_items(&body);
                let total = extract_total(&body);
                let has_more = extract_has_more(&body, limit, offset, total);
                let mut out = serde_json::json!({
                    "items": raw_items,
                    "has_more": has_more,
                    "award_id": award_id,
                    "genre_ids": genre_ids,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                if let Some(total) = total {
                    out["total"] = serde_json::json!(total);
                }
                call_cb(
                    cb,
                    ud,
                    EV_AWARD_ALBUMS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "award_id": award_id,
                    "genre_ids": genre_ids,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(cb, ud, EV_AWARD_ALBUMS_ERR, &payload.to_string());
            }
        }
    });
}

// ---------- Browse (genres / featured) ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_genres(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client.get_genres().await;
        match result {
            Ok(r) => {
                let items = r["genres"]["items"].clone();
                let total = r["genres"]["total"].as_i64().unwrap_or(0);
                let out = serde_json::json!({"items": items, "total": total});
                call_cb(
                    cb,
                    ud,
                    EV_GENRES_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_featured_albums(
    ptr: *mut Backend,
    genre_ids: *const c_char,
    kind: *const c_char,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let genre_ids_str = CStr::from_ptr(genre_ids).to_string_lossy().into_owned();
    let kind_str = CStr::from_ptr(kind).to_string_lossy().into_owned();

    spawn(inner, async move {
        let result = client
            .get_featured_albums(&genre_ids_str, &kind_str, limit, offset)
            .await;
        match result {
            Ok(r) => {
                let items = r["albums"]["items"].clone();
                let total = r["albums"]["total"].as_i64().unwrap_or(0);
                let out = serde_json::json!({
                    "items": items,
                    "total": total,
                    "type": kind_str,
                    "genre_ids": genre_ids_str,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_FEATURED_ALBUMS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_featured_playlists(
    ptr: *mut Backend,
    genre_ids: *const c_char,
    kind: *const c_char,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let kind_str = CStr::from_ptr(kind).to_string_lossy().into_owned();
    let genre_ids_str = CStr::from_ptr(genre_ids).to_string_lossy().into_owned();

    spawn(inner, async move {
        let result = client
            .get_featured_playlists(&genre_ids_str, &kind_str, limit, offset)
            .await;
        match result {
            Ok(r) => {
                let items = r["playlists"]["items"].clone();
                let total = r["playlists"]["total"].as_i64().unwrap_or(0);
                let out = serde_json::json!({
                    "items": items,
                    "total": total,
                    "type": kind_str,
                    "genre_ids": genre_ids_str,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_FEATURED_PLAYLISTS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_discover_playlists(
    ptr: *mut Backend,
    genre_ids: *const c_char,
    tags: *const c_char,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let genre_ids_str = CStr::from_ptr(genre_ids).to_string_lossy().into_owned();
    let tags_str = CStr::from_ptr(tags).to_string_lossy().into_owned();

    spawn(inner, async move {
        let result = client
            .discover_playlists(&genre_ids_str, &tags_str, limit, offset)
            .await;
        match result {
            Ok(r) => {
                let items = r["items"].clone();
                let total = r["total"].as_i64().unwrap_or(0);
                let out = serde_json::json!({
                    "items": items,
                    "total": total,
                    "genre_ids": genre_ids_str,
                    "tags": tags_str,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_DISCOVER_PLAYLISTS_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_search_playlists(
    ptr: *mut Backend,
    query: *const c_char,
    limit: u32,
    offset: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let query_str = CStr::from_ptr(query).to_string_lossy().into_owned();

    spawn(inner, async move {
        let result = client
            .search_playlists(&query_str, limit, offset)
            .await;
        match result {
            Ok(r) => {
                let items = r["playlists"]["items"].clone();
                let total = r["playlists"]["total"].as_i64().unwrap_or(0);
                let out = serde_json::json!({
                    "items": items,
                    "total": total,
                    "query": query_str,
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                });
                call_cb(
                    cb,
                    ud,
                    EV_PLAYLIST_SEARCH_OK,
                    &serde_json::to_string(&out).unwrap_or_default(),
                );
            }
            Err(e) => call_cb(cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

// ---------- Playlist ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    offset: u32,
    limit: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;

    spawn(inner, async move {
        let result = client
            .get_playlist(playlist_id, offset, limit)
            .await;
        match result {
            Ok(r) => {
                let mut v = serde_json::to_value(&r).unwrap_or_default();
                if let Some(obj) = v.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(cb, ud, EV_PLAYLIST_OK, &serde_json::to_string(&v).unwrap_or_default());
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                    "playlist_id": playlist_id,
                    "offset": offset,
                });
                call_cb(cb, ud, EV_PLAYLIST_ERR, &payload.to_string());
            }
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_playlist_all(
    ptr: *mut Backend,
    playlist_id: i64,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_playlist_all(playlist_id).await;
        match result {
            Ok(r) => {
                let mut v = serde_json::to_value(&r).unwrap_or_default();
                if let serde_json::Value::Object(ref mut obj) = v {
                    obj.insert("full_load".to_string(), serde_json::Value::Bool(true));
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb(cb, ud, EV_PLAYLIST_OK, &serde_json::to_string(&v).unwrap_or_default());
            }
            Err(e) => {
                let payload = serde_json::json!({
                    "error": e.to_string(),
                    "_request_id": request_id,
                    "playlist_id": playlist_id,
                    "offset": 0,
                    "full_load": true,
                });
                call_cb(cb, ud, EV_PLAYLIST_ERR, &payload.to_string());
            }
        }
    });
}

// ---------- Favorites ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_fav_tracks(ptr: *mut Backend, offset: u32, limit: u32, request_id: u64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_fav_tracks(offset, limit).await;
        match result {
            Ok((r, all_ids)) => {
                let mut value = serde_json::to_value(&r).unwrap_or_default();
                if let Some(obj) = value.as_object_mut() {
                    obj.insert(
                        "favorite_ids".to_string(),
                        serde_json::json!(all_ids),
                    );
                }
                if let Some(obj) = value.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb_leased(&epoch, lease, cb, ud, EV_FAV_TRACKS_OK, &serde_json::to_string(&value).unwrap_or_default());
            }
            Err(e) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_FAV_TRACKS_ERR,
                &serde_json::json!({
                    "error": e.to_string(),
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                })
                .to_string(),
            ),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_fav_albums(ptr: *mut Backend, offset: u32, limit: u32, request_id: u64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_fav_albums(offset, limit).await;
        match result {
            Ok(r) => {
                let mut value = serde_json::to_value(&r).unwrap_or_default();
                if let Ok(ids) = client.get_favorite_ids().await {
                    if let Some(obj) = value.as_object_mut() {
                        obj.insert(
                            "favorite_ids".to_string(),
                            serde_json::json!(ids.albums),
                        );
                    }
                }
                if let Some(obj) = value.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb_leased(&epoch, lease, cb, ud, EV_FAV_ALBUMS_OK, &serde_json::to_string(&value).unwrap_or_default());
            }
            Err(e) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_FAV_ALBUMS_ERR,
                &serde_json::json!({
                    "error": e.to_string(),
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                })
                .to_string(),
            ),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_fav_artists(ptr: *mut Backend, offset: u32, limit: u32, request_id: u64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_fav_artists(offset, limit).await;
        match result {
            Ok(r) => {
                let mut value = serde_json::to_value(&r).unwrap_or_default();
                if let Ok(ids) = client.get_favorite_ids().await {
                    if let Some(obj) = value.as_object_mut() {
                        obj.insert(
                            "favorite_ids".to_string(),
                            serde_json::json!(ids.artists),
                        );
                    }
                }
                if let Some(obj) = value.as_object_mut() {
                    obj.insert("_request_id".to_string(), serde_json::Value::from(request_id));
                }
                call_cb_leased(&epoch, lease, cb, ud, EV_FAV_ARTISTS_OK, &serde_json::to_string(&value).unwrap_or_default());
            }
            Err(e) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_FAV_ARTISTS_ERR,
                &serde_json::json!({
                    "error": e.to_string(),
                    "offset": offset,
                    "limit": limit,
                    "_request_id": request_id,
                })
                .to_string(),
            ),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_user_playlists(
    ptr: *mut Backend,
    offset: u32,
    limit: u32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_user_playlists(offset, limit).await;
        let (ev, json) = match result {
            Ok(r) => {
                let items = r
                    .playlists
                    .as_ref()
                    .and_then(|p| p.items.as_ref())
                    .cloned()
                    .unwrap_or_default();
                let total = r.playlists.as_ref().and_then(|p| p.total).unwrap_or(0);
                (
                    EV_PLAYLISTS_OK,
                    serde_json::json!({
                        "items": items,
                        "total": total,
                        "_request_id": request_id,
                    })
                    .to_string(),
                )
            }
            Err(e) => (EV_GENERIC_ERR, err_json(&e.to_string())),
        };
        call_cb_leased(&epoch, lease, cb, ud, ev, &json);
    });
}

// ---------- Playback ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_play_track(
    ptr: *mut Backend,
    track_id: i64,
    format_id: i32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let format = Format::from_id(format_id);
    let cmd_tx = inner.player.cmd_tx.clone();
    let rg_enabled = inner.replaygain_enabled.clone();
    let latest_play = inner.latest_play_request.clone();
    let prefetch_generation = inner.player.status.prefetch_generation.clone();

    latest_play.store(request_id, std::sync::atomic::Ordering::SeqCst);
    // A manual play supersedes any queued gapless transition.
    prefetch_generation.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
    inner.player.cancel_prefetched();

    spawn(inner, async move {
        let fail = |message: String| {
            if latest_play.load(std::sync::atomic::Ordering::SeqCst) == request_id {
                call_cb(
                    cb,
                    ud,
                    EV_PLAYBACK_FINISHED,
                    &serde_json::json!({
                        "request_id": request_id,
                        "track_id": track_id,
                        "reason": "error",
                        "error": message,
                    })
                    .to_string(),
                );
            }
        };

        if latest_play.load(std::sync::atomic::Ordering::SeqCst) != request_id {
            return;
        }
        let track = tokio::select! {
            biased;
            _ = wait_generation_changed(&latest_play, request_id) => return,
            result = client.get_track(track_id) => match result {
                Ok(t) => t,
                Err(e) => {
                    fail(e.to_string());
                    return;
                }
            },
        };
        if latest_play.load(std::sync::atomic::Ordering::SeqCst) != request_id {
            return;
        }
        let url_dto = tokio::select! {
            biased;
            _ = wait_generation_changed(&latest_play, request_id) => return,
            result = client.get_track_url(track_id, format) => match result {
                Ok(u) => u,
                Err(e) => {
                    fail(e.to_string());
                    return;
                }
            },
        };
        if latest_play.load(std::sync::atomic::Ordering::SeqCst) != request_id {
            return;
        }
        let encryption_key = url_dto.key.clone();
        let stream_quality = player::StreamQuality {
            format_id: url_dto.format_id.or(Some(format.id())),
            mime_type: url_dto.mime_type.clone(),
            sampling_rate: url_dto.sampling_rate,
            bit_depth: url_dto.bit_depth,
        };

        let (url, n_segments) =
            if let (Some(tmpl), Some(n)) = (url_dto.url_template, url_dto.n_segments) {
                (tmpl, n)
            } else if let Some(u) = url_dto.url {
                (u, 0u32)
            } else {
                fail("no stream URL".to_string());
                return;
            };

        let replaygain_db = if rg_enabled.load(std::sync::atomic::Ordering::Relaxed) {
            track
                .audio_info
                .as_ref()
                .and_then(|ai| ai.replaygain_track_gain)
        } else {
            None
        };

        let _ = cmd_tx.send(player::PlayerCommand::Play(player::TrackInfo {
            request_id,
            manual_play: true,
            prefetch_generation: 0,
            track,
            url,
            n_segments,
            encryption_key,
            replaygain_db,
            prefetch_data: None,
            stream_quality,
        }));
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_cancel_playback_request(
    ptr: *mut Backend,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let _ = inner.latest_play_request.compare_exchange(
        request_id,
        0,
        std::sync::atomic::Ordering::SeqCst,
        std::sync::atomic::Ordering::SeqCst,
    );
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_pause(ptr: *mut Backend) {
    // Confirmation is emitted by the decoder once the audio output is paused.
    (*ptr).0.player.pause();
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_resume(ptr: *mut Backend) {
    (*ptr).0.player.resume();
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_stop(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    inner.latest_play_request.store(0, Ordering::SeqCst);
    inner
        .player
        .status
        .prefetch_generation
        .fetch_add(1, std::sync::atomic::Ordering::SeqCst);
    inner
        .player
        .status
        .seek_requested
        .store(false, std::sync::atomic::Ordering::SeqCst);
    inner
        .player
        .status
        .active_request_id
        .store(0, std::sync::atomic::Ordering::Release);
    inner.player.cancel_prefetched();
    inner.player.stop();
    call_cb(inner.cb, inner.ud, EV_STATE_CHANGED, r#"{"state":"idle"}"#);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_set_volume(ptr: *mut Backend, volume: u8) {
    (*ptr).0.player.set_volume(volume);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_seek(ptr: *mut Backend, position_secs: u64) {
    (*ptr).0.player.seek(position_secs);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_seek_ms(ptr: *mut Backend, position_ms: u64) {
    (*ptr).0.player.seek_ms(position_ms);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_position(ptr: *const Backend) -> u64 {
    (*ptr).0.player.status.get_position()
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_position_ms(ptr: *const Backend) -> u64 {
    (*ptr).0.player.status.get_position_ms()
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_duration(ptr: *const Backend) -> u64 {
    (*ptr).0.player.status.get_duration()
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_volume(ptr: *const Backend) -> u8 {
    (*ptr).0.player.status.get_volume()
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_state(ptr: *const Backend) -> c_int {
    match (*ptr).0.player.status.get_state() {
        PlayerState::Playing => 1,
        PlayerState::Paused => 2,
        _ => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_take_track_finished(ptr: *mut Backend) -> c_int {
    let finished = (*ptr)
        .0
        .player
        .status
        .track_finished
        .swap(false, std::sync::atomic::Ordering::SeqCst);
    if finished {
        1
    } else {
        0
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_take_track_transitioned(ptr: *mut Backend) -> c_int {
    let transitioned = (*ptr)
        .0
        .player
        .status
        .track_transitioned
        .swap(false, std::sync::atomic::Ordering::SeqCst);

    if transitioned {
        1
    } else {
        0
    }
}

// ---------- ReplayGain / Gapless ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_set_replaygain(ptr: *mut Backend, enabled: bool) {
    (*ptr)
        .0
        .replaygain_enabled
        .store(enabled, std::sync::atomic::Ordering::Relaxed);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_set_gapless(ptr: *mut Backend, enabled: bool) {
    (*ptr)
        .0
        .player
        .status
        .gapless
        .store(enabled, std::sync::atomic::Ordering::Relaxed);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_cancel_prefetch(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    inner
        .player
        .status
        .prefetch_generation
        .fetch_add(1, std::sync::atomic::Ordering::SeqCst);
    inner.player.cancel_prefetched();
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_prefetch_track(
    ptr: *mut Backend,
    track_id: i64,
    format_id: i32,
    request_id: u64,
) {
    let inner = &(*ptr).0;
    let client = inner.client.clone();
    let format = Format::from_id(format_id);
    let cmd_tx = inner.player.cmd_tx.clone();
    let rg_enabled = inner.replaygain_enabled.clone();
    let prefetch_generation = inner.player.status.prefetch_generation.clone();
    let generation = prefetch_generation.fetch_add(1, std::sync::atomic::Ordering::SeqCst) + 1;
    inner.player.cancel_prefetched();

    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let fail = |message: &str| {
            if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) == generation {
                call_cb(
                    cb,
                    ud,
                    EV_PREFETCH_FAILED,
                    &serde_json::json!({
                        "request_id": request_id,
                        "track_id": track_id,
                        "error": message,
                    })
                    .to_string(),
                );
            }
        };

        if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) != generation {
            return;
        }
        let track = tokio::select! {
            biased;
            _ = wait_generation_changed(&prefetch_generation, generation) => return,
            result = client.get_track(track_id) => match result {
                Ok(t) => t,
                Err(e) => {
                    fail(&e.to_string());
                    return;
                }
            },
        };
        if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) != generation {
            return;
        }
        let url_dto = tokio::select! {
            biased;
            _ = wait_generation_changed(&prefetch_generation, generation) => return,
            result = client.get_track_url(track_id, format) => match result {
                Ok(u) => u,
                Err(e) => {
                    fail(&e.to_string());
                    return;
                }
            },
        };
        if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) != generation {
            return;
        }
        let encryption_key = url_dto.key.clone();
        let stream_quality = player::StreamQuality {
            format_id: url_dto.format_id.or(Some(format.id())),
            mime_type: url_dto.mime_type.clone(),
            sampling_rate: url_dto.sampling_rate,
            bit_depth: url_dto.bit_depth,
        };
        let (url, n_segments) =
            if let (Some(tmpl), Some(n)) = (url_dto.url_template, url_dto.n_segments) {
                (tmpl, n)
            } else if let Some(u) = url_dto.url {
                (u, 0u32)
            } else {
                fail("no stream URL");
                return;
            };

        let prefetch_data = if n_segments > 0 {
            Some(player::decoder::start_prefetch(
                url.clone(),
                n_segments,
                encryption_key.as_deref(),
                1,
            ))
        } else {
            None
        };
        if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) != generation {
            if let Some(pd) = prefetch_data.as_ref() {
                pd.cancel.store(true, std::sync::atomic::Ordering::Release);
            }
            return;
        }

        let replaygain_db = if rg_enabled.load(std::sync::atomic::Ordering::Relaxed) {
            track
                .audio_info
                .as_ref()
                .and_then(|ai| ai.replaygain_track_gain)
        } else {
            None
        };

        let _ = cmd_tx.send(player::PlayerCommand::QueueNext(player::TrackInfo {
            request_id,
            manual_play: false,
            prefetch_generation: generation,
            track,
            url,
            n_segments,
            encryption_key,
            replaygain_db,
            prefetch_data,
            stream_quality,
        }));
        if prefetch_generation.load(std::sync::atomic::Ordering::SeqCst) != generation {
            let _ = cmd_tx.send(player::PlayerCommand::CancelPrefetched);
            return;
        }
        call_cb(
            cb,
            ud,
            EV_PREFETCH_READY,
            &serde_json::json!({
                "request_id": request_id,
                "track_id": track_id,
            })
            .to_string(),
        );
    });
}

// ---------- Favorites modification ----------

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_add_fav_track(ptr: *mut Backend, track_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.add_fav_track(track_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_remove_fav_track(ptr: *mut Backend, track_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.remove_fav_track(track_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_add_fav_album(ptr: *mut Backend, album_id: *const c_char) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let album_id = CStr::from_ptr(album_id).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.add_fav_album(&album_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_remove_fav_album(
    ptr: *mut Backend,
    album_id: *const c_char,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let album_id = CStr::from_ptr(album_id).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.remove_fav_album(&album_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_add_fav_artist(ptr: *mut Backend, artist_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.add_fav_artist(artist_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_remove_fav_artist(ptr: *mut Backend, artist_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client.remove_fav_artist(artist_id).await {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

// ---------- User ----------

pub const EV_USER_OK: c_int = 23;

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_get_user(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result = client.get_user().await;
        let (ev, json) = match result {
            Ok(r) => (EV_USER_OK, serde_json::to_string(&r).unwrap_or_default()),
            Err(e) => (EV_GENERIC_ERR, err_json(&e.to_string())),
        };
        call_cb_leased(&epoch, lease, cb, ud, ev, &json);
    });
}

// ---------- Playlist management ----------

pub const EV_PLAYLIST_CREATED: c_int = 20;
pub const EV_PLAYLIST_DELETED: c_int = 21;
pub const EV_PLAYLIST_TRACK_ADDED: c_int = 22;

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_create_playlist(ptr: *mut Backend, name: *const c_char) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let name = CStr::from_ptr(name).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client.create_playlist(&name).await {
            Ok(p) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_CREATED,
                &serde_json::to_string(&p).unwrap_or_default(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_rename_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    name: *const c_char,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let name = CStr::from_ptr(name).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client.update_playlist(playlist_id, &name).await {
            Ok(()) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_UPDATED,
                &serde_json::json!({"playlist_id": playlist_id, "name": name}).to_string(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_duplicate_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    new_name: *const c_char,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let new_name = CStr::from_ptr(new_name).to_string_lossy().into_owned();
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        let result: anyhow::Result<api::models::PlaylistDto> = async {
            let source = client.get_playlist_all(playlist_id).await?;
            let track_ids: Vec<i64> = source
                .tracks
                .and_then(|t| t.items)
                .unwrap_or_default()
                .into_iter()
                .map(|t| t.id)
                .collect();
            let created = client.create_playlist(&new_name).await?;
            let new_id = created
                .id
                .ok_or_else(|| anyhow::anyhow!("created playlist has no id"))?;
            for chunk in track_ids.chunks(50) {
                // Release the client lock before attempting cleanup on failure;
                // a guard created in an `if let` scrutinee lives through the body.
                let add_result = client
                    .add_tracks_to_playlist(new_id, chunk, false)
                    .await;
                if let Err(e) = add_result {
                    let _ = client.delete_playlist(new_id).await;
                    return Err(e);
                }
            }
            Ok(created)
        }
        .await;
        match result {
            Ok(p) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_DUPLICATED,
                &serde_json::to_string(&p).unwrap_or_default(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_delete_playlist(ptr: *mut Backend, playlist_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client.delete_playlist(playlist_id).await {
            Ok(()) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_DELETED,
                &serde_json::json!({"playlist_id": playlist_id}).to_string(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_add_track_to_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    track_id: i64,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client
            .add_track_to_playlist(playlist_id, track_id)
            .await
        {
            Ok(()) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_TRACK_ADDED,
                &serde_json::json!({"playlist_id": playlist_id}).to_string(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_delete_track_from_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    playlist_track_id: i64,
) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        if let Err(e) = client
            .delete_track_from_playlist(playlist_id, playlist_track_id)
            .await
        {
            call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_subscribe_playlist(ptr: *mut Backend, playlist_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client.subscribe_playlist(playlist_id).await {
            Ok(()) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_SUBSCRIBED,
                &serde_json::json!({"playlist_id": playlist_id}).to_string(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_unsubscribe_playlist(ptr: *mut Backend, playlist_id: i64) {
    let inner = &(*ptr).0;
    let epoch = inner.session_epoch.clone();
    let lease = epoch.load(Ordering::SeqCst);
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    spawn(inner, async move {
        match client.unsubscribe_playlist(playlist_id).await {
            Ok(()) => call_cb_leased(&epoch, lease,
                cb,
                ud,
                EV_PLAYLIST_UNSUBSCRIBED,
                &serde_json::json!({"playlist_id": playlist_id}).to_string(),
            ),
            Err(e) => call_cb_leased(&epoch, lease, cb, ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        }
    });
}

// ---------- Downloads ----------

fn start_track_download(
    inner: &BackendInner,
    track_id: i64,
    format: Format,
    settings: DownloadSettings,
    use_saved_plan: bool,
    source_transfer_id: u64,
) {
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let transfer_id = inner.next_transfer_id.fetch_add(1, Ordering::Relaxed);
    let cancel = Arc::new(AtomicBool::new(false));
    inner.download_cancels.blocking_lock().insert(transfer_id, cancel.clone());
    let download_cancels = inner.download_cancels.clone();
    let plans = inner.download_plans.clone();
    let id_string = track_id.to_string();
    emit_download_started(inner.cb, inner.ud, "track", &id_string, transfer_id, &id_string, 1, format.id());

    spawn(inner, async move {
        let mut plan = if use_saved_plan && source_transfer_id != 0 {
            let found = {
                let guard = plans.lock().await;
                find_saved_track_plan(&guard, source_transfer_id, track_id)
            };
            match found {
                Some(plan) => plan,
                None => {
                    download_cancels.lock().await.remove(&transfer_id);
                    emit_download_failed(
                        cb,
                        ud,
                        "track",
                        &track_id.to_string(),
                        transfer_id,
                        "retry snapshot is no longer available",
                    );
                    return;
                }
            }
        } else {
            TrackDownloadPlan {
                track_id,
                format,
                settings,
                prepared: None,
            }
        };

        let result = async {
            let (prepared, download) = if let Some(prepared) = plan.prepared.clone() {
                let download = download::cancellable(
                    client.get_track_download_url(track_id, plan.format),
                    Some(&cancel),
                )
                .await?
                .unwrap_or_else(|err| {
                    eprintln!(
                        "[download] direct URL lookup failed for track {track_id}: {err}; trying backup flow"
                    );
                    fallback_file_url(plan.format)
                });
                (prepared, download)
            } else {
                let track = download::cancellable(
                    client.get_track(track_id),
                    Some(&cancel),
                )
                .await??;
                let track = download::cancellable(
                    enrich_track_album_metadata(&client, track),
                    Some(&cancel),
                )
                .await?;
                let download = download::cancellable(
                    client.get_track_download_url(track_id, plan.format),
                    Some(&cancel),
                )
                .await?
                .unwrap_or_else(|err| {
                    eprintln!(
                        "[download] direct URL lookup failed for track {track_id}: {err}; trying backup flow"
                    );
                    fallback_file_url(plan.format)
                });
                let ext = file_extension(&download, plan.format);
                let audio = build_audio_profile(&download, track.album.as_ref(), plan.format);
                let title = track_title(&track);
                let out_path = track_output_path(
                    &plan.settings,
                    "qobuz",
                    &track,
                    &title,
                    &ext,
                    None,
                    0,
                    None,
                    Some(&audio),
                );
                let prepared = PreparedTrackDownload {
                    track,
                    title,
                    ext,
                    out_path,
                };
                plan.prepared = Some(prepared.clone());
                (prepared, download)
            };

            let settings = plan.settings.clone();
            let format = plan.format;
            let track = prepared.track.clone();
            let title = prepared.title.clone();
            let ext = prepared.ext.clone();
            let out_path = prepared.out_path.clone();
            let mut staged = StagedDownload::new(&out_path);
            emit_download_started(
                cb,
                ud,
                "track",
                &track_id.to_string(),
                transfer_id,
                &title,
                1,
                format.id(),
            );

            let art_folder = out_path
                .parent()
                .unwrap_or_else(|| std::path::Path::new(&settings.folder));
            let cover_path = if settings.save_artwork || settings.embed_artwork {
                prepare_cover_art(
                    cover_art_url(track.album.as_ref()),
                    art_folder,
                    &format!("qobuz-qt-track-cover-{track_id}.jpg"),
                    settings.save_artwork,
                    Some(&cancel),
                )
                .await
            } else {
                None
            };

            let outcome = async {
                download_audio_with_backup(
                    client.clone(),
                    track_id,
                    format,
                    &ext,
                    download.url.as_deref(),
                    staged.path(),
                    &cancel,
                    |downloaded, total| {
                        emit_download_progress(
                            cb,
                            ud,
                            "track",
                            &track_id.to_string(),
                            transfer_id,
                            1,
                            1,
                            track_id,
                            &title,
                            downloaded,
                            total,
                            0,
                        );
                    },
                )
                .await?;

                let disc_total = track
                    .album
                    .as_ref()
                    .and_then(|album| album.media_count)
                    .filter(|count| *count > 0)
                    .unwrap_or(1);
                let track_total = track
                    .album
                    .as_ref()
                    .and_then(|album| album.tracks_count)
                    .filter(|count| *count > 0)
                    .unwrap_or(1);
                let lyrics = if settings.fetch_lyrics {
                    let fetched = download::cancellable(
                        client.get_track_lyrics(track_id),
                        Some(&cancel),
                    )
                    .await?;
                    fetched.ok().flatten()
                } else {
                    None
                };
                let tag_meta = build_tag_metadata(
                    &settings,
                    &track,
                    &title,
                    disc_total,
                    track_total,
                    None,
                    None,
                    lyrics.as_deref(),
                );
                finalize_download_file(
                    &mut staged,
                    &out_path,
                    &ext,
                    &tag_meta,
                    if settings.embed_artwork { cover_path.as_deref() } else { None },
                )?;
                Ok::<_, anyhow::Error>((out_path, title))
            }
            .await;
            cleanup_temporary_cover_art(cover_path, settings.save_artwork).await;
            outcome
        }
        .await;

        if result.is_err() {
            store_retry_plan(&plans, transfer_id, StoredDownloadPlan::Track(plan)).await;
        }
        download_cancels.lock().await.remove(&transfer_id);

        match result {
            Ok((path, label)) => emit_download_finished(
                cb,
                ud,
                "track",
                &track_id.to_string(),
                transfer_id,
                &label,
                &path.to_string_lossy(),
                1,
                0,
                &[],
            ),
            Err(e) if is_cancelled_error(&e) => emit_download_cancelled(cb, ud, "track", &track_id.to_string(), transfer_id, "Track"),
            Err(e) => emit_download_failed(cb, ud, "track", &track_id.to_string(), transfer_id, &e.to_string()),
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_download_track(
    ptr: *mut Backend,
    track_id: i64,
    format_id: i32,
    settings_json: *const c_char,
) {
    let inner = &(*ptr).0;
    let format = Format::from_id(format_id);
    let settings = parse_download_settings(&CStr::from_ptr(settings_json).to_string_lossy());
    start_track_download(inner, track_id, format, settings, false, 0);
}

fn select_album_indices(plan: &AlbumDownloadPlan, only_track_ids: Option<&Vec<i64>>) -> Vec<usize> {
    match only_track_ids {
        None => (0..plan.tracks.len()).collect(),
        Some(ids) => plan
            .tracks
            .iter()
            .enumerate()
            .filter(|(_, entry)| ids.contains(&entry.track.id))
            .map(|(index, _)| index)
            .collect(),
    }
}

fn select_playlist_indices(
    plan: &PlaylistDownloadPlan,
    selection: Option<&PlaylistRetrySelection>,
) -> Vec<usize> {
    match selection {
        None => (0..plan.tracks.len()).collect(),
        Some(sel) => plan
            .tracks
            .iter()
            .enumerate()
            .filter(|(_, entry)| {
                if !sel.original_indices.is_empty() {
                    sel.original_indices.contains(&entry.original_index)
                } else if !sel.playlist_track_ids.is_empty() {
                    entry
                        .track
                        .playlist_track_id
                        .is_some_and(|id| sel.playlist_track_ids.contains(&id))
                } else {
                    sel.track_ids.contains(&entry.track.id)
                }
            })
            .map(|(index, _)| index)
            .collect(),
    }
}

fn select_playlist_plan_indices(
    plan: &PlaylistDownloadPlan,
    selection: Option<&PlaylistRetrySelection>,
    use_saved_plan: bool,
) -> Vec<usize> {
    if use_saved_plan {
        // Saved retry plans already contain only the failed occurrences, so
        // retry every entry even if some failures lack playlist occurrence IDs.
        (0..plan.tracks.len()).collect()
    } else {
        select_playlist_indices(plan, selection)
    }
}

fn trim_stored_plan(
    plan: &StoredDownloadPlan,
    failures: &[FailedDownloadTrack],
) -> Option<StoredDownloadPlan> {
    if failures.is_empty() {
        return None;
    }
    let failed_indices: HashSet<usize> = failures
        .iter()
        .filter_map(|failure| failure.original_index)
        .collect();
    let failed_track_ids: HashSet<i64> = failures
        .iter()
        .map(|failure| failure.track_id)
        .collect();
    let keep = |entry: &PlanTrack| {
        if !failed_indices.is_empty() {
            failed_indices.contains(&entry.original_index)
        } else {
            failed_track_ids.contains(&entry.track.id)
        }
    };
    match plan {
        StoredDownloadPlan::Album(plan) => {
            let mut trimmed = plan.clone();
            trimmed.tracks = plan
                .tracks
                .iter()
                .filter(|entry| keep(entry))
                .cloned()
                .collect();
            (!trimmed.tracks.is_empty()).then_some(StoredDownloadPlan::Album(trimmed))
        }
        StoredDownloadPlan::Playlist(plan) => {
            let mut trimmed = plan.clone();
            trimmed.tracks = plan
                .tracks
                .iter()
                .filter(|entry| keep(entry))
                .cloned()
                .collect();
            (!trimmed.tracks.is_empty()).then_some(StoredDownloadPlan::Playlist(trimmed))
        }
        StoredDownloadPlan::Track(plan) => Some(StoredDownloadPlan::Track(plan.clone())),
    }
}

async fn store_retry_plan(
    plans: &Arc<Mutex<BTreeMap<u64, StoredDownloadPlan>>>,
    transfer_id: u64,
    snapshot: StoredDownloadPlan,
) {
    const MAX_RETAINED_RETRY_PLANS: usize = 32;
    let mut guard = plans.lock().await;
    guard.insert(transfer_id, snapshot);
    while guard.len() > MAX_RETAINED_RETRY_PLANS {
        guard.pop_first();
    }
}

fn find_saved_album_plan(
    plans: &BTreeMap<u64, StoredDownloadPlan>,
    source_transfer_id: u64,
    album_id: &str,
) -> Option<AlbumDownloadPlan> {
    if source_transfer_id != 0 {
        return match plans.get(&source_transfer_id) {
            Some(StoredDownloadPlan::Album(plan)) if plan.album_id == album_id => {
                Some(plan.clone())
            }
            _ => None,
        };
    }
    plans.values().rev().find_map(|plan| match plan {
        StoredDownloadPlan::Album(plan) if plan.album_id == album_id => Some(plan.clone()),
        _ => None,
    })
}

fn find_saved_playlist_plan(
    plans: &BTreeMap<u64, StoredDownloadPlan>,
    source_transfer_id: u64,
    playlist_id: i64,
) -> Option<PlaylistDownloadPlan> {
    if source_transfer_id != 0 {
        return match plans.get(&source_transfer_id) {
            Some(StoredDownloadPlan::Playlist(plan)) if plan.playlist_id == playlist_id => {
                Some(plan.clone())
            }
            _ => None,
        };
    }
    plans.values().rev().find_map(|plan| match plan {
        StoredDownloadPlan::Playlist(plan) if plan.playlist_id == playlist_id => {
            Some(plan.clone())
        }
        _ => None,
    })
}

fn find_saved_track_plan(
    plans: &BTreeMap<u64, StoredDownloadPlan>,
    source_transfer_id: u64,
    track_id: i64,
) -> Option<TrackDownloadPlan> {
    match plans.get(&source_transfer_id) {
        Some(StoredDownloadPlan::Track(plan)) if plan.track_id == track_id => {
            Some(plan.clone())
        }
        _ => None,
    }
}

async fn build_album_plan(
    client: &Arc<QobuzClient>,
    album_id: &str,
    format: Format,
    settings: DownloadSettings,
) -> anyhow::Result<AlbumDownloadPlan> {
    let album = client.get_album(album_id).await?;
    let raw_tracks = album
        .tracks
        .as_ref()
        .and_then(|tracks| tracks.items.clone())
        .ok_or_else(|| anyhow::anyhow!("album has no tracks"))?;
    if raw_tracks.is_empty() {
        return Err(anyhow::anyhow!("album has no tracks"));
    }
    let original_total_tracks = raw_tracks.len();
    let fallback_disc_total = max_disc_number(&raw_tracks);
    let preview_threshold = raw_tracks.first().map(|track| track.id).unwrap_or_default();
    let tracks: Vec<PlanTrack> = raw_tracks
        .into_iter()
        .enumerate()
        .map(|(original_index, track)| PlanTrack {
            original_index,
            track,
        })
        .collect();
    let album_title = album.title.as_deref().unwrap_or("Unknown").to_string();
    let album_artist = album
        .artist
        .as_ref()
        .and_then(|artist| artist.name.as_deref())
        .unwrap_or("Unknown");
    let year = album
        .release_date_original
        .as_deref()
        .map(year_from_date)
        .unwrap_or_else(|| "Unknown".to_string());
    let preview = client
        .get_track_download_url(preview_threshold, format)
        .await
        .unwrap_or_else(|_| fallback_file_url(format));
    let audio = build_audio_profile(&preview, Some(&album), format);
    let folder = album_folder_path(&settings, "qobuz", album_id, &album_title, album_artist, &year, &audio);
    let disc_total = album
        .media_count
        .filter(|count| *count > 0)
        .unwrap_or(fallback_disc_total);
    Ok(AlbumDownloadPlan {
        album_id: album_id.to_string(),
        album,
        tracks,
        settings,
        format,
        original_total_tracks,
        folder,
        album_title,
        disc_total,
    })
}

async fn run_album_plan(
    client: Arc<QobuzClient>,
    cb: EventCallback,
    ud: SendPtr,
    transfer_id: u64,
    cancel: Arc<AtomicBool>,
    plan: &AlbumDownloadPlan,
    selected_indices: Vec<usize>,
) -> anyhow::Result<(std::path::PathBuf, usize, usize, String, Vec<FailedDownloadTrack>)> {
    if selected_indices.is_empty() {
        return Err(anyhow::anyhow!("no matching tracks to retry"));
    }
    let settings = &plan.settings;
    let format = plan.format;
    let album_id = &plan.album_id;
    let folder = &plan.folder;
    let total_tracks = selected_indices.len();
    emit_download_started(
        cb,
        ud,
        "album",
        album_id,
        transfer_id,
        &plan.album_title,
        total_tracks,
        format.id(),
    );

    let shared_cover = if settings.save_artwork || settings.embed_artwork {
        prepare_cover_art(
            cover_art_url(Some(&plan.album)),
            folder,
            &format!("qobuz-qt-album-cover-{}.jpg", album_id),
            settings.save_artwork,
            Some(&cancel),
        )
        .await
    } else {
        None
    };
    let mut failed_tracks = 0usize;
    let mut failed_items: Vec<FailedDownloadTrack> = Vec::new();
    let mut abort: Option<(String, bool)> = None;

    for (progress_index, plan_index) in selected_indices.iter().enumerate() {
        if cancel.load(Ordering::Relaxed) {
            abort = Some((CANCELLED_ERROR.to_string(), true));
            break;
        }
        let Some(entry) = plan.tracks.get(*plan_index) else {
            continue;
        };
        let original_index = entry.original_index;
        let track = &entry.track;
        let metadata_track = track_with_album_metadata(track, &plan.album);
        let title = track_title(&metadata_track);
        let track_result = async {
            let download = download::cancellable(
                client.get_track_download_url(metadata_track.id, format),
                Some(&cancel),
            )
            .await?
            .unwrap_or_else(|err| {
                eprintln!(
                    "[download] direct URL lookup failed for track {}: {err}; trying backup flow",
                    metadata_track.id
                );
                fallback_file_url(format)
            });
            let ext = file_extension(&download, format);
            let out_path = track_output_path(
                settings,
                "qobuz",
                &metadata_track,
                &title,
                &ext,
                Some(folder),
                plan.disc_total,
                None,
                None,
            );
            let mut staged = StagedDownload::new(&out_path);
            download_audio_with_backup(
                client.clone(),
                metadata_track.id,
                format,
                &ext,
                download.url.as_deref(),
                staged.path(),
                &cancel,
                |downloaded, total| {
                    emit_download_progress(
                        cb,
                        ud,
                        "album",
                        album_id,
                        transfer_id,
                        progress_index + 1,
                        total_tracks,
                        metadata_track.id,
                        &title,
                        downloaded,
                        total,
                        failed_tracks,
                    );
                },
            )
            .await?;
            let lyrics = if settings.fetch_lyrics {
                let fetched = download::cancellable(
                    client.get_track_lyrics(metadata_track.id),
                    Some(&cancel),
                )
                .await?;
                fetched.ok().flatten()
            } else {
                None
            };
            let tag_meta = build_tag_metadata(
                settings,
                &metadata_track,
                &title,
                plan.disc_total,
                plan.original_total_tracks as i32,
                None,
                None,
                lyrics.as_deref(),
            );
            finalize_download_file(
                &mut staged,
                &out_path,
                &ext,
                &tag_meta,
                if settings.embed_artwork { shared_cover.as_deref() } else { None },
            )?;
            Ok::<(), anyhow::Error>(())
        }
        .await;

        if let Err(err) = track_result {
            if is_cancelled_error(&err) || is_auth_failure(&err) {
                abort = Some((err.to_string(), is_cancelled_error(&err)));
                break;
            }
            failed_tracks += 1;
            failed_items.push(FailedDownloadTrack {
                track_id: metadata_track.id,
                playlist_track_id: metadata_track.playlist_track_id,
                original_index: Some(original_index),
                title: title.clone(),
                error: err.to_string(),
            });
            emit_download_progress(
                cb,
                ud,
                "album",
                album_id,
                transfer_id,
                progress_index + 1,
                total_tracks,
                metadata_track.id,
                &title,
                0,
                None,
                failed_tracks,
            );
        }
    }

    cleanup_temporary_cover_art(shared_cover.clone(), settings.save_artwork).await;

    if let Some((message, cancelled)) = abort {
        return Err(anyhow::Error::new(DownloadAbort {
            message,
            cancelled,
            total_tracks,
            failed_tracks,
            failed_items,
            path: plan.folder.clone(),
            label: plan.album_title.clone(),
        }));
    }
    Ok((
        plan.folder.clone(),
        failed_tracks,
        total_tracks,
        plan.album_title.clone(),
        failed_items,
    ))
}

fn start_album_download(
    inner: &BackendInner,
    album_id: String,
    format: Format,
    settings: DownloadSettings,
    only_track_ids: Option<Vec<i64>>,
    use_saved_plan: bool,
    source_transfer_id: u64,
) {
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let transfer_id = inner.next_transfer_id.fetch_add(1, Ordering::Relaxed);
    let cancel = Arc::new(AtomicBool::new(false));
    inner.download_cancels.blocking_lock().insert(transfer_id, cancel.clone());
    let download_cancels = inner.download_cancels.clone();
    let plans = inner.download_plans.clone();
    emit_download_started(cb, ud, "album", &album_id, transfer_id, &album_id, 0, format.id());

    spawn(inner, async move {
        let plan_result: anyhow::Result<AlbumDownloadPlan> = if use_saved_plan {
            let found = {
                let guard = plans.lock().await;
                find_saved_album_plan(&guard, source_transfer_id, &album_id)
            };
            found.ok_or_else(|| anyhow::anyhow!("retry snapshot is no longer available"))
        } else {
            download::cancellable(
                build_album_plan(&client, &album_id, format, settings),
                Some(&cancel),
            )
            .await
            .and_then(|result| result)
        };
        let result = match plan_result {
            Ok(plan) => {
                let selected_indices = select_album_indices(&plan, only_track_ids.as_ref());
                let outcome = run_album_plan(
                    client.clone(),
                    cb,
                    ud,
                    transfer_id,
                    cancel.clone(),
                    &plan,
                    selected_indices,
                )
                .await;
                let failures = match &outcome {
                    Ok((_, failed_tracks, _, _, failed_items))
                        if *failed_tracks > 0 || !failed_items.is_empty() =>
                    {
                        Some(failed_items.as_slice())
                    }
                    Err(err) => err
                        .downcast_ref::<DownloadAbort>()
                        .map(|abort| abort.failed_items.as_slice())
                        .filter(|items| !items.is_empty()),
                    _ => None,
                };
                if let Some(failed_items) = failures {
                    if let Some(snapshot) = trim_stored_plan(
                        &StoredDownloadPlan::Album(plan.clone()),
                        failed_items,
                    ) {
                        store_retry_plan(&plans, transfer_id, snapshot).await;
                    }
                }
                outcome
            }
            Err(err) => Err(err),
        };

        download_cancels.lock().await.remove(&transfer_id);

        match result {
            Ok((path, failed_tracks, total_tracks, label, failed_items)) => emit_download_finished(
                cb,
                ud,
                "album",
                &album_id,
                transfer_id,
                &label,
                &path.to_string_lossy(),
                total_tracks,
                failed_tracks,
                &failed_items,
            ),
            Err(e) => {
                if let Some(abort) = e.downcast_ref::<DownloadAbort>() {
                    emit_download_aborted(cb, ud, "album", &album_id, transfer_id, abort);
                } else if is_cancelled_error(&e) {
                    emit_download_cancelled(cb, ud, "album", &album_id, transfer_id, &album_id);
                } else {
                    emit_download_failed(cb, ud, "album", &album_id, transfer_id, &e.to_string());
                }
            }
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_download_album(
    ptr: *mut Backend,
    album_id: *const c_char,
    format_id: i32,
    settings_json: *const c_char,
) {
    let inner = &(*ptr).0;
    let format = Format::from_id(format_id);
    let album_id = CStr::from_ptr(album_id).to_string_lossy().into_owned();
    let settings = parse_download_settings(&CStr::from_ptr(settings_json).to_string_lossy());
    start_album_download(inner, album_id, format, settings, None, false, 0);
}

async fn build_playlist_plan(
    client: &Arc<QobuzClient>,
    playlist_id: i64,
    format: Format,
    settings: DownloadSettings,
) -> anyhow::Result<PlaylistDownloadPlan> {
    let playlist = client.get_playlist_all(playlist_id).await?;
    let raw_tracks = playlist
        .tracks
        .as_ref()
        .and_then(|tracks| tracks.items.clone())
        .ok_or_else(|| anyhow::anyhow!("playlist has no tracks"))?;
    if raw_tracks.is_empty() {
        return Err(anyhow::anyhow!("playlist has no tracks"));
    }
    let original_total_tracks = raw_tracks.len();
    let tracks: Vec<PlanTrack> = raw_tracks
        .into_iter()
        .enumerate()
        .map(|(original_index, track)| PlanTrack {
            original_index,
            track,
        })
        .collect();
    let name = playlist.name.as_deref().unwrap_or("Unknown").to_string();
    let folder = playlist_folder_path(&settings, "qobuz", &name);
    Ok(PlaylistDownloadPlan {
        playlist_id,
        name,
        folder,
        settings,
        format,
        original_total_tracks,
        tracks,
    })
}

async fn run_playlist_plan(
    client: Arc<QobuzClient>,
    cb: EventCallback,
    ud: SendPtr,
    transfer_id: u64,
    cancel: Arc<AtomicBool>,
    plan: &PlaylistDownloadPlan,
    selected_indices: Vec<usize>,
) -> anyhow::Result<(std::path::PathBuf, usize, usize, String, Vec<FailedDownloadTrack>)> {
    if selected_indices.is_empty() {
        return Err(anyhow::anyhow!("no matching tracks to retry"));
    }
    let settings = &plan.settings;
    let format = plan.format;
    let folder = &plan.folder;
    let name = &plan.name;
    let playlist_id = plan.playlist_id;
    let total_tracks = selected_indices.len();
    emit_download_started(
        cb,
        ud,
        "playlist",
        &playlist_id.to_string(),
        transfer_id,
        name,
        total_tracks,
        format.id(),
    );

    let mut failed_tracks = 0usize;
    let mut failed_items: Vec<FailedDownloadTrack> = Vec::new();
    let mut abort: Option<(String, bool)> = None;
    let mut track_metadata_cache: HashMap<i64, api::models::TrackDto> = HashMap::new();
    let mut album_metadata_cache: HashMap<String, api::models::AlbumDto> = HashMap::new();
    let mut cover_cache: HashMap<String, Option<std::path::PathBuf>> = HashMap::new();
    let mut temporary_covers: Vec<std::path::PathBuf> = Vec::new();

    for (progress_index, plan_index) in selected_indices.iter().enumerate() {
        if cancel.load(Ordering::Relaxed) {
            abort = Some((CANCELLED_ERROR.to_string(), true));
            break;
        }
        let Some(entry) = plan.tracks.get(*plan_index) else {
            continue;
        };
        let original_index = entry.original_index;
        let track = &entry.track;
        let metadata_track = if let Some(cached) = track_metadata_cache.get(&track.id) {
            cached.clone()
        } else {
            let base_track = if has_album_metadata(track)
                && has_rich_album_metadata(track)
                && track.isrc.as_deref().is_some_and(|v| !v.trim().is_empty())
                && track.copyright.as_deref().is_some_and(|v| !v.trim().is_empty())
            {
                track.clone()
            } else {
                match download::cancellable(
                    client.get_track(track.id),
                    Some(&cancel),
                )
                .await
                {
                    Ok(result) => result.unwrap_or_else(|_| track.clone()),
                    Err(err) => {
                        abort = Some((err.to_string(), is_cancelled_error(&err)));
                        break;
                    }
                }
            };
            let enriched = match download::cancellable(
                enrich_track_album_metadata_cached(
                    &client,
                    base_track,
                    &mut album_metadata_cache,
                ),
                Some(&cancel),
            )
            .await
            {
                Ok(enriched) => enriched,
                Err(err) => {
                    abort = Some((err.to_string(), is_cancelled_error(&err)));
                    break;
                }
            };
            track_metadata_cache.insert(track.id, enriched.clone());
            enriched
        };
        let title = track_title(&metadata_track);
        let playlist_position = if settings.renumber_playlist_tracks {
            Some(original_index + 1)
        } else {
            None
        };
        let cover_path = if settings.embed_artwork {
            if let Some(url) = cover_art_url(metadata_track.album.as_ref()) {
                if let Some(cached) = cover_cache.get(&url) {
                    cached.clone()
                } else {
                    let prepared = prepare_cover_art(
                        Some(url.clone()),
                        folder,
                        &format!("qobuz-qt-playlist-cover-{}-{}.jpg", playlist_id, metadata_track.id),
                        false,
                        Some(&cancel),
                    )
                    .await;
                    if let Some(path) = &prepared {
                        temporary_covers.push(path.clone());
                    }
                    cover_cache.insert(url, prepared.clone());
                    prepared
                }
            } else {
                None
            }
        } else {
            None
        };
        let track_result = async {
            let download = download::cancellable(
                client.get_track_download_url(metadata_track.id, format),
                Some(&cancel),
            )
            .await?
            .unwrap_or_else(|err| {
                eprintln!(
                    "[download] direct URL lookup failed for track {}: {err}; trying backup flow",
                    metadata_track.id
                );
                fallback_file_url(format)
            });
            let ext = file_extension(&download, format);
            let out_path = track_output_path(
                settings,
                "qobuz",
                &metadata_track,
                &title,
                &ext,
                Some(folder),
                1,
                playlist_position,
                None,
            );
            let mut staged = StagedDownload::new(&out_path);

            let file_result: anyhow::Result<()> = async {
                download_audio_with_backup(
                    client.clone(),
                    metadata_track.id,
                    format,
                    &ext,
                    download.url.as_deref(),
                    staged.path(),
                    &cancel,
                    |downloaded, total| {
                        emit_download_progress(
                            cb,
                            ud,
                            "playlist",
                            &playlist_id.to_string(),
                            transfer_id,
                            progress_index + 1,
                            total_tracks,
                            metadata_track.id,
                            &title,
                            downloaded,
                            total,
                            failed_tracks,
                        );
                    },
                )
                .await?;
                let playlist_disc_total = metadata_track
                    .album
                    .as_ref()
                    .and_then(|album| album.media_count)
                    .filter(|count| *count > 0)
                    .unwrap_or(1);
                let lyrics = if settings.fetch_lyrics {
                    let fetched = download::cancellable(
                        client.get_track_lyrics(metadata_track.id),
                        Some(&cancel),
                    )
                    .await?;
                    fetched.ok().flatten()
                } else {
                    None
                };
                let tag_meta = build_tag_metadata(
                    settings,
                    &metadata_track,
                    &title,
                    playlist_disc_total,
                    plan.original_total_tracks as i32,
                    Some(name),
                    playlist_position,
                    lyrics.as_deref(),
                );
                finalize_download_file(
                    &mut staged,
                    &out_path,
                    &ext,
                    &tag_meta,
                    if settings.embed_artwork { cover_path.as_deref() } else { None },
                )?;
                Ok(())
            }
            .await;
            file_result
        }
        .await;

        if let Err(err) = track_result {
            if is_cancelled_error(&err) || is_auth_failure(&err) {
                abort = Some((err.to_string(), is_cancelled_error(&err)));
                break;
            }
            failed_tracks += 1;
            failed_items.push(FailedDownloadTrack {
                track_id: metadata_track.id,
                playlist_track_id: track
                    .playlist_track_id
                    .or(metadata_track.playlist_track_id),
                original_index: Some(original_index),
                title: title.clone(),
                error: err.to_string(),
            });
            emit_download_progress(
                cb,
                ud,
                "playlist",
                &playlist_id.to_string(),
                transfer_id,
                progress_index + 1,
                total_tracks,
                metadata_track.id,
                &title,
                0,
                None,
                failed_tracks,
            );
        }
    }

    for cover in temporary_covers {
        let _ = tokio::fs::remove_file(cover).await;
    }

    if let Some((message, cancelled)) = abort {
        return Err(anyhow::Error::new(DownloadAbort {
            message,
            cancelled,
            total_tracks,
            failed_tracks,
            failed_items,
            path: plan.folder.clone(),
            label: plan.name.clone(),
        }));
    }
    Ok((
        plan.folder.clone(),
        failed_tracks,
        total_tracks,
        plan.name.clone(),
        failed_items,
    ))
}

fn start_playlist_download(
    inner: &BackendInner,
    playlist_id: i64,
    format: Format,
    settings: DownloadSettings,
    selection: Option<PlaylistRetrySelection>,
    use_saved_plan: bool,
    source_transfer_id: u64,
) {
    let client = inner.client.clone();
    let cb = inner.cb;
    let ud = inner.ud;
    let transfer_id = inner.next_transfer_id.fetch_add(1, Ordering::Relaxed);
    let cancel = Arc::new(AtomicBool::new(false));
    inner.download_cancels.blocking_lock().insert(transfer_id, cancel.clone());
    let download_cancels = inner.download_cancels.clone();
    let plans = inner.download_plans.clone();
    let id_string = playlist_id.to_string();
    emit_download_started(cb, ud, "playlist", &id_string, transfer_id, &id_string, 0, format.id());

    spawn(inner, async move {
        let plan_result: anyhow::Result<PlaylistDownloadPlan> = if use_saved_plan {
            let found = {
                let guard = plans.lock().await;
                find_saved_playlist_plan(&guard, source_transfer_id, playlist_id)
            };
            found.ok_or_else(|| anyhow::anyhow!("retry snapshot is no longer available"))
        } else {
            download::cancellable(
                build_playlist_plan(&client, playlist_id, format, settings),
                Some(&cancel),
            )
            .await
            .and_then(|result| result)
        };
        let result = match plan_result {
            Ok(plan) => {
                let selected_indices = select_playlist_plan_indices(
                    &plan,
                    selection.as_ref(),
                    use_saved_plan,
                );
                let outcome = run_playlist_plan(
                    client.clone(),
                    cb,
                    ud,
                    transfer_id,
                    cancel.clone(),
                    &plan,
                    selected_indices,
                )
                .await;
                let failures = match &outcome {
                    Ok((_, failed_tracks, _, _, failed_items))
                        if *failed_tracks > 0 || !failed_items.is_empty() =>
                    {
                        Some(failed_items.as_slice())
                    }
                    Err(err) => err
                        .downcast_ref::<DownloadAbort>()
                        .map(|abort| abort.failed_items.as_slice())
                        .filter(|items| !items.is_empty()),
                    _ => None,
                };
                if let Some(failed_items) = failures {
                    if let Some(snapshot) = trim_stored_plan(
                        &StoredDownloadPlan::Playlist(plan.clone()),
                        failed_items,
                    ) {
                        store_retry_plan(&plans, transfer_id, snapshot).await;
                    }
                }
                outcome
            }
            Err(err) => Err(err),
        };

        download_cancels.lock().await.remove(&transfer_id);

        match result {
            Ok((path, failed_tracks, total_tracks, label, failed_items)) => emit_download_finished(
                cb,
                ud,
                "playlist",
                &id_string,
                transfer_id,
                &label,
                &path.to_string_lossy(),
                total_tracks,
                failed_tracks,
                &failed_items,
            ),
            Err(e) => {
                if let Some(abort) = e.downcast_ref::<DownloadAbort>() {
                    emit_download_aborted(cb, ud, "playlist", &id_string, transfer_id, abort);
                } else if is_cancelled_error(&e) {
                    emit_download_cancelled(cb, ud, "playlist", &id_string, transfer_id, &id_string);
                } else {
                    emit_download_failed(cb, ud, "playlist", &id_string, transfer_id, &e.to_string());
                }
            }
        }
    });
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_download_playlist(
    ptr: *mut Backend,
    playlist_id: i64,
    format_id: i32,
    settings_json: *const c_char,
) {
    let inner = &(*ptr).0;
    let format = Format::from_id(format_id);
    let settings = parse_download_settings(&CStr::from_ptr(settings_json).to_string_lossy());
    start_playlist_download(inner, playlist_id, format, settings, None, false, 0);
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_retry_download(
    ptr: *mut Backend,
    kind: *const c_char,
    id: *const c_char,
    format_id: i32,
    track_ids_json: *const c_char,
    playlist_track_ids_json: *const c_char,
    settings_json: *const c_char,
    source_transfer_id: u64,
) {
    let inner = &(*ptr).0;
    let kind = CStr::from_ptr(kind).to_string_lossy().into_owned();
    let id = CStr::from_ptr(id).to_string_lossy().into_owned();
    let ids_json = CStr::from_ptr(track_ids_json).to_string_lossy();
    let track_ids: Vec<i64> = match serde_json::from_str(&ids_json) {
        Ok(ids) => ids,
        Err(e) => {
            call_cb(inner.cb, inner.ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
            return;
        }
    };
    let track_ids: Vec<i64> = track_ids.into_iter().filter(|id| *id > 0).collect();
    let playlist_ids_json = if playlist_track_ids_json.is_null() {
        ""
    } else {
        &*CStr::from_ptr(playlist_track_ids_json).to_string_lossy()
    };
    let playlist_track_ids: Vec<i64> = if playlist_ids_json.trim().is_empty() {
        Vec::new()
    } else {
        match serde_json::from_str(playlist_ids_json) {
            Ok(ids) => ids,
            Err(e) => {
                call_cb(inner.cb, inner.ud, EV_GENERIC_ERR, &err_json(&e.to_string()));
                return;
            }
        }
    }
    .into_iter()
    .filter(|id| *id > 0)
    .collect();
    if track_ids.is_empty() {
        call_cb(
            inner.cb,
            inner.ud,
            EV_GENERIC_ERR,
            &err_json("no failed tracks to retry"),
        );
        return;
    }
    let format = Format::from_id(format_id);
    let settings = parse_download_settings(&CStr::from_ptr(settings_json).to_string_lossy());
    match kind.as_str() {
        "album" => start_album_download(
            inner,
            id,
            format,
            settings,
            Some(track_ids),
            true,
            source_transfer_id,
        ),
        "playlist" => match id.parse::<i64>() {
            Ok(playlist_id) => start_playlist_download(
                inner,
                playlist_id,
                format,
                settings,
                Some(PlaylistRetrySelection {
                    track_ids,
                    playlist_track_ids,
                    original_indices: Vec::new(),
                }),
                true,
                source_transfer_id,
            ),
            Err(e) => call_cb(inner.cb, inner.ud, EV_GENERIC_ERR, &err_json(&e.to_string())),
        },
        "track" => {
            let track_id = id.parse::<i64>().ok().or_else(|| track_ids.first().copied());
            match track_id {
                Some(track_id) if track_id > 0 => start_track_download(
                    inner,
                    track_id,
                    format,
                    settings,
                    true,
                    source_transfer_id,
                ),
                _ => call_cb(
                    inner.cb,
                    inner.ud,
                    EV_GENERIC_ERR,
                    &err_json("invalid track id for retry"),
                ),
            }
        }
        _ => call_cb(
            inner.cb,
            inner.ud,
            EV_GENERIC_ERR,
            &err_json("unsupported download kind for retry"),
        ),
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_cancel_download(ptr: *mut Backend, transfer_id: u64) {
    let inner = &(*ptr).0;
    if let Some(cancel) = inner.download_cancels.blocking_lock().get(&transfer_id).cloned() {
        cancel.store(true, Ordering::Relaxed);
    }
}

#[no_mangle]
pub unsafe extern "C" fn qobuz_backend_cancel_all_downloads(ptr: *mut Backend) {
    let inner = &(*ptr).0;
    for cancel in inner.download_cancels.blocking_lock().values() {
        cancel.store(true, Ordering::Relaxed);
    }
}

#[cfg(test)]
mod download_plan_tests {
    use super::*;

    fn test_tracks() -> Vec<api::TrackDto> {
        serde_json::from_value(serde_json::json!([
            {"id": 1, "playlist_track_id": 10},
            {"id": 2, "playlist_track_id": 20},
            {"id": 2, "playlist_track_id": 21}
        ]))
        .unwrap()
    }

    fn plan_tracks() -> Vec<PlanTrack> {
        test_tracks()
            .into_iter()
            .enumerate()
            .map(|(original_index, track)| PlanTrack {
                original_index,
                track,
            })
            .collect()
    }

    fn playlist_plan() -> PlaylistDownloadPlan {
        PlaylistDownloadPlan {
            playlist_id: 7,
            name: "Road Trip".to_string(),
            folder: std::path::PathBuf::from("/tmp/Road Trip"),
            settings: DownloadSettings::default(),
            format: Format::Cd,
            original_total_tracks: 3,
            tracks: plan_tracks(),
        }
    }

    #[test]
    fn retry_selects_only_failed_playlist_occurrence() {
        let plan = playlist_plan();
        let selected = select_playlist_indices(
            &plan,
            Some(&PlaylistRetrySelection {
                track_ids: vec![2],
                playlist_track_ids: vec![21],
                original_indices: vec![],
            }),
        );
        assert_eq!(selected, vec![2]);
    }

    #[test]
    fn retry_falls_back_to_track_ids_when_occurrence_ids_missing() {
        let plan = playlist_plan();
        let selected = select_playlist_indices(
            &plan,
            Some(&PlaylistRetrySelection {
                track_ids: vec![2],
                playlist_track_ids: vec![],
                original_indices: vec![],
            }),
        );
        assert_eq!(selected, vec![1, 2]);
    }

    #[test]
    fn retry_snapshot_keeps_only_failed_playlist_occurrence() {
        let plan = playlist_plan();
        let snapshot = trim_stored_plan(
            &StoredDownloadPlan::Playlist(plan),
            &[FailedDownloadTrack {
                track_id: 2,
                playlist_track_id: Some(21),
                original_index: Some(2),
                title: "Two Song".to_string(),
                error: "HTTP 503".to_string(),
            }],
        )
        .expect("failed occurrence produces a retry snapshot");
        let StoredDownloadPlan::Playlist(trimmed) = snapshot else {
            panic!("expected playlist snapshot");
        };
        assert_eq!(trimmed.tracks.len(), 1);
        assert_eq!(trimmed.tracks[0].original_index, 2);
        assert_eq!(trimmed.tracks[0].track.playlist_track_id, Some(21));
        assert_eq!(trimmed.original_total_tracks, 3);
        assert_eq!(trimmed.name, "Road Trip");
        assert_eq!(trimmed.folder, std::path::PathBuf::from("/tmp/Road Trip"));

        let selected = select_playlist_indices(
            &trimmed,
            Some(&PlaylistRetrySelection {
                track_ids: vec![2],
                playlist_track_ids: vec![21],
                original_indices: Vec::new(),
            }),
        );
        assert_eq!(selected, vec![0]);
    }

    #[test]
    fn saved_playlist_retry_keeps_failures_missing_occurrence_ids() {
        let plan = playlist_plan();
        let snapshot = trim_stored_plan(
            &StoredDownloadPlan::Playlist(plan),
            &[
                FailedDownloadTrack {
                    track_id: 2,
                    playlist_track_id: None,
                    original_index: Some(1),
                    title: "Two Song".to_string(),
                    error: "HTTP 503".to_string(),
                },
                FailedDownloadTrack {
                    track_id: 2,
                    playlist_track_id: Some(21),
                    original_index: Some(2),
                    title: "Two Song".to_string(),
                    error: "HTTP 503".to_string(),
                },
            ],
        )
        .expect("failed occurrences produce a retry snapshot");
        let StoredDownloadPlan::Playlist(trimmed) = snapshot else {
            panic!("expected playlist snapshot");
        };
        let selection = PlaylistRetrySelection {
            track_ids: vec![2],
            playlist_track_ids: vec![21],
            original_indices: Vec::new(),
        };
        assert_eq!(trimmed.tracks.len(), 2);
        assert_eq!(
            select_playlist_plan_indices(&trimmed, Some(&selection), true),
            vec![0, 1]
        );
    }

    #[test]
    fn retry_snapshot_album_keeps_original_order_and_disc_total() {
        let plan = AlbumDownloadPlan {
            album_id: "a".to_string(),
            album: serde_json::from_value(serde_json::json!({"id": "a", "title": "Album"}))
                .unwrap(),
            tracks: plan_tracks(),
            settings: DownloadSettings::default(),
            format: Format::Cd,
            original_total_tracks: 3,
            folder: std::path::PathBuf::from("/tmp/Album"),
            album_title: "Album".to_string(),
            disc_total: 2,
        };
        let snapshot = trim_stored_plan(
            &StoredDownloadPlan::Album(plan),
            &[
                FailedDownloadTrack {
                    track_id: 2,
                    playlist_track_id: Some(21),
                    original_index: Some(2),
                    title: "Two Song".to_string(),
                    error: "HTTP 503".to_string(),
                },
                FailedDownloadTrack {
                    track_id: 1,
                    playlist_track_id: Some(10),
                    original_index: Some(0),
                    title: "One Song".to_string(),
                    error: "HTTP 503".to_string(),
                },
            ],
        )
        .expect("failed tracks produce a retry snapshot");
        let StoredDownloadPlan::Album(trimmed) = snapshot else {
            panic!("expected album snapshot");
        };
        assert_eq!(
            trimmed
                .tracks
                .iter()
                .map(|entry| entry.original_index)
                .collect::<Vec<_>>(),
            vec![0, 2]
        );
        assert_eq!(trimmed.original_total_tracks, 3);
        assert_eq!(trimmed.disc_total, 2);
        assert_eq!(trimmed.folder, std::path::PathBuf::from("/tmp/Album"));
        assert_eq!(
            select_album_indices(&trimmed, Some(&vec![1, 2])),
            vec![0, 1]
        );
    }

    #[test]
    fn retry_lookup_is_scoped_to_originating_transfer() {
        let album: api::models::AlbumDto =
            serde_json::from_value(serde_json::json!({"id": "a", "title": "Album"}))
                .unwrap();
        let make_plan = |folder: &str| AlbumDownloadPlan {
            album_id: "a".to_string(),
            album: album.clone(),
            tracks: plan_tracks(),
            settings: DownloadSettings::default(),
            format: Format::Cd,
            original_total_tracks: 3,
            folder: std::path::PathBuf::from(folder),
            album_title: "Album".to_string(),
            disc_total: 1,
        };
        let mut plans = BTreeMap::new();
        plans.insert(4, StoredDownloadPlan::Album(make_plan("/tmp/first")));
        plans.insert(9, StoredDownloadPlan::Album(make_plan("/tmp/second")));
        assert_eq!(
            find_saved_album_plan(&plans, 4, "a").unwrap().folder,
            std::path::PathBuf::from("/tmp/first")
        );
        assert_eq!(
            find_saved_album_plan(&plans, 9, "a").unwrap().folder,
            std::path::PathBuf::from("/tmp/second")
        );
        assert!(find_saved_album_plan(&plans, 12, "a").is_none());
    }

    #[test]
    fn retry_track_snapshot_preserves_format_folder_and_tags() {
        let track: api::models::TrackDto =
            serde_json::from_value(serde_json::json!({"id": 5, "title": "Song"}))
                .unwrap();
        let mut settings = DownloadSettings::default();
        settings.folder = "/tmp/music".to_string();
        settings.folder_format = "{artist} - {title}".to_string();
        let plan = TrackDownloadPlan {
            track_id: 5,
            format: Format::HiRes96,
            settings: settings.clone(),
            prepared: Some(PreparedTrackDownload {
                track,
                title: "Song".to_string(),
                ext: "flac".to_string(),
                out_path: std::path::PathBuf::from("/tmp/music/Artist - Song/song.flac"),
            }),
        };
        let mut plans = BTreeMap::new();
        plans.insert(7, StoredDownloadPlan::Track(plan));
        let found = find_saved_track_plan(&plans, 7, 5).expect("track snapshot found");
        assert_eq!(found.format, Format::HiRes96);
        assert_eq!(found.settings.folder, "/tmp/music");
        let prepared = found.prepared.expect("prepared metadata retained");
        assert_eq!(prepared.ext, "flac");
        assert_eq!(
            prepared.out_path,
            std::path::PathBuf::from("/tmp/music/Artist - Song/song.flac")
        );
        assert!(find_saved_track_plan(&plans, 7, 6).is_none());
        assert!(find_saved_track_plan(&plans, 8, 5).is_none());
    }

    #[tokio::test]
    async fn retry_plan_retention_is_bounded() {
        let plans = Arc::new(Mutex::new(BTreeMap::new()));
        let plan = AlbumDownloadPlan {
            album_id: "a".to_string(),
            album: serde_json::from_value(serde_json::json!({"id": "a", "title": "Album"}))
                .unwrap(),
            tracks: plan_tracks(),
            settings: DownloadSettings::default(),
            format: Format::Cd,
            original_total_tracks: 3,
            folder: std::path::PathBuf::from("/tmp/Album"),
            album_title: "Album".to_string(),
            disc_total: 1,
        };
        for transfer_id in 1..=40 {
            store_retry_plan(
                &plans,
                transfer_id,
                StoredDownloadPlan::Album(plan.clone()),
            )
            .await;
        }
        let guard = plans.lock().await;
        assert_eq!(guard.len(), 32);
        assert!(!guard.contains_key(&1));
        assert!(guard.contains_key(&9));
        assert!(guard.contains_key(&40));
    }

    #[test]
    fn album_retry_selects_requested_tracks_in_original_order() {
        let plan = AlbumDownloadPlan {
            album_id: "a".to_string(),
            album: serde_json::from_value(serde_json::json!({"id": "a", "title": "Album"})).unwrap(),
            tracks: plan_tracks(),
            settings: DownloadSettings::default(),
            format: Format::Cd,
            original_total_tracks: 3,
            folder: std::path::PathBuf::from("/tmp/Album"),
            album_title: "Album".to_string(),
            disc_total: 1,
        };
        assert_eq!(select_album_indices(&plan, Some(&vec![2])), vec![1, 2]);
        assert_eq!(select_album_indices(&plan, None), vec![0, 1, 2]);
    }
}

#[cfg(test)]
mod award_parse_tests {
    use super::*;

    #[test]
    fn normalizes_award_explore_payloads() {
        let wrapped = serde_json::json!({
            "awards": {
                "items": [{
                    "id": 74,
                    "name": "Best New Music",
                    "slug": "best-new-music",
                    "publication": { "id": 9, "name": "Pitchfork", "slug": "pitchfork" }
                }],
                "has_more": false
            }
        });
        let items = extract_search_items(&wrapped);
        assert_eq!(items.len(), 1);
        let award = normalize_award(&items[0]);
        assert_eq!(award["id"], "74");
        assert_eq!(award["name"], "Best New Music");
        assert_eq!(award["publication_id"], "9");
        assert_eq!(award["publication_name"], "Pitchfork");
        let list = serde_json::json!({
            "items": [{ "award_id": "151", "name": "Album de la semaine Qobuz",
                        "publication_name": "Qobuz" }],
            "limit": 50,
            "offset": 0,
            "total": 1,
            "has_more": false
        });
        let list_items = extract_search_items(&list);
        assert_eq!(list_items.len(), 1);
        let second = normalize_award(&list_items[0]);
        assert_eq!(second["id"], "151");
        assert_eq!(second["publication_name"], "Qobuz");
        assert!(!extract_has_more(&list, 50, 0, Some(1)));

        let explore = serde_json::json!({
            "items": [{
                "id": 74,
                "name": "Pitchfork: Best New Music",
                "magazine": { "id": 9, "name": "Pitchfork", "slug": "pitchfork" }
            }]
        });
        let explore_items = extract_search_items(&explore);
        let magazine_award = normalize_award(&explore_items[0]);
        assert_eq!(magazine_award["publication_id"], "9");
        assert_eq!(magazine_award["publication_name"], "Pitchfork");
        assert_eq!(magazine_award["publication_slug"], "pitchfork");
    }

    #[test]
    fn extracts_award_album_pages() {
        let top_level = serde_json::json!({
            "items": [{ "id": "a1", "title": "Album" }],
            "has_more": true
        });
        assert_eq!(extract_search_items(&top_level).len(), 1);
        assert!(extract_has_more(&top_level, 100, 0, None));

        let wrapped = serde_json::json!({
            "albums": {
                "items": [{ "id": "a2", "title": "Album 2" }],
                "total": 120
            }
        });
        assert_eq!(extract_search_items(&wrapped).len(), 1);
        assert_eq!(extract_total(&wrapped), Some(120));
        assert!(extract_has_more(&wrapped, 100, 0, Some(120)));
        assert!(!extract_has_more(&wrapped, 100, 200, Some(120)));
    }
}
