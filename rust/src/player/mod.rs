pub mod decoder;
pub mod output;

use std::sync::{
    atomic::{AtomicBool, AtomicU64, AtomicU8, Ordering},
    Arc, Mutex,
};
use std::time::Duration;

use crate::api::TrackDto;
use crate::{call_cb, EventCallback, SendPtr, EV_PLAYBACK_FINISHED, EV_PLAYBACK_STARTED, EV_STATE_CHANGED, EV_TRACK_CHANGED};

#[derive(Clone)]
pub enum PlayerCommand {
    Play(TrackInfo),
    QueueNext(TrackInfo),
    CancelPrefetched,
    Pause,
    Resume,
    Stop,
}

#[derive(Clone, Debug, Default, PartialEq, serde::Serialize)]
pub struct StreamQuality {
    pub format_id: Option<i32>,
    pub mime_type: Option<String>,
    pub sampling_rate: Option<f64>,
    pub bit_depth: Option<i32>,
}

#[derive(Clone)]
pub struct TrackInfo {
    pub request_id: u64,
    pub manual_play: bool,
    pub prefetch_generation: u64,
    pub track: TrackDto,
    pub url: String,
    pub n_segments: u32,
    pub encryption_key: Option<String>,
    pub replaygain_db: Option<f64>,
    pub prefetch_data: Option<decoder::PrefetchData>,
    pub stream_quality: StreamQuality,
}

pub enum PlaybackEnd {
    Eof,
    Stopped,
    Interrupted(TrackInfo),
    Transition(TrackInfo),
}

#[derive(Debug, Clone, PartialEq)]
pub enum PlayerState {
    Idle,
    Playing,
    Paused,
    Error(String),
}

#[derive(Clone)]
pub struct PlayerStatus {
    pub state: Arc<std::sync::Mutex<PlayerState>>,
    pub position_secs: Arc<AtomicU64>,
    pub position_ms: Arc<AtomicU64>,
    pub duration_secs: Arc<AtomicU64>,
    pub volume: Arc<AtomicU8>,
    pub current_track: Arc<std::sync::Mutex<Option<TrackDto>>>,
    pub track_finished: Arc<AtomicBool>,
    pub track_transitioned: Arc<AtomicBool>,
    pub seek_requested: Arc<AtomicBool>,
    pub seek_target_ms: Arc<AtomicU64>,
    pub seek_request_id: Arc<AtomicU64>,
    pub active_request_id: Arc<AtomicU64>,
    pub latest_play_request: Arc<AtomicU64>,
    pub replaygain_gain: Arc<std::sync::Mutex<f32>>,
    pub gapless: Arc<AtomicBool>,
    pub prefetch_generation: Arc<AtomicU64>,
}

impl PlayerStatus {
    pub fn new() -> Self {
        Self {
            state: Arc::new(std::sync::Mutex::new(PlayerState::Idle)),
            position_secs: Arc::new(AtomicU64::new(0)),
            position_ms: Arc::new(AtomicU64::new(0)),
            duration_secs: Arc::new(AtomicU64::new(0)),
            volume: Arc::new(AtomicU8::new(80)),
            current_track: Arc::new(std::sync::Mutex::new(None)),
            track_finished: Arc::new(AtomicBool::new(false)),
            track_transitioned: Arc::new(AtomicBool::new(false)),
            seek_requested: Arc::new(AtomicBool::new(false)),
            seek_target_ms: Arc::new(AtomicU64::new(0)),
            seek_request_id: Arc::new(AtomicU64::new(0)),
            active_request_id: Arc::new(AtomicU64::new(0)),
            latest_play_request: Arc::new(AtomicU64::new(0)),
            replaygain_gain: Arc::new(std::sync::Mutex::new(1.0)),
            gapless: Arc::new(AtomicBool::new(false)),
            prefetch_generation: Arc::new(AtomicU64::new(0)),
        }
    }

    pub fn get_state(&self) -> PlayerState {
        self.state.lock().unwrap().clone()
    }
    pub fn get_position(&self) -> u64 {
        self.position_secs.load(Ordering::Relaxed)
    }
    pub fn get_position_ms(&self) -> u64 {
        self.position_ms.load(Ordering::Relaxed)
    }
    pub fn get_duration(&self) -> u64 {
        self.duration_secs.load(Ordering::Relaxed)
    }
    pub fn get_volume(&self) -> u8 {
        self.volume.load(Ordering::Relaxed)
    }
}

/// Stops the detached audio worker from calling Qt after the backend is freed.
/// `close` waits for any callback already in progress before returning.
pub struct CallbackGate {
    state: Mutex<(bool, usize)>,
    idle: std::sync::Condvar,
}

impl CallbackGate {
    pub fn new() -> Self {
        Self {
            state: Mutex::new((false, 0)),
            idle: std::sync::Condvar::new(),
        }
    }

    fn enter(&self) -> bool {
        let mut state = self.state.lock().unwrap();
        if state.0 {
            return false;
        }
        state.1 += 1;
        true
    }

    fn leave(&self) {
        let mut state = self.state.lock().unwrap();
        state.1 -= 1;
        if state.1 == 0 {
            self.idle.notify_all();
        }
    }

    pub fn close(&self) {
        let mut state = self.state.lock().unwrap();
        state.0 = true;
        while state.1 > 0 {
            state = self.idle.wait(state).unwrap();
        }
    }
}

#[derive(Clone)]
pub struct EventSink {
    cb: EventCallback,
    ud: SendPtr,
    gate: Arc<CallbackGate>,
}

impl EventSink {
    pub fn new(cb: EventCallback, ud: SendPtr, gate: Arc<CallbackGate>) -> Self {
        Self { cb, ud, gate }
    }

    fn emit_json(&self, event: i32, value: serde_json::Value) {
        if !self.gate.enter() {
            return;
        }
        call_cb(self.cb, self.ud, event, &value.to_string());
        self.gate.leave();
    }

    pub(super) fn emit_started(&self, info: &TrackInfo) {
        self.emit_json(
            EV_PLAYBACK_STARTED,
            serde_json::json!({
                "request_id": info.request_id,
                "track_id": info.track.id,
            }),
        );
        let mut event = serde_json::to_value(&info.track)
            .unwrap_or(serde_json::Value::Null);
        if let Some(obj) = event.as_object_mut() {
            obj.insert(
                "_stream_quality".to_string(),
                serde_json::to_value(&info.stream_quality)
                    .unwrap_or(serde_json::Value::Null),
            );
        }
        if let Ok(json) = serde_json::to_string(&event) {
            if self.gate.enter() {
                call_cb(self.cb, self.ud, EV_TRACK_CHANGED, &json);
                self.gate.leave();
            }
        }
        self.emit_json(
            EV_STATE_CHANGED,
            serde_json::json!({ "state": "playing" }),
        );
    }

    fn emit_finished(&self, request_id: u64, track_id: i64, reason: &str, error: Option<&str>) {
        let mut obj = serde_json::json!({
            "request_id": request_id,
            "track_id": track_id,
            "reason": reason,
        });
        if let Some(error) = error {
            obj["error"] = serde_json::Value::String(error.to_string());
        }
        self.emit_json(EV_PLAYBACK_FINISHED, obj);
    }

    fn emit_state(&self, state: &str) {
        self.emit_json(
            EV_STATE_CHANGED,
            serde_json::json!({ "state": state }),
        );
    }
}

pub struct Player {
    pub cmd_tx: std::sync::mpsc::Sender<PlayerCommand>,
    pub status: PlayerStatus,
    gate: Arc<CallbackGate>,
    shutdown: Arc<AtomicBool>,
}

impl Player {
    pub fn new(cb: EventCallback, ud: SendPtr) -> Self {
        // Unbounded and nonblocking for the UI: a slow decoder or stream must
        // never freeze a Qt click or drag.
        let (cmd_tx, cmd_rx) = std::sync::mpsc::channel();
        let status = PlayerStatus::new();
        let status_clone = status.clone();
        let gate = Arc::new(CallbackGate::new());
        let shutdown = Arc::new(AtomicBool::new(false));
        let shutdown_clone = shutdown.clone();
        let sink = EventSink::new(cb, ud, gate.clone());

        std::thread::spawn(move || {
            player_loop(cmd_rx, status_clone, sink, shutdown_clone);
        });

        Self { cmd_tx, status, gate, shutdown }
    }

    pub fn send(&self, cmd: PlayerCommand) {
        let _ = self.cmd_tx.send(cmd);
    }

    pub fn begin_shutdown(&self) {
        self.shutdown.store(true, Ordering::SeqCst);
        self.status.seek_requested.store(false, Ordering::SeqCst);
        self.gate.close();
        self.send(PlayerCommand::Stop);
    }
    pub fn pause(&self) {
        self.send(PlayerCommand::Pause);
    }
    pub fn resume(&self) {
        self.send(PlayerCommand::Resume);
    }
    pub fn stop(&self) {
        self.send(PlayerCommand::Stop);
    }
    pub fn cancel_prefetched(&self) {
        self.send(PlayerCommand::CancelPrefetched);
    }
    pub fn set_volume(&self, vol: u8) {
        // The decoder reads this atomic directly; no command queue traffic.
        self.status.volume.store(vol, Ordering::Relaxed);
    }
    pub fn seek(&self, secs: u64) {
        self.seek_ms(secs.saturating_mul(1000));
    }
    pub fn seek_ms(&self, ms: u64) {
        let active = self.status.active_request_id.load(Ordering::Acquire);
        if active == 0 {
            return;
        }
        self.status.seek_target_ms.store(ms, Ordering::Relaxed);
        self.status.seek_request_id.store(active, Ordering::Release);
        self.status.seek_requested.store(true, Ordering::SeqCst);
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        self.begin_shutdown();
    }
}

fn cancel_prefetch_data(info: &mut TrackInfo) {
    if let Some(pd) = info.prefetch_data.take() {
        pd.cancel.store(true, Ordering::Release);
    }
}

fn player_loop(
    rx: std::sync::mpsc::Receiver<PlayerCommand>,
    status: PlayerStatus,
    sink: EventSink,
    shutdown: Arc<AtomicBool>,
) {
    use std::sync::mpsc::RecvTimeoutError;

    let mut audio_output: Option<output::AudioOutput> = None;
    let paused = Arc::new(AtomicBool::new(false));
    let mut next_info: Option<TrackInfo> = None;

    'outer: loop {
        let info = if let Some(info) = next_info.take() {
            info
        } else {
            loop {
                if shutdown.load(Ordering::Acquire) {
                    break 'outer;
                }
                match rx.recv_timeout(Duration::from_millis(100)) {
                    Ok(PlayerCommand::Play(info)) => {
                        if status.latest_play_request.load(Ordering::Acquire) == info.request_id {
                            break info;
                        }
                    }
                    Ok(PlayerCommand::QueueNext(mut info)) => {
                        // Idle queue-next is only a prepared prefetch; it must
                        // never start playback on its own.
                        cancel_prefetch_data(&mut info);
                    }
                    Ok(PlayerCommand::Stop) => {
                        audio_output = None;
                        paused.store(false, Ordering::SeqCst);
                        status.active_request_id.store(0, Ordering::Release);
                        status.seek_requested.store(false, Ordering::SeqCst);
                        *status.state.lock().unwrap() = PlayerState::Idle;
                        *status.current_track.lock().unwrap() = None;
                        status.position_secs.store(0, Ordering::Relaxed);
                        status.position_ms.store(0, Ordering::Relaxed);
                        status.duration_secs.store(0, Ordering::Relaxed);
                    }
                    Ok(PlayerCommand::CancelPrefetched) => {}
                    Ok(_) => {} // Ignore Pause/Resume when idle
                    Err(RecvTimeoutError::Timeout) => {}
                    Err(RecvTimeoutError::Disconnected) => break 'outer,
                }
            }
        };

        let rg_factor = info
            .replaygain_db
            .map(|db| 10f32.powf(db as f32 / 20.0))
            .unwrap_or(1.0);
        *status.replaygain_gain.lock().unwrap() = rg_factor;

        status.active_request_id.store(info.request_id, Ordering::Release);
        *status.state.lock().unwrap() = PlayerState::Playing;
        *status.current_track.lock().unwrap() = Some(info.track.clone());
        if let Some(dur) = info.track.duration {
            status.duration_secs.store(dur as u64, Ordering::Relaxed);
        } else {
            status.duration_secs.store(0, Ordering::Relaxed);
        }
        status.position_secs.store(0, Ordering::Relaxed);
        status.position_ms.store(0, Ordering::Relaxed);
        status.track_finished.store(false, Ordering::SeqCst);
        status.track_transitioned.store(false, Ordering::SeqCst);
        paused.store(false, Ordering::SeqCst);

        let request_id = info.request_id;
        let track_id = info.track.id;

        let result = decoder::play_track_inline(
            info,
            &sink,
            &status,
            &paused,
            &mut audio_output,
            &rx,
        );

        match result {
            Ok(PlaybackEnd::Transition(next)) => {
                // Gapless handoff reuses the output when formats match; the
                // decoder drains it only when the next stream needs a new one.
                sink.emit_finished(request_id, track_id, "eof", None);
                status.track_transitioned.store(true, Ordering::SeqCst);
                next_info = Some(next);
            }
            Ok(PlaybackEnd::Interrupted(next)) => {
                sink.emit_finished(request_id, track_id, "interrupted", None);
                next_info = Some(next);
                status.position_secs.store(0, Ordering::Relaxed);
                status.position_ms.store(0, Ordering::Relaxed);
            }
            Ok(PlaybackEnd::Stopped) => {
                status.active_request_id.store(0, Ordering::Release);
                sink.emit_finished(request_id, track_id, "stopped", None);
                audio_output = None;
                *status.state.lock().unwrap() = PlayerState::Idle;
                *status.current_track.lock().unwrap() = None;
                status.position_secs.store(0, Ordering::Relaxed);
                status.position_ms.store(0, Ordering::Relaxed);
                status.duration_secs.store(0, Ordering::Relaxed);
                sink.emit_state("idle");
            }
            Ok(PlaybackEnd::Eof) => {
                if let Some(ao) = audio_output.as_ref() {
                    ao.flush(&shutdown);
                }
                status.active_request_id.store(0, Ordering::Release);
                sink.emit_finished(request_id, track_id, "eof", None);
                if !status.gapless.load(Ordering::Relaxed) {
                    audio_output = None;
                }
                *status.state.lock().unwrap() = PlayerState::Idle;
                status.track_finished.store(true, Ordering::SeqCst);
                sink.emit_state("idle");
            }
            Err(e) => {
                let msg = e.to_string();
                eprintln!("playback error: {msg}");
                status.active_request_id.store(0, Ordering::Release);
                sink.emit_finished(request_id, track_id, "error", Some(&msg));
                audio_output = None;
                *status.state.lock().unwrap() = PlayerState::Error(msg);
                status.track_finished.store(true, Ordering::SeqCst);
                sink.emit_state("idle");
            }
        }
    }
}


#[cfg(test)]
mod tests {
    use super::*;

    static CALLBACK_COUNT: AtomicU64 = AtomicU64::new(0);

    unsafe extern "C" fn count_callback(_ud: *mut std::ffi::c_void, _ev: i32, _json: *const std::os::raw::c_char) {
        CALLBACK_COUNT.fetch_add(1, Ordering::SeqCst);
    }

    #[test]
    fn callback_gate_suppresses_events_after_close() {
        CALLBACK_COUNT.store(0, Ordering::SeqCst);
        let gate = Arc::new(CallbackGate::new());
        let sink = EventSink::new(count_callback, SendPtr(std::ptr::null_mut()), gate.clone());
        sink.emit_state("playing");
        assert_eq!(CALLBACK_COUNT.load(Ordering::SeqCst), 1);
        gate.close();
        sink.emit_state("paused");
        assert_eq!(CALLBACK_COUNT.load(Ordering::SeqCst), 1);
    }

    #[test]
    fn seek_is_ignored_when_idle_and_bound_to_active_request() {
        let player = Player::new(count_callback, SendPtr(std::ptr::null_mut()));
        player.seek_ms(1500);
        assert!(!player.status.seek_requested.load(Ordering::SeqCst));
        player.status.active_request_id.store(42, Ordering::Release);
        player.seek_ms(2500);
        assert!(player.status.seek_requested.load(Ordering::SeqCst));
        assert_eq!(player.status.seek_request_id.load(Ordering::Acquire), 42);
        assert_eq!(player.status.seek_target_ms.load(Ordering::Relaxed), 2500);
        player.begin_shutdown();
        assert!(!player.status.seek_requested.load(Ordering::SeqCst));
    }
}
