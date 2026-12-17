use anyhow::{bail, Result};
use base64::{engine::general_purpose::URL_SAFE_NO_PAD, Engine};
use cbc::cipher::{block_padding::NoPadding, BlockDecryptMut, KeyIvInit};
use hkdf::Hkdf;
use reqwest::header::{HeaderValue, AUTHORIZATION};
use reqwest::{redirect::Policy, Client, RequestBuilder, Response, StatusCode};
use serde_json::Value;
use sha2::Sha256;
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use super::models::*;

const BASE_URL: &str = "https://www.qobuz.com/api.json/0.2/";
const USER_AGENT: &str =
    "Dalvik/2.1.0 (Linux; U; Android 9; Nexus 6P Build/PQ3A.190801.002) QobuzMobileAndroid/9.7.0.3-b26022717";
const APP_VERSION: &str = "9.7.0.3";
pub const DEFAULT_APP_ID: &str = "312369995";
pub const DEFAULT_APP_SECRET: &str = "e79f8b9be485692b0e5f9dd895826368";

const SESSION_EXPIRED_MESSAGE: &str = "Session expired. Please sign in again.";
const REFRESH_COOLDOWN: Duration = Duration::from_secs(5);

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AuthEvent {
    Refreshed {
        token: String,
        refresh_token: String,
        expires_at: u64,
    },
    Expired {
        message: String,
    },
    RefreshFailed {
        message: String,
    },
}

pub type AuthNotifier = Arc<dyn Fn(AuthEvent) + Send + Sync>;

#[derive(Debug, thiserror::Error)]
#[error("{0}")]
pub struct SessionExpiredError(pub String);

#[derive(Debug, thiserror::Error)]
#[error("{0}")]
pub struct AuthRefreshError(pub String);

#[derive(Default)]
struct AuthState {
    access_token: Option<String>,
    refresh_token: Option<String>,
    expires_at: Option<u64>,
    /// Set after a terminal auth failure; cleared by login/restore/logout.
    expired: bool,
    last_refresh_failure: Option<(Instant, String)>,
    /// Playback session ID from POST /session/start — sent as X-Session-Id for /file/url.
    session_id: Option<String>,
    session_expires_at: Option<u64>,
    /// `infos` field from the session/start response — used to derive the KEK for track key unwrapping.
    session_infos: Option<String>,
    /// Bumped by explicit auth changes so an in-flight login/refresh cannot
    /// restore credentials over a logout or newer token.
    generation: u64,
}

impl AuthState {
    fn clear_session(&mut self) {
        self.session_id = None;
        self.session_expires_at = None;
        self.session_infos = None;
    }

    fn clear_tokens(&mut self) {
        self.access_token = None;
        self.refresh_token = None;
        self.expires_at = None;
        self.last_refresh_failure = None;
        self.clear_session();
    }
}

pub struct QobuzClient {
    http: Client,
    auth_http: Client,
    public_http: Client,
    /// Short-lived lock around auth/session state only; never held across I/O.
    auth: std::sync::Mutex<AuthState>,
    /// Serializes token refreshes while network I/O runs without the state lock.
    refresh_lock: tokio::sync::Mutex<()>,
    /// Coalesces playback-session creation without serializing ordinary requests.
    session_lock: tokio::sync::Mutex<()>,
    auth_notifier: Option<AuthNotifier>,
    base_url: String,
    app_id: String,
    app_secret: String,
    refresh_cooldown: Duration,
}

/// Request builder that always goes through the auth/refresh pipeline on send.
struct AuthorizedRequest<'a> {
    client: &'a QobuzClient,
    builder: RequestBuilder,
}

impl AuthorizedRequest<'_> {
    fn query<T: serde::Serialize + ?Sized>(self, query: &T) -> Self {
        Self {
            builder: self.builder.query(query),
            ..self
        }
    }

    fn json<T: serde::Serialize + ?Sized>(self, json: &T) -> Self {
        Self {
            builder: self.builder.json(json),
            ..self
        }
    }

    fn form<T: serde::Serialize + ?Sized>(self, form: &T) -> Self {
        Self {
            builder: self.builder.form(form),
            ..self
        }
    }

    async fn send(self) -> Result<Response> {
        self.client.send_authorized(self.builder).await
    }
}

pub fn sanitize_reqwest_error(err: reqwest::Error) -> anyhow::Error {
    anyhow::Error::new(err.without_url())
}

/// True when a request failed because the session expired or could not be
/// refreshed (as opposed to a per-track failure).
pub fn is_auth_failure(err: &anyhow::Error) -> bool {
    err.downcast_ref::<SessionExpiredError>().is_some()
        || err.downcast_ref::<AuthRefreshError>().is_some()
}

// ── qbz-1 key derivation helpers ─────────────────────────────────────────────

type Aes128CbcDec = cbc::Decryptor<aes::Aes128>;

/// Decode a base64url string (with or without padding).
fn b64url_decode(s: &str) -> Result<Vec<u8>> {
    Ok(URL_SAFE_NO_PAD.decode(s.trim_end_matches('='))?)
}

/// Full qbz-1 key derivation:
///   Phase 1: HKDF-SHA256(ikm=hex(app_secret), salt=b64url(infos[0]), info=b64url(infos[1])) → 16-byte KEK
///   Phase 2: AES-128-CBC/NoPadding(key=KEK, iv=b64url(key_field[2])).decrypt(b64url(key_field[1]))[..16]
fn derive_track_key(
    session_infos: &str,
    app_secret_hex: &str,
    key_field: &str,
) -> Result<[u8; 16]> {
    // Phase 1: HKDF
    let infos_parts: Vec<&str> = session_infos.splitn(2, '.').collect();
    if infos_parts.len() != 2 {
        bail!("session_infos must be '<salt_b64>.<info_b64>', got: {session_infos}");
    }
    let salt = b64url_decode(infos_parts[0])?;
    let info = b64url_decode(infos_parts[1])?;
    let ikm = hex::decode(app_secret_hex)?;

    let hk = Hkdf::<Sha256>::new(Some(&salt), &ikm);
    let mut kek = [0u8; 16];
    hk.expand(&info, &mut kek)
        .map_err(|e| anyhow::anyhow!("HKDF expand failed: {e:?}"))?;

    // Phase 2: AES-128-CBC/NoPadding
    let key_parts: Vec<&str> = key_field.splitn(3, '.').collect();
    if key_parts.len() != 3 || key_parts[0] != "qbz-1" {
        bail!("unexpected key field format: {key_field}");
    }
    let ct = b64url_decode(key_parts[1])?;
    let iv_bytes = b64url_decode(key_parts[2])?;
    if ct.len() < 16 || iv_bytes.len() < 16 {
        bail!(
            "key field ciphertext/iv too short ({} / {} bytes)",
            ct.len(),
            iv_bytes.len()
        );
    }

    let iv: [u8; 16] = iv_bytes[..16].try_into()?;
    let mut buf = ct;
    let decrypted = Aes128CbcDec::new(&kek.into(), &iv.into())
        .decrypt_padded_mut::<NoPadding>(&mut buf)
        .map_err(|e| anyhow::anyhow!("AES-CBC decrypt failed: {e:?}"))?;

    let mut track_key = [0u8; 16];
    track_key.copy_from_slice(&decrypted[..16]);
    Ok(track_key)
}

// ─────────────────────────────────────────────────────────────────────────────

impl QobuzClient {
    pub fn new() -> Result<Self> {
        Self::new_with_config(None, None)
    }

    pub fn new_with_config(app_id: Option<&str>, app_secret: Option<&str>) -> Result<Self> {
        let app_id = app_id.unwrap_or(DEFAULT_APP_ID).to_string();
        let app_secret = app_secret.unwrap_or(DEFAULT_APP_SECRET).to_string();

        let mut default_headers = reqwest::header::HeaderMap::new();
        default_headers.insert("X-App-Id", app_id.parse()?);
        default_headers.insert("X-App-Version", APP_VERSION.parse()?);
        default_headers.insert("X-Device-Platform", "android".parse()?);
        default_headers.insert("X-Device-Model", "Nexus 6P".parse()?);
        default_headers.insert("X-Device-Os-Version", "9".parse()?);
        let http = Client::builder()
            .user_agent(USER_AGENT)
            .connect_timeout(Duration::from_secs(10))
            .timeout(Duration::from_secs(30))
            .default_headers(default_headers.clone())
            .build()?;
        // Credential-bearing requests must never be replayed to a redirect target.
        let auth_http = Client::builder()
            .user_agent(USER_AGENT)
            .connect_timeout(Duration::from_secs(10))
            .timeout(Duration::from_secs(30))
            .redirect(Policy::none())
            .referer(false)
            .default_headers(default_headers.clone())
            .build()?;
        let public_http = Client::builder()
            .user_agent(USER_AGENT)
            .connect_timeout(Duration::from_secs(10))
            .timeout(Duration::from_secs(30))
            .https_only(true)
            .redirect(Policy::limited(3))
            .referer(false)
            .build()?;

        Ok(Self {
            http,
            auth_http,
            public_http,
            auth: std::sync::Mutex::new(AuthState::default()),
            refresh_lock: tokio::sync::Mutex::new(()),
            session_lock: tokio::sync::Mutex::new(()),
            auth_notifier: None,
            base_url: BASE_URL.to_string(),
            app_id,
            app_secret,
            refresh_cooldown: REFRESH_COOLDOWN,
        })
    }

    #[cfg(test)]
    pub fn new_for_test(base_url: &str, notifier: AuthNotifier) -> Result<Self> {
        let mut client = Self::new_with_config(None, None)?;
        client.base_url = base_url.to_string();
        client.auth_notifier = Some(notifier);
        client.refresh_cooldown = Duration::ZERO;
        Ok(client)
    }

    pub fn set_auth_notifier(&mut self, notifier: AuthNotifier) {
        self.auth_notifier = Some(notifier);
    }

    fn notify_auth(&self, event: AuthEvent) {
        if let Some(notifier) = &self.auth_notifier {
            notifier(event);
        }
    }

    fn non_empty(value: Option<String>) -> Option<String> {
        value
            .map(|v| v.trim().to_string())
            .filter(|v| !v.is_empty())
    }

    fn lock_auth(&self) -> std::sync::MutexGuard<'_, AuthState> {
        self.auth.lock().unwrap_or_else(|err| err.into_inner())
    }

    pub fn set_auth_token(&self, token: String) {
        let mut state = self.lock_auth();
        state.generation = state.generation.wrapping_add(1);
        state.access_token = Self::non_empty(Some(token));
        state.refresh_token = None;
        state.expires_at = None;
        state.expired = false;
        state.last_refresh_failure = None;
        state.clear_session();
    }

    pub fn set_auth_state(
        &self,
        access_token: Option<String>,
        refresh_token: Option<String>,
        auth_expires_at: Option<u64>,
    ) {
        let mut state = self.lock_auth();
        state.generation = state.generation.wrapping_add(1);
        state.access_token = Self::non_empty(access_token);
        state.refresh_token = Self::non_empty(refresh_token);
        state.expires_at = auth_expires_at.filter(|ts| *ts > 0);
        state.expired = false;
        state.last_refresh_failure = None;
        state.clear_session();
    }

    pub fn clear_auth_state(&self) {
        let mut state = self.lock_auth();
        state.generation = state.generation.wrapping_add(1);
        state.clear_tokens();
        state.expired = false;
    }

    pub fn auth_state(&self) -> (Option<String>, Option<String>, Option<u64>) {
        let state = self.lock_auth();
        (
            state.access_token.clone(),
            state.refresh_token.clone(),
            state.expires_at,
        )
    }

    fn ts() -> u64 {
        SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_secs()
    }

    /// Compute the request signature required by the Qobuz API.
    /// NOTE: MD5 is mandated by the Qobuz API protocol — not our choice.
    fn request_sig(&self, method: &str, params: &mut Vec<(&str, String)>, ts: u64) -> String {
        params.sort_by_key(|(k, _)| *k);
        let mut s = method.replace('/', "");
        for (k, v) in params.iter() {
            s.push_str(k);
            s.push_str(v);
        }
        s.push_str(&ts.to_string());
        s.push_str(&self.app_secret);
        format!("{:x}", md5::compute(s.as_bytes()))
    }

    fn url(&self, method: &str) -> String {
        format!("{}{}", self.base_url, method)
    }

    fn expires_at_from_seconds(expires_in: Option<i64>) -> Option<u64> {
        expires_in
            .filter(|seconds| *seconds > 0)
            .map(|seconds| Self::ts().saturating_add(seconds as u64))
    }

    async fn check_response(resp: Response) -> Result<Value> {
        let status = resp.status();
        let bytes = resp.bytes().await.map_err(sanitize_reqwest_error)?;
        let body: Value = serde_json::from_slice(&bytes).unwrap_or(Value::Null);
        if !status.is_success() {
            let msg = body
                .get("message")
                .and_then(|m| m.as_str())
                .map(str::trim)
                .filter(|m| !m.is_empty())
                .map(str::to_string)
                .or_else(|| {
                    std::str::from_utf8(&bytes)
                        .ok()
                        .map(str::trim)
                        .filter(|m| !m.is_empty())
                        .map(|m| m.chars().take(200).collect())
                })
                .unwrap_or_else(|| "unknown API error".to_string());
            bail!("HTTP {}: {}", status, msg);
        }
        Ok(body)
    }

    fn post_request(&self, method: &str) -> AuthorizedRequest<'_> {
        let builder = self
            .http
            .post(self.url(method))
            .query(&[("app_id", self.app_id.as_str())]);
        AuthorizedRequest {
            client: self,
            builder,
        }
    }

    fn get_request(&self, method: &str) -> AuthorizedRequest<'_> {
        let builder = self
            .http
            .get(self.url(method))
            .query(&[("app_id", self.app_id.as_str())]);
        AuthorizedRequest {
            client: self,
            builder,
        }
    }

    fn build_authorized_request(
        &self,
        mut builder: RequestBuilder,
        token: Option<&str>,
    ) -> Result<reqwest::Request> {
        if let Some(token) = token.filter(|token| !token.is_empty()) {
            let mut value = HeaderValue::from_str(&format!("Bearer {token}"))
                .map_err(|_| anyhow::anyhow!("saved access token is not a valid header value"))?;
            value.set_sensitive(true);
            builder = builder.header(AUTHORIZATION, value);
        }
        builder.build().map_err(sanitize_reqwest_error)
    }

    async fn execute_request(&self, request: reqwest::Request) -> Result<Response> {
        self.http
            .execute(request)
            .await
            .map_err(sanitize_reqwest_error)
    }

    fn session_changed_error() -> anyhow::Error {
        anyhow::Error::new(AuthRefreshError(
            "Session changed while request was in flight.".to_string(),
        ))
    }

    fn record_refresh_failure(&self, state: &mut AuthState, message: String) -> anyhow::Error {
        state.last_refresh_failure = Some((Instant::now(), message.clone()));
        self.notify_auth(AuthEvent::RefreshFailed {
            message: message.clone(),
        });
        anyhow::Error::new(AuthRefreshError(message))
    }

    fn expire_session(&self, state: &mut AuthState, message: String) -> anyhow::Error {
        state.generation = state.generation.wrapping_add(1);
        state.clear_tokens();
        state.expired = true;
        self.notify_auth(AuthEvent::Expired {
            message: message.clone(),
        });
        anyhow::Error::new(SessionExpiredError(message))
    }

    async fn expire_rejected_refreshed_session(&self, generation: u64) -> anyhow::Error {
        let message = "Qobuz rejected the refreshed session.".to_string();
        let mut state = self.lock_auth();
        if state.generation != generation {
            return Self::session_changed_error();
        }
        if state.expired || (state.access_token.is_none() && state.refresh_token.is_none()) {
            return anyhow::Error::new(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()));
        }
        self.expire_session(&mut state, message)
    }

    fn needs_refresh(state: &AuthState) -> bool {
        let now = Self::ts();
        let access_missing = state.access_token.is_none();
        let expired = state
            .expires_at
            .is_some_and(|expires_at| now.saturating_add(60) >= expires_at);
        (access_missing && state.refresh_token.is_some()) || expired
    }

    async fn ensure_valid_auth(&self) -> Result<(Option<String>, u64)> {
        {
            let mut state = self.lock_auth();
            if state.expired {
                return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
            }
            let now = Self::ts();
            let expired = state
                .expires_at
                .is_some_and(|expires_at| now.saturating_add(60) >= expires_at);
            if !Self::needs_refresh(&state) {
                return Ok((state.access_token.clone(), state.generation));
            }
            if state.refresh_token.is_none() {
                if state.access_token.is_some() && expired {
                    let message = "The saved session expired and cannot be renewed.".to_string();
                    return Err(self.expire_session(&mut state, message));
                }
                return Ok((state.access_token.clone(), state.generation));
            }
            if let Some((when, message)) = &state.last_refresh_failure {
                if when.elapsed() < self.refresh_cooldown {
                    return Err(AuthRefreshError(message.clone()).into());
                }
            }
        }
        self.refresh_proactively().await?;
        let state = self.lock_auth();
        if state.expired {
            return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
        }
        Ok((state.access_token.clone(), state.generation))
    }

    async fn refresh_proactively(&self) -> Result<()> {
        let _refresh_guard = self.refresh_lock.lock().await;
        {
            let mut state = self.lock_auth();
            if state.expired {
                return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
            }
            let now = Self::ts();
            let access_missing = state.access_token.is_none();
            let expired = state
                .expires_at
                .is_some_and(|expires_at| now.saturating_add(60) >= expires_at);
            if !((access_missing && state.refresh_token.is_some())
                || (expired && state.refresh_token.is_some()))
            {
                if state.refresh_token.is_none() && state.access_token.is_some() && expired {
                    let message =
                        "The saved session expired and cannot be renewed.".to_string();
                    return Err(self.expire_session(&mut state, message));
                }
                return Ok(());
            }
            if let Some((when, message)) = &state.last_refresh_failure {
                if when.elapsed() < self.refresh_cooldown {
                    return Err(AuthRefreshError(message.clone()).into());
                }
            }
        }
        self.perform_refresh().await
    }

    async fn refresh_after_unauthorized(
        &self,
        used_token: Option<&str>,
        generation: u64,
    ) -> Result<Option<String>> {
        let _refresh_guard = self.refresh_lock.lock().await;
        {
            let mut state = self.lock_auth();
            if state.generation != generation {
                return Err(Self::session_changed_error());
            }
            if state.expired {
                return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
            }
            if state.access_token.is_none() && state.refresh_token.is_none() {
                return Err(anyhow::anyhow!("Not signed in"));
            }

            // A concurrent request may already have rotated the token while this
            // request was in flight; retry with that token instead of refreshing twice.
            if let (Some(used), Some(current)) = (used_token, state.access_token.as_deref()) {
                if used != current {
                    return Ok(Some(current.to_string()));
                }
            }

            if state.refresh_token.is_none() {
                let message = "Qobuz rejected the saved session.".to_string();
                return Err(self.expire_session(&mut state, message));
            }
            if let Some((when, message)) = &state.last_refresh_failure {
                if when.elapsed() < self.refresh_cooldown {
                    return Err(AuthRefreshError(message.clone()).into());
                }
            }
        }
        self.perform_refresh().await?;
        let state = self.lock_auth();
        if state.generation != generation {
            return Err(Self::session_changed_error());
        }
        if state.expired {
            return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
        }
        Ok(state.access_token.clone())
    }

    async fn send_authorized(&self, builder: RequestBuilder) -> Result<Response> {
        let (token, generation) = self.ensure_valid_auth().await?;
        let request = self.build_authorized_request(builder, token.as_deref())?;
        let retry_request = request.try_clone();
        let response = self.execute_request(request).await?;
        if response.status() != StatusCode::UNAUTHORIZED {
            return Ok(response);
        }

        {
            let state = self.lock_auth();
            if state.generation != generation {
                return Err(Self::session_changed_error());
            }
            if state.access_token.is_none() && state.refresh_token.is_none() {
                return Ok(response);
            }
        }

        let new_token = self
            .refresh_after_unauthorized(token.as_deref(), generation)
            .await?;
        let mut retry = retry_request
            .ok_or_else(|| anyhow::anyhow!("could not retry request after token refresh"))?;
        retry.headers_mut().remove(AUTHORIZATION);
        if let Some(token) = new_token.filter(|token| !token.is_empty()) {
            let mut value = HeaderValue::from_str(&format!("Bearer {token}"))
                .map_err(|_| anyhow::anyhow!("saved access token is not a valid header value"))?;
            value.set_sensitive(true);
            retry.headers_mut().insert(AUTHORIZATION, value);
        }
        let response = self.execute_request(retry).await?;
        if response.status() == StatusCode::UNAUTHORIZED {
            return Err(self.expire_rejected_refreshed_session(generation).await);
        }
        Ok(response)
    }

    fn oauth_error_detail(status: StatusCode, body: Option<&Value>) -> String {
        if let Some(body) = body {
            for key in ["error_description", "message", "error"] {
                if let Some(value) = body
                    .get(key)
                    .and_then(Value::as_str)
                    .map(str::trim)
                    .filter(|value| !value.is_empty())
                {
                    return value.to_string();
                }
            }
        }
        format!("HTTP {status}")
    }

    fn refresh_failure_is_terminal(status: StatusCode, body: Option<&Value>) -> bool {
        if !matches!(
            status,
            StatusCode::BAD_REQUEST | StatusCode::UNAUTHORIZED | StatusCode::FORBIDDEN
        ) {
            return false;
        }
        // Only a confirmed OAuth invalidation may wipe stored credentials.
        // Generic gateway/WAF 401/403 or non-JSON failures must stay retryable.
        matches!(
            body.and_then(|body| body.get("error")).and_then(Value::as_str),
            Some("invalid_grant")
                | Some("invalid_client")
                | Some("unauthorized_client")
                | Some("access_denied")
        )
    }

    /// Performs a token refresh while the caller holds `refresh_lock`.
    async fn perform_refresh(&self) -> Result<()> {
        let (existing_refresh_token, generation) = {
            let mut state = self.lock_auth();
            if state.expired {
                return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
            }
            let Some(refresh_token) = state.refresh_token.clone() else {
                let message = "No refresh token is available.".to_string();
                return Err(self.expire_session(&mut state, message));
            };
            (refresh_token, state.generation)
        };

        let response = self
            .auth_http
            .post(self.url("oauth2/token"))
            .query(&[("app_id", self.app_id.as_str())])
            .form(&[
                ("client_id", self.app_id.as_str()),
                ("client_secret", self.app_secret.as_str()),
                ("refresh_token", existing_refresh_token.as_str()),
                ("grant_type", "refresh_token"),
            ])
            .send()
            .await;

        let response = match response {
            Ok(response) => response,
            Err(err) => {
                let message = format!(
                    "Could not reach Qobuz to refresh the session: {}",
                    sanitize_reqwest_error(err)
                );
                let mut state = self.lock_auth();
                if state.generation != generation {
                    return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
                }
                return Err(self.record_refresh_failure(&mut state, message));
            }
        };

        let status = response.status();
        let body_text = match response.text().await {
            Ok(text) => text,
            Err(err) => {
                let message = format!(
                    "Could not read the token refresh response: {}",
                    sanitize_reqwest_error(err)
                );
                let mut state = self.lock_auth();
                if state.generation != generation {
                    return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
                }
                return Err(self.record_refresh_failure(&mut state, message));
            }
        };
        let body_value: Option<Value> = serde_json::from_str(&body_text).ok();

        if !status.is_success() {
            let detail = Self::oauth_error_detail(status, body_value.as_ref());
            let mut state = self.lock_auth();
            if state.generation != generation {
                return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
            }
            if Self::refresh_failure_is_terminal(status, body_value.as_ref()) {
                let message = format!("Qobuz rejected the session: {detail}");
                return Err(self.expire_session(&mut state, message));
            }
            let message = format!("Could not refresh session: {detail}");
            return Err(self.record_refresh_failure(&mut state, message));
        }

        let Some(body_value) = body_value else {
            let message = "Qobuz returned an invalid token refresh response.".to_string();
            let mut state = self.lock_auth();
            if state.generation != generation {
                return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
            }
            return Err(self.record_refresh_failure(&mut state, message));
        };
        let oauth: OAuthDto = match serde_json::from_value(body_value) {
            Ok(oauth) => oauth,
            Err(_) => {
                let message = "Qobuz returned an invalid token refresh response.".to_string();
                let mut state = self.lock_auth();
                if state.generation != generation {
                    return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
                }
                return Err(self.record_refresh_failure(&mut state, message));
            }
        };

        let Some(new_access_token) = Self::non_empty(oauth.access_token) else {
            let message = "Qobuz did not return a new access token.".to_string();
            let mut state = self.lock_auth();
            if state.generation != generation {
                return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
            }
            return Err(self.record_refresh_failure(&mut state, message));
        };
        let new_refresh_token = Self::non_empty(oauth.refresh_token)
            .unwrap_or(existing_refresh_token);
        let expires_at = Self::expires_at_from_seconds(oauth.expires_in);

        let mut state = self.lock_auth();
        if state.generation != generation || state.expired {
            return Err(AuthRefreshError("Session changed during token refresh.".to_string()).into());
        }
        state.access_token = Some(new_access_token.clone());
        state.refresh_token = Some(new_refresh_token.clone());
        state.expires_at = expires_at;
        state.expired = false;
        state.last_refresh_failure = None;
        state.clear_session();
        drop(state);
        self.notify_auth(AuthEvent::Refreshed {
            token: new_access_token,
            refresh_token: new_refresh_token,
            expires_at: expires_at.unwrap_or(0),
        });
        Ok(())
    }

    // --- Auth ---

    /// NOTE: Qobuz API requires credentials as GET query params — not our choice.
    pub async fn login(&self, email: &str, password: &str) -> Result<OAuthLoginResponse> {
        let ts = Self::ts();
        let mut sign_params: Vec<(&str, String)> = vec![
            ("password", password.to_string()),
            ("username", email.to_string()),
        ];
        let sig = self.request_sig("oauth2login", &mut sign_params, ts);

        let resp = self
            .auth_http
            .get(self.url("oauth2/login"))
            .query(&[
                ("app_id", self.app_id.clone()),
                ("username", email.to_string()),
                ("password", password.to_string()),
                ("request_ts", ts.to_string()),
                ("request_sig", sig),
            ])
            .send()
            .await
            .map_err(sanitize_reqwest_error)?;

        let status = resp.status();
        // The login query string contains the password; never include the URL in errors.
        let text = resp.text().await.map_err(sanitize_reqwest_error)?;
        let body: Value = serde_json::from_str(&text)
            .map_err(|_| anyhow::anyhow!("login failed ({}): invalid response", status))?;
        if !status.is_success() {
            let msg = Self::oauth_error_detail(status, Some(&body));
            bail!("login failed ({}): {}", status, msg);
        }

        let login: OAuthLoginResponse = serde_json::from_value(body)?;
        self.extract_and_store_token(login).await
    }

    pub async fn refresh_oauth_token(&self) -> Result<()> {
        let _refresh_guard = self.refresh_lock.lock().await;
        self.perform_refresh().await
    }

    async fn extract_and_store_token(&self, login: OAuthLoginResponse) -> Result<OAuthLoginResponse> {
        // auth_token = OAuth2 bearer (preferred) or legacy session token
        let token = Self::non_empty(
            login
                .oauth2
                .as_ref()
                .and_then(|o| o.access_token.clone())
                .or_else(|| login.user_auth_token.clone()),
        )
        .ok_or_else(|| anyhow::anyhow!("login response did not contain an access token"))?;
        let refresh_token = Self::non_empty(
            login
                .oauth2
                .as_ref()
                .and_then(|o| o.refresh_token.clone()),
        );
        let expires_at = login
            .oauth2
            .as_ref()
            .and_then(|o| Self::expires_at_from_seconds(o.expires_in));

        let mut state = self.lock_auth();
        state.generation = state.generation.wrapping_add(1);
        state.access_token = Some(token);
        state.refresh_token = refresh_token;
        state.expires_at = expires_at;
        state.expired = false;
        state.last_refresh_failure = None;
        state.clear_session();
        Ok(login)
    }

    /// Start a playback session via POST /session/start.
    /// The returned session_id is required as X-Session-Id when calling /file/url.
    /// Sessions expire; we cache and reuse until 60s before expiry.
    async fn ensure_session(&self) -> Result<()> {
        let _ = self.ensure_valid_auth().await?;
        let _session_guard = self.session_lock.lock().await;
        let _ = self.ensure_valid_auth().await?;
        let (generation, has_playback_session) = {
            let state = self.lock_auth();
            if state.expired {
                return Err(SessionExpiredError(SESSION_EXPIRED_MESSAGE.to_string()).into());
            }
            let valid = matches!(
                (&state.session_id, state.session_expires_at),
                (Some(_), Some(exp)) if Self::ts().saturating_add(60) < exp
            );
            (state.generation, valid)
        };
        if has_playback_session {
            return Ok(());
        }

        let ts = Self::ts();
        let mut sign_params: Vec<(&str, String)> = vec![("profile", "qbz-1".to_string())];
        let sig = self.request_sig("sessionstart", &mut sign_params, ts);

        let resp = self
            .post_request("session/start")
            .query(&[
                ("request_ts", ts.to_string()),
                ("request_sig", sig),
            ])
            .form(&[("profile", "qbz-1")])
            .send()
            .await?;

        let body = Self::check_response(resp).await?;
        let session_id = body["session_id"]
            .as_str()
            .ok_or_else(|| anyhow::anyhow!("session/start: no session_id in response"))?
            .to_string();
        let expires_at = body["expires_at"]
            .as_u64()
            .unwrap_or_else(|| Self::ts().saturating_add(3600));
        let infos = body["infos"].as_str().map(|s| s.to_string());

        let mut state = self.lock_auth();
        if state.generation != generation || state.expired {
            return Err(AuthRefreshError("Session changed while starting playback.".to_string()).into());
        }
        state.session_id = Some(session_id);
        state.session_expires_at = Some(expires_at);
        state.session_infos = infos;
        Ok(())
    }

    // --- User ---

    pub async fn get_user(&self) -> Result<UserDto> {
        let resp = self.get_request("user/get").send().await?;
        let body = Self::check_response(resp).await?;
        let user: UserDto = serde_json::from_value(body["user"].clone())
            .or_else(|_| serde_json::from_value(body.clone()))?;
        Ok(user)
    }

    // --- Track ---

    pub async fn get_track(&self, track_id: i64) -> Result<TrackDto> {
        let resp = self
            .get_request("track/get")
            .query(&[("track_id", track_id.to_string())])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    pub async fn get_track_lyrics(&self, track_id: i64) -> Result<Option<String>> {
        let ts = Self::ts();
        let mut sign_params = vec![("track_id", track_id.to_string())];
        let sig = self.request_sig("track/lyricsUrl", &mut sign_params, ts);

        let resp = self
            .get_request("track/lyricsUrl")
            .query(&[
                ("track_id", track_id.to_string()),
                ("request_ts", ts.to_string()),
                ("request_sig", sig),
            ])
            .send()
            .await?;
        let status = resp.status();
        if status == StatusCode::NOT_FOUND {
            return Ok(None);
        }
        if !status.is_success() {
            bail!("lyrics lookup failed (HTTP {status})");
        }
        let body: Value = resp
            .json()
            .await
            .map_err(|_| anyhow::anyhow!("lyrics lookup returned invalid JSON"))?;
        let doc_url = body
            .get("lyrics_url")
            .and_then(Value::as_str)
            .map(str::trim)
            .unwrap_or("");
        if doc_url.is_empty() {
            return Ok(None);
        }
        if !doc_url.starts_with("https://") {
            bail!("lyrics document URL is not HTTPS");
        }

        let doc_resp = self
            .public_http
            .get(doc_url)
            .send()
            .await
            .map_err(sanitize_reqwest_error)?;
        let status = doc_resp.status();
        if status == StatusCode::NOT_FOUND {
            return Ok(None);
        }
        if !status.is_success() {
            bail!("lyrics document request failed (HTTP {status})");
        }
        let doc: Value = doc_resp
            .json()
            .await
            .map_err(|_| anyhow::anyhow!("lyrics document returned invalid JSON"))?;
        Ok(parse_qobuz_lyrics(&doc))
    }

    pub async fn get_track_url(
        &self,
        track_id: i64,
        format: Format,
    ) -> Result<TrackFileUrlDto> {
        let mut refreshed = false;
        let mut bound_generation: Option<u64> = None;
        loop {
            let (_, generation) = self.ensure_valid_auth().await?;
            if let Some(bound) = bound_generation {
                if generation != bound {
                    return Err(Self::session_changed_error());
                }
            } else {
                bound_generation = Some(generation);
            }
            let generation = bound_generation.unwrap_or(generation);
            self.ensure_session().await?;
            let (session_id, session_infos, token) = {
                let state = self.lock_auth();
                if state.generation != generation {
                    return Err(Self::session_changed_error());
                }
                (
                    state
                        .session_id
                        .clone()
                        .ok_or_else(|| anyhow::anyhow!("no playback session is available"))?,
                    state.session_infos.clone(),
                    state.access_token.clone(),
                )
            };

            let ts = Self::ts();
            let intent = "stream";
            let mut sign_params: Vec<(&str, String)> = vec![
                ("format_id", format.id().to_string()),
                ("intent", intent.to_string()),
                ("track_id", track_id.to_string()),
            ];
            let sig = self.request_sig("fileurl", &mut sign_params, ts);

            let builder = self
                .http
                .get(self.url("file/url"))
                .query(&[
                    ("track_id", track_id.to_string()),
                    ("format_id", format.id().to_string()),
                    ("intent", intent.to_string()),
                    ("request_ts", ts.to_string()),
                    ("request_sig", sig),
                ])
                .header("X-Session-Id", session_id.as_str());
            let request = self.build_authorized_request(builder, token.as_deref())?;
            let response = self.execute_request(request).await?;

            if response.status() == StatusCode::UNAUTHORIZED {
                let no_tokens = {
                    let state = self.lock_auth();
                    if state.generation != generation {
                        return Err(Self::session_changed_error());
                    }
                    state.access_token.is_none() && state.refresh_token.is_none()
                };
                if no_tokens {
                    let err = Self::check_response(response)
                        .await
                        .err()
                        .unwrap_or_else(|| anyhow::anyhow!("HTTP 401: unauthorized"));
                    return Err(err);
                }
                if refreshed {
                    return Err(
                        self.expire_rejected_refreshed_session(generation).await
                    );
                }
                // Refresh clears the playback session; rebuild session/start and
                // the signed file/url request on the next iteration.
                self.refresh_after_unauthorized(token.as_deref(), generation)
                    .await?;
                refreshed = true;
                continue;
            }

            let body = Self::check_response(response).await?;
            let mut url_dto: TrackFileUrlDto = serde_json::from_value(body)?;

            // Unwrap the per-track key: decrypt the CBC-wrapped key using HKDF-derived KEK.
            if let (Some(key_field), Some(infos)) =
                (url_dto.key.clone(), session_infos.as_deref())
            {
                match derive_track_key(infos, &self.app_secret, &key_field) {
                    Ok(track_key) => {
                        url_dto.key = Some(hex::encode(track_key));
                        eprintln!("[key] track key unwrapped OK");
                    }
                    Err(e) => {
                        eprintln!("[key] track key unwrap failed: {e}");
                        url_dto.key = None; // disable decryption rather than play garbage
                    }
                }
            }

            return Ok(url_dto);
        }
    }

    pub async fn get_track_download_url(
        &self,
        track_id: i64,
        format: Format,
    ) -> Result<TrackFileUrlDto> {
        let ts = Self::ts();
        let mut sign_params: Vec<(&str, String)> = vec![
            ("format_id", format.id().to_string()),
            ("intent", "stream".to_string()),
            ("track_id", track_id.to_string()),
        ];
        let sig = self.request_sig("track/getFileUrl", &mut sign_params, ts);

        let resp = self
            .get_request("track/getFileUrl")
            .query(&[
                ("track_id", track_id.to_string()),
                ("format_id", format.id().to_string()),
                ("intent", "stream".to_string()),
                ("request_ts", ts.to_string()),
                ("request_sig", sig),
            ])
            .send()
            .await?;

        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    // --- Album ---

    pub async fn get_album(&self, album_id: &str) -> Result<AlbumDto> {
        const PAGE_LIMIT: u32 = 50;

        let resp = self
            .get_request("album/get")
            .query(&[
                ("album_id", album_id.to_string()),
                ("limit", PAGE_LIMIT.to_string()),
                ("offset", "0".to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        let mut album: AlbumDto = serde_json::from_value(body)?;

        let mut all_items = album
            .tracks
            .as_ref()
            .and_then(|tracks| tracks.items.clone())
            .unwrap_or_default();
        let total = album
            .tracks
            .as_ref()
            .and_then(|tracks| tracks.total)
            .or(album.tracks_count)
            .unwrap_or(all_items.len() as i32)
            .max(all_items.len() as i32);

        let mut offset = all_items.len() as u32;
        while (offset as i32) < total {
            let resp = self
                .get_request("album/get")
                .query(&[
                    ("album_id", album_id.to_string()),
                    ("limit", PAGE_LIMIT.to_string()),
                    ("offset", offset.to_string()),
                ])
                .send()
                .await?;
            let body = Self::check_response(resp).await?;
            let page: AlbumDto = serde_json::from_value(body)?;
            let mut page_items = page
                .tracks
                .and_then(|tracks| tracks.items)
                .unwrap_or_default();
            if page_items.is_empty() {
                bail!(
                    "album catalog incomplete: loaded {} of {} tracks",
                    all_items.len(),
                    total
                );
            }
            all_items.append(&mut page_items);
            offset = all_items.len() as u32;
        }

        album.tracks = Some(TracksWrapper {
            items: Some(all_items),
            total: Some(total),
            offset: Some(0),
            limit: Some(PAGE_LIMIT as i32),
        });

        Ok(album)
    }

    // --- Artist ---

    pub async fn get_artist_page(&self, artist_id: i64) -> Result<Value> {
        let resp = self
            .get_request("artist/page")
            .query(&[("artist_id", artist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_artist_releases_list(
        &self,
        artist_id: i64,
        release_type: &str,
        limit: u32,
        offset: u32,
    ) -> Result<Value> {
        let resp = self
            .get_request("artist/getReleasesList")
            .query(&[
                ("artist_id", artist_id.to_string()),
                ("release_type", release_type.to_string()),
                ("sort", "release_date".to_string()),
                ("order", "desc".to_string()),
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    // --- Browse ---

    pub async fn get_genres(&self) -> Result<Value> {
        let resp = self.get_request("genre/list").send().await?;
        Self::check_response(resp).await
    }

    pub async fn get_featured_albums(
        &self,
        genre_ids: &str,
        kind: &str,
        limit: u32,
        offset: u32,
    ) -> Result<Value> {
        let resp = self
            .get_request("album/getFeatured")
            .query(&[
                ("type", kind.to_string()),
                ("genre_id", genre_ids.to_string()),
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_featured_playlists(
        &self,
        genre_ids: &str,
        kind: &str,
        limit: u32,
        offset: u32,
    ) -> Result<Value> {
        let resp = self
            .get_request("playlist/getFeatured")
            .query(&[
                ("type", kind.to_string()),
                ("genre_ids", genre_ids.to_string()),
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn discover_playlists(
        &self,
        genre_ids: &str,
        tags: &str,
        limit: u32,
        offset: u32,
    ) -> Result<Value> {
        let mut query = vec![
            ("genre_ids", genre_ids.to_string()),
            ("limit", limit.to_string()),
            ("offset", offset.to_string()),
        ];
        if !tags.is_empty() {
            query.push(("tags", tags.to_string()));
        }

        let resp = self
            .get_request("discover/playlists")
            .query(&query)
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn search_playlists(&self, query: &str, limit: u32, offset: u32) -> Result<Value> {
        let resp = self
            .get_request("playlist/search")
            .query(&[
                ("query", query.to_string()),
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_awards(&self, limit: u32, offset: u32) -> Result<Value> {
        let resp = self
            .get_request("award/explore")
            .query(&[
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_award_albums(
        &self,
        award_id: &str,
        genre_ids: &str,
        limit: u32,
        offset: u32,
    ) -> Result<Value> {
        let mut query = vec![
            ("award_id", award_id.to_string()),
            ("limit", limit.to_string()),
            ("offset", offset.to_string()),
        ];
        if !genre_ids.is_empty() {
            query.push(("genre_ids", genre_ids.to_string()));
        }
        let resp = self.get_request("award/getAlbums").query(&query).send().await?;
        Self::check_response(resp).await
    }

    // --- Search ---

    pub async fn search(&self, query: &str, offset: u32, limit: u32) -> Result<SearchCatalogDto> {
        let (tracks_res, albums_res, artists_res) = tokio::join!(
            self.search_tracks(query, offset, limit),
            self.search_albums(query, offset, limit),
            self.search_artists(query, offset, limit),
        );
        // A partial page would advance Qt's shared offset for a failed
        // category and silently lose those results. Retry the whole page.
        let tracks = tracks_res?;
        let albums = albums_res?;
        let artists = artists_res?;
        Ok(SearchCatalogDto {
            query: Some(query.to_string()),
            tracks: Some(tracks),
            albums: Some(albums),
            artists: Some(artists),
            playlists: None,
        })
    }

    pub async fn get_most_popular(
        &self,
        query: &str,
        offset: u32,
        limit: u32,
    ) -> Result<Value> {
        let resp = self
            .get_request("most-popular/get")
            .query(&[
                ("query", query.to_string()),
                ("offset", offset.to_string()),
                ("limit", limit.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_dynamic_suggestions(
        &self,
        limit: u32,
        listened_tracks_ids: Value,
        tracks_to_analyze: Value,
    ) -> Result<Value> {
        let resp = self
            .post_request("dynamic/suggest")
            .json(&serde_json::json!({
                "limit": limit,
                "listened_tracks_ids": listened_tracks_ids,
                "track_to_analysed": tracks_to_analyze,
            }))
            .send()
            .await?;
        Self::check_response(resp).await
    }

    async fn search_tracks(
        &self,
        query: &str,
        offset: u32,
        limit: u32,
    ) -> Result<SearchResultItems<TrackDto>> {
        let resp = self
            .get_request("track/search")
            .query(&[
                ("query", query),
                ("offset", &offset.to_string()),
                ("limit", &limit.to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body["tracks"].clone())?)
    }

    async fn search_albums(
        &self,
        query: &str,
        offset: u32,
        limit: u32,
    ) -> Result<SearchResultItems<AlbumDto>> {
        let resp = self
            .get_request("album/search")
            .query(&[
                ("query", query),
                ("offset", &offset.to_string()),
                ("limit", &limit.to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body["albums"].clone())?)
    }

    async fn search_artists(
        &self,
        query: &str,
        offset: u32,
        limit: u32,
    ) -> Result<SearchResultItems<ArtistDto>> {
        let resp = self
            .get_request("artist/search")
            .query(&[
                ("query", query),
                ("offset", &offset.to_string()),
                ("limit", &limit.to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body["artists"].clone())?)
    }

    // --- Favorites / Library ---

    pub async fn get_user_playlists(&self, offset: u32, limit: u32) -> Result<UserPlaylistsDto> {
        let resp = self
            .get_request("playlist/getUserPlaylists")
            .query(&[
                ("filter", "owner,subscriber"),
                ("offset", &offset.to_string()),
                ("limit", &limit.to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    pub async fn get_playlist(
        &self,
        playlist_id: i64,
        offset: u32,
        limit: u32,
    ) -> Result<PlaylistDto> {
        let resp = self
            .get_request("playlist/get")
            .query(&[
                ("playlist_id", &playlist_id.to_string()),
                ("extra", &"tracks".to_string()),
                ("offset", &offset.to_string()),
                ("limit", &limit.to_string()),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    pub async fn get_playlist_all(&self, playlist_id: i64) -> Result<PlaylistDto> {
        const PAGE_LIMIT: u32 = 500;

        let mut playlist = self.get_playlist(playlist_id, 0, PAGE_LIMIT).await?;

        let mut all_items = playlist
            .tracks
            .as_ref()
            .and_then(|t| t.items.clone())
            .unwrap_or_default();

        let mut total = playlist
            .tracks
            .as_ref()
            .and_then(|t| t.total)
            .or(playlist.tracks_count)
            .unwrap_or(all_items.len() as i32);
        if total < all_items.len() as i32 {
            total = all_items.len() as i32;
        }

        let mut offset = all_items.len() as u32;
        while (offset as i32) < total {
            let page = self.get_playlist(playlist_id, offset, PAGE_LIMIT).await?;
            let mut page_items = page
                .tracks
                .as_ref()
                .and_then(|t| t.items.clone())
                .unwrap_or_default();
            if page_items.is_empty() {
                bail!(
                    "playlist catalog incomplete: loaded {} of {} tracks",
                    all_items.len(),
                    total
                );
            }
            all_items.append(&mut page_items);
            offset = all_items.len() as u32;
        }

        if let Some(tracks) = playlist.tracks.as_mut() {
            tracks.items = Some(all_items);
            tracks.total = Some(total);
            tracks.offset = Some(0);
            tracks.limit = Some(PAGE_LIMIT as i32);
        }

        Ok(playlist)
    }

    /// Fetch all favorite IDs (tracks, albums, artists) in one call.
    pub async fn get_favorite_ids(&self) -> Result<FavIdsDto> {
        let resp = self
            .get_request("favorite/getUserFavoriteIds")
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    /// Batch-fetch tracks by ID via POST /track/getList.
    /// The API rejects batches larger than 50, so we chunk automatically.
    async fn get_tracks_by_ids(&self, ids: &[i64]) -> Result<Vec<TrackDto>> {
        if ids.is_empty() {
            return Ok(vec![]);
        }
        const CHUNK: usize = 50;
        let mut all = Vec::with_capacity(ids.len());
        for chunk in ids.chunks(CHUNK) {
            let resp = self
                .post_request("track/getList")
                .json(&serde_json::json!({ "tracks_id": chunk }))
                .send()
                .await?;
            let body = Self::check_response(resp).await?;
            let items: Vec<TrackDto> =
                serde_json::from_value(body["tracks"]["items"].clone()).unwrap_or_default();
            all.extend(items);
        }
        Ok(all)
    }

    /// Return one favorite-tracks page together with the complete favorite ID
    /// list, so callers do not need to fetch the ID endpoint a second time.
    pub async fn get_fav_tracks(
        &self,
        offset: u32,
        limit: u32,
    ) -> Result<(SearchResultItems<TrackDto>, Vec<i64>)> {
        let ids = self.get_favorite_ids().await?;
        let all_ids = ids.tracks.unwrap_or_default();
        let total = all_ids.len() as i32;
        let page: Vec<i64> = all_ids
            .iter()
            .skip(offset as usize)
            .take(limit as usize)
            .copied()
            .collect();
        let items = self.get_tracks_by_ids(&page).await?;
        Ok((
            SearchResultItems {
                items: Some(items),
                total: Some(total),
                offset: Some(offset as i32),
                limit: Some(limit as i32),
            },
            all_ids,
        ))
    }

    async fn get_favorites(&self, fav_type: &str, limit: u32, offset: u32) -> Result<Value> {
        let ts = Self::ts();
        let mut sign_params: Vec<(&str, String)> = Vec::new();
        let sig = self.request_sig("favorite/getUserFavorites", &mut sign_params, ts);
        let resp = self
            .get_request("favorite/getUserFavorites")
            .query(&[
                ("type", fav_type.to_string()),
                ("limit", limit.to_string()),
                ("offset", offset.to_string()),
                ("request_ts", ts.to_string()),
                ("request_sig", sig),
            ])
            .send()
            .await?;
        Self::check_response(resp).await
    }

    pub async fn get_fav_albums(
        &self,
        offset: u32,
        limit: u32,
    ) -> Result<SearchResultItems<AlbumDto>> {
        // The favorites endpoint already returns complete album summaries,
        // avoiding hundreds of serial /album/get calls for large libraries.
        let body = self.get_favorites("albums", limit, offset).await?;
        Ok(parse_favorite_albums_page(&body, offset, limit))
    }

    pub async fn get_fav_artists(
        &self,
        offset: u32,
        limit: u32,
    ) -> Result<SearchResultItems<FavArtistDto>> {
        let body = self.get_favorites("artists", limit, offset).await?;
        Ok(parse_favorite_artists_page(&body, offset, limit))
    }

    // --- Playlist management ---

    pub async fn create_playlist(&self, name: &str) -> Result<PlaylistDto> {
        let resp = self
            .post_request("playlist/create")
            .form(&[
                ("name", name),
                ("is_public", "false"),
                ("is_collaborative", "false"),
            ])
            .send()
            .await?;
        let body = Self::check_response(resp).await?;
        Ok(serde_json::from_value(body)?)
    }

    pub async fn update_playlist(&self, playlist_id: i64, name: &str) -> Result<()> {
        let resp = self
            .post_request("playlist/update")
            .form(&[
                ("playlist_id", playlist_id.to_string()),
                ("name", name.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn add_track_to_playlist(&self, playlist_id: i64, track_id: i64) -> Result<()> {
        self.add_tracks_to_playlist(playlist_id, &[track_id], true)
            .await
    }

    pub async fn add_tracks_to_playlist(
        &self,
        playlist_id: i64,
        track_ids: &[i64],
        no_duplicate: bool,
    ) -> Result<()> {
        if track_ids.is_empty() {
            return Ok(());
        }
        let ids = track_ids
            .iter()
            .map(|id| id.to_string())
            .collect::<Vec<_>>()
            .join(",");
        let resp = self
            .post_request("playlist/addTracks")
            .form(&[
                ("playlist_id", playlist_id.to_string()),
                ("track_ids", ids),
                ("no_duplicate", no_duplicate.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn delete_playlist(&self, playlist_id: i64) -> Result<()> {
        let resp = self
            .get_request("playlist/delete")
            .query(&[("playlist_id", &playlist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn delete_track_from_playlist(
        &self,
        playlist_id: i64,
        playlist_track_id: i64,
    ) -> Result<()> {
        let resp = self
            .post_request("playlist/deleteTracks")
            .form(&[
                ("playlist_id", playlist_id.to_string()),
                ("playlist_track_ids", playlist_track_id.to_string()),
            ])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn subscribe_playlist(&self, playlist_id: i64) -> Result<()> {
        let resp = self
            .get_request("playlist/subscribe")
            .query(&[("playlist_id", playlist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn unsubscribe_playlist(&self, playlist_id: i64) -> Result<()> {
        let resp = self
            .get_request("playlist/unsubscribe")
            .query(&[("playlist_id", playlist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn add_fav_track(&self, track_id: i64) -> Result<()> {
        let resp = self
            .get_request("favorite/create")
            .query(&[("type", "tracks"), ("track_ids", &track_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn remove_fav_track(&self, track_id: i64) -> Result<()> {
        let resp = self
            .get_request("favorite/delete")
            .query(&[("type", "tracks"), ("track_ids", &track_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn add_fav_album(&self, album_id: &str) -> Result<()> {
        let resp = self
            .get_request("favorite/create")
            .query(&[("type", "albums"), ("album_ids", album_id)])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn remove_fav_album(&self, album_id: &str) -> Result<()> {
        let resp = self
            .get_request("favorite/delete")
            .query(&[("type", "albums"), ("album_ids", album_id)])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn add_fav_artist(&self, artist_id: i64) -> Result<()> {
        let resp = self
            .get_request("favorite/create")
            .query(&[("type", "artists"), ("artist_ids", &artist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }

    pub async fn remove_fav_artist(&self, artist_id: i64) -> Result<()> {
        let resp = self
            .get_request("favorite/delete")
            .query(&[("type", "artists"), ("artist_ids", &artist_id.to_string())])
            .send()
            .await?;
        Self::check_response(resp).await?;
        Ok(())
    }
}

fn format_lrc_timestamp(ms: i64) -> String {
    let ms = ms.max(0);
    let minutes = ms / 60_000;
    let seconds = (ms % 60_000) / 1_000;
    let centis = (ms % 1_000) / 10;
    format!("[{minutes:02}:{seconds:02}.{centis:02}]")
}

fn parse_qobuz_lyrics(doc: &Value) -> Option<String> {
    let lines = doc
        .get("original")
        .and_then(|original| original.get("lines"))
        .and_then(Value::as_array)?;
    let kind = doc
        .get("original")
        .and_then(|original| original.get("type"))
        .and_then(Value::as_str)
        .unwrap_or("")
        .to_ascii_lowercase();
    let synced = kind == "lsync" || kind == "wsync";

    let mut plain_parts: Vec<String> = Vec::new();
    let mut lrc_parts: Vec<String> = Vec::new();
    for raw in lines {
        let Some(line) = raw.as_object() else {
            continue;
        };
        let text = line
            .get("line")
            .and_then(Value::as_str)
            .unwrap_or("")
            .trim();
        let start = line
            .get("start")
            .and_then(|value| value.as_i64().or_else(|| value.as_f64().map(|v| v as i64)));
        let timed = synced && start.is_some();

        if text.is_empty() {
            if timed {
                let ms = start.unwrap_or(0);
                lrc_parts.push(format_lrc_timestamp(ms));
            } else if plain_parts
                .last()
                .is_some_and(|last| !last.is_empty())
            {
                plain_parts.push(String::new());
            }
            continue;
        }
        plain_parts.push(text.to_string());
        if timed {
            let ms = start.unwrap_or(0);
            lrc_parts.push(format!("{}{}", format_lrc_timestamp(ms), text));
        }
    }
    while plain_parts.last().is_some_and(|last| last.is_empty()) {
        plain_parts.pop();
    }

    let plain = plain_parts.join("\n");
    let lrc = lrc_parts.join("\n");
    let text = if !lrc.is_empty() { lrc } else { plain };
    if text.trim().is_empty() {
        None
    } else {
        Some(text)
    }
}

fn parse_favorite_albums_page(
    body: &Value,
    offset: u32,
    limit: u32,
) -> SearchResultItems<AlbumDto> {
    let branch = body.get("albums");
    let raw_items = branch
        .and_then(|b| b.get("items"))
        .and_then(Value::as_array)
        .cloned()
        .unwrap_or_default();
    let items: Vec<AlbumDto> = raw_items
        .into_iter()
        .filter_map(|item| match serde_json::from_value(item) {
            Ok(album) => Some(album),
            Err(err) => {
                eprintln!("[fav] skipping malformed favorite album: {err}");
                None
            }
        })
        .collect();
    let total = branch
        .and_then(|b| b.get("total"))
        .and_then(Value::as_i64)
        .map(|v| v as i32)
        .unwrap_or(items.len() as i32);
    SearchResultItems {
        items: Some(items),
        total: Some(total),
        offset: Some(offset as i32),
        limit: Some(limit as i32),
    }
}

fn parse_favorite_artists_page(
    body: &Value,
    offset: u32,
    limit: u32,
) -> SearchResultItems<FavArtistDto> {
    let branch = body.get("artists");
    let raw_items = branch
        .and_then(|b| b.get("items"))
        .and_then(Value::as_array)
        .cloned()
        .unwrap_or_default();
    let items: Vec<FavArtistDto> = raw_items
        .into_iter()
        .filter_map(|item| {
            let id = item.get("id").and_then(Value::as_i64)?;
            let name_value = item.get("name")?;
            let name = name_value
                .as_str()
                .or_else(|| name_value.get("display").and_then(Value::as_str))
                .or_else(|| name_value.get("name").and_then(Value::as_str))?
                .trim()
                .to_string();
            if name.is_empty() {
                return None;
            }
            let albums_count = item
                .get("albums_count")
                .and_then(Value::as_i64)
                .map(|v| v as i32);
            let image = item
                .get("image")
                .cloned()
                .and_then(|v| serde_json::from_value::<ImageDto>(v).ok());
            Some(FavArtistDto {
                id: Some(id),
                name: Some(name),
                albums_count,
                image,
            })
        })
        .collect();
    let total = branch
        .and_then(|b| b.get("total"))
        .and_then(Value::as_i64)
        .map(|v| v as i32)
        .unwrap_or(items.len() as i32);
    SearchResultItems {
        items: Some(items),
        total: Some(total),
        offset: Some(offset as i32),
        limit: Some(limit as i32),
    }
}

#[cfg(test)]
mod auth_classifier_tests {
    use super::*;

    #[test]
    fn only_confirmed_oauth_errors_are_terminal_refresh_failures() {
        assert!(!QobuzClient::refresh_failure_is_terminal(StatusCode::UNAUTHORIZED, None));
        assert!(!QobuzClient::refresh_failure_is_terminal(
            StatusCode::FORBIDDEN,
            Some(&serde_json::json!({"message": "gateway denied"})),
        ));
        assert!(!QobuzClient::refresh_failure_is_terminal(
            StatusCode::BAD_REQUEST,
            Some(&serde_json::json!({"error": "temporarily_unavailable"})),
        ));
        assert!(QobuzClient::refresh_failure_is_terminal(
            StatusCode::BAD_REQUEST,
            Some(&serde_json::json!({"error": "invalid_grant"})),
        ));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    use std::sync::{Arc as StdArc, Mutex as StdMutex};
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    use tokio::net::TcpListener;
    use tokio::task::JoinHandle;

    #[derive(Debug, Clone)]
    struct MockRequest {
        method: String,
        target: String,
        headers: HashMap<String, String>,
        body: String,
    }

    impl MockRequest {
        fn path(&self) -> &str {
            self.target.split('?').next().unwrap_or(&self.target)
        }

        fn header(&self, name: &str) -> Option<&str> {
            self.headers.get(&name.to_ascii_lowercase()).map(String::as_str)
        }
    }

    struct MockResponse {
        status: u16,
        body: String,
    }

    impl MockResponse {
        fn json(status: u16, body: Value) -> Self {
            Self {
                status,
                body: body.to_string(),
            }
        }
    }

    struct MockServer {
        base_url: String,
        requests: StdArc<StdMutex<Vec<MockRequest>>>,
        task: JoinHandle<()>,
    }

    impl Drop for MockServer {
        fn drop(&mut self) {
            self.task.abort();
        }
    }

    async fn read_request(stream: &mut tokio::net::TcpStream) -> Option<MockRequest> {
        let mut buf = Vec::new();
        let mut chunk = [0u8; 4096];
        let header_end;
        loop {
            let n = stream.read(&mut chunk).await.ok()?;
            if n == 0 {
                return None;
            }
            buf.extend_from_slice(&chunk[..n]);
            if let Some(pos) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
                header_end = pos;
                break;
            }
        }

        let headers_text = String::from_utf8_lossy(&buf[..header_end]).to_string();
        let mut lines = headers_text.split("\r\n");
        let mut first = lines.next()?.split_whitespace();
        let method = first.next()?.to_string();
        let target = first.next()?.to_string();
        let mut headers = HashMap::new();
        for line in lines {
            if let Some((key, value)) = line.split_once(':') {
                headers.insert(key.trim().to_ascii_lowercase(), value.trim().to_string());
            }
        }
        let content_length = headers
            .get("content-length")
            .and_then(|value| value.parse::<usize>().ok())
            .unwrap_or(0);
        let mut body = buf[header_end + 4..].to_vec();
        while body.len() < content_length {
            let n = stream.read(&mut chunk).await.ok()?;
            if n == 0 {
                break;
            }
            body.extend_from_slice(&chunk[..n]);
        }
        body.truncate(content_length);

        Some(MockRequest {
            method,
            target,
            headers,
            body: String::from_utf8_lossy(&body).to_string(),
        })
    }

    async fn start_mock<F>(handler: F) -> MockServer
    where
        F: Fn(&MockRequest, usize) -> MockResponse + Send + Sync + 'static,
    {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let requests = StdArc::new(StdMutex::new(Vec::new()));
        let requests_for_task = requests.clone();
        let handler = StdArc::new(handler);
        let task = tokio::spawn(async move {
            loop {
                let (mut stream, _) = match listener.accept().await {
                    Ok(pair) => pair,
                    Err(_) => break,
                };
                let Some(request) = read_request(&mut stream).await else {
                    continue;
                };
                let index = {
                    let mut list = requests_for_task.lock().unwrap();
                    list.push(request.clone());
                    list.len() - 1
                };
                let response = handler(&request, index);
                let reason = match response.status {
                    200 => "OK",
                    400 => "Bad Request",
                    401 => "Unauthorized",
                    503 => "Service Unavailable",
                    _ => "Error",
                };
                let wire = format!(
                    "HTTP/1.1 {} {}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                    response.status,
                    reason,
                    response.body.len(),
                    response.body
                );
                let _ = stream.write_all(wire.as_bytes()).await;
                let _ = stream.shutdown().await;
            }
        });

        MockServer {
            base_url: format!("http://{}/", addr),
            requests,
            task,
        }
    }

    impl MockServer {
        fn requests(&self) -> Vec<MockRequest> {
            self.requests.lock().unwrap().clone()
        }
    }

    fn collect_events() -> (AuthNotifier, StdArc<StdMutex<Vec<AuthEvent>>>) {
        let events = StdArc::new(StdMutex::new(Vec::new()));
        let sink = events.clone();
        let notifier: AuthNotifier = StdArc::new(move |event| {
            sink.lock().unwrap().push(event);
        });
        (notifier, events)
    }

    fn now() -> u64 {
        SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_secs()
    }

    #[tokio::test]
    async fn refreshes_expired_token_proactively_and_persists_rotation() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({
                    "access_token": "new-access",
                    "refresh_token": "new-refresh",
                    "expires_in": 3600
                }),
            ),
            "/user/get" => MockResponse::json(
                200,
                serde_json::json!({ "user": { "id": 7, "display_name": "Tester" } }),
            ),
            _ => MockResponse::json(404, serde_json::json!({ "message": "not found" })),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() - 10),
        );

        let user = client.get_user().await.unwrap();
        assert_eq!(user.id, Some(7));
        let (token, refresh, expires_at) = client.auth_state();
        assert_eq!(token.as_deref(), Some("new-access"));
        assert_eq!(refresh.as_deref(), Some("new-refresh"));
        assert!(expires_at.unwrap() > now());

        let recorded = server.requests();
        assert_eq!(recorded.len(), 2);
        assert_eq!(recorded[0].method, "POST");
        assert_eq!(recorded[0].path(), "/oauth2/token");
        assert!(recorded[0].body.contains("refresh_token=old-refresh"));
        assert_eq!(recorded[1].path(), "/user/get");
        assert_eq!(
            recorded[1].header("authorization"),
            Some("Bearer new-access")
        );

        let events = events.lock().unwrap();
        assert_eq!(events.len(), 1);
        match &events[0] {
            AuthEvent::Refreshed {
                token,
                refresh_token,
                ..
            } => {
                assert_eq!(token, "new-access");
                assert_eq!(refresh_token, "new-refresh");
            }
            other => panic!("unexpected event: {other:?}"),
        }
    }

    #[tokio::test]
    async fn refresh_response_without_access_token_keeps_old_session() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({ "refresh_token": "unexpected" }),
            ),
            _ => MockResponse::json(200, serde_json::json!({ "user": { "id": 7 } })),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() - 10),
        );

        let err = client.get_user().await.unwrap_err().to_string();
        assert!(err.contains("did not return a new access token"), "{err}");
        let (token, refresh, _) = client.auth_state();
        assert_eq!(token.as_deref(), Some("old-access"));
        assert_eq!(refresh.as_deref(), Some("old-refresh"));
        assert_eq!(server.requests().len(), 1);
        let events = events.lock().unwrap();
        assert_eq!(events.len(), 1);
        assert!(matches!(events[0], AuthEvent::RefreshFailed { .. }));
    }

    #[tokio::test]
    async fn retries_once_on_unauthorized_with_rotated_token() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({
                    "access_token": "fresh-access",
                    "refresh_token": "fresh-refresh",
                    "expires_in": 3600
                }),
            ),
            "/user/get" => {
                if req.header("authorization") == Some("Bearer fresh-access") {
                    MockResponse::json(200, serde_json::json!({ "user": { "id": 9 } }))
                } else {
                    MockResponse::json(401, serde_json::json!({ "message": "unauthorized" }))
                }
            }
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("stale-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() + 3600),
        );

        let user = client.get_user().await.unwrap();
        assert_eq!(user.id, Some(9));

        let recorded = server.requests();
        assert_eq!(recorded.len(), 3);
        assert_eq!(recorded[0].path(), "/user/get");
        assert_eq!(recorded[0].header("authorization"), Some("Bearer stale-access"));
        assert_eq!(recorded[1].path(), "/oauth2/token");
        assert_eq!(recorded[2].path(), "/user/get");
        assert_eq!(
            recorded[2].header("authorization"),
            Some("Bearer fresh-access")
        );
        let events = events.lock().unwrap();
        assert_eq!(events.len(), 1);
        assert!(matches!(events[0], AuthEvent::Refreshed { .. }));
    }

    #[tokio::test]
    async fn second_unauthorized_expires_session_once_without_refresh_loop() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({
                    "access_token": "fresh-access",
                    "refresh_token": "fresh-refresh",
                    "expires_in": 3600
                }),
            ),
            "/user/get" => MockResponse::json(401, serde_json::json!({ "message": "unauthorized" })),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("stale-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() + 3600),
        );

        let err = client.get_user().await.unwrap_err().to_string();
        assert!(err.contains("rejected the refreshed session"), "{err}");
        let (token, refresh, expires_at) = client.auth_state();
        assert!(token.is_none());
        assert!(refresh.is_none());
        assert!(expires_at.is_none());
        assert_eq!(
            server
                .requests()
                .iter()
                .filter(|r| r.path() == "/oauth2/token")
                .count(),
            1
        );

        let request_count = server.requests().len();
        let second_err = client.get_user().await.unwrap_err().to_string();
        assert!(second_err.contains("Session expired"), "{second_err}");
        assert_eq!(server.requests().len(), request_count);

        let events = events.lock().unwrap();
        assert_eq!(events.len(), 2);
        assert!(matches!(events[0], AuthEvent::Refreshed { .. }));
        assert!(matches!(events[1], AuthEvent::Expired { .. }));
    }

    #[tokio::test]
    async fn invalid_grant_clears_tokens_and_notifies_once() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                400,
                serde_json::json!({
                    "error": "invalid_grant",
                    "error_description": "Refresh token expired"
                }),
            ),
            _ => MockResponse::json(200, serde_json::json!({ "user": { "id": 1 } })),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() - 10),
        );

        let err = client.refresh_oauth_token().await.unwrap_err().to_string();
        assert!(err.contains("Refresh token expired"), "{err}");
        let (token, refresh, expires_at) = client.auth_state();
        assert!(token.is_none());
        assert!(refresh.is_none());
        assert!(expires_at.is_none());

        let err = client.get_user().await.unwrap_err().to_string();
        assert!(err.contains("Session expired"), "{err}");
        assert_eq!(server.requests().len(), 1);

        let events = events.lock().unwrap();
        assert_eq!(events.len(), 1);
        match &events[0] {
            AuthEvent::Expired { message } => assert!(message.contains("Refresh token expired")),
            other => panic!("unexpected event: {other:?}"),
        }
    }

    #[tokio::test]
    async fn transient_refresh_failure_keeps_tokens_and_can_retry() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, index| match req.path() {
            "/oauth2/token" => {
                if index == 0 {
                    MockResponse::json(
                        503,
                        serde_json::json!({ "message": "temporarily unavailable" }),
                    )
                } else {
                    MockResponse::json(
                        200,
                        serde_json::json!({
                            "access_token": "recovered-access",
                            "refresh_token": "recovered-refresh",
                            "expires_in": 3600
                        }),
                    )
                }
            }
            "/user/get" => MockResponse::json(200, serde_json::json!({ "user": { "id": 5 } })),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() - 10),
        );

        let err = client.get_user().await.unwrap_err().to_string();
        assert!(err.contains("Could not refresh session"), "{err}");
        let (token, refresh, _) = client.auth_state();
        assert_eq!(token.as_deref(), Some("old-access"));
        assert_eq!(refresh.as_deref(), Some("old-refresh"));

        let user = client.get_user().await.unwrap();
        assert_eq!(user.id, Some(5));
        let (token, refresh, _) = client.auth_state();
        assert_eq!(token.as_deref(), Some("recovered-access"));
        assert_eq!(refresh.as_deref(), Some("recovered-refresh"));

        let events = events.lock().unwrap();
        assert_eq!(events.len(), 2);
        assert!(matches!(events[0], AuthEvent::RefreshFailed { .. }));
        assert!(matches!(events[1], AuthEvent::Refreshed { .. }));
    }

    #[tokio::test]
    async fn refresh_without_rotated_refresh_token_keeps_existing_one() {
        let (notifier, _events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({
                    "access_token": "next-access",
                    "expires_in": 3600
                }),
            ),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("keep-refresh".to_string()),
            Some(now() - 10),
        );

        client.refresh_oauth_token().await.unwrap();
        let (token, refresh, _) = client.auth_state();
        assert_eq!(token.as_deref(), Some("next-access"));
        assert_eq!(refresh.as_deref(), Some("keep-refresh"));
    }

    #[tokio::test]
    async fn logout_during_refresh_wins_over_late_refresh_response() {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let (started_tx, started_rx) = tokio::sync::oneshot::channel();
        let server = tokio::spawn(async move {
            let (mut stream, _) = listener.accept().await.unwrap();
            let request = read_request(&mut stream).await.unwrap();
            assert_eq!(request.path(), "/oauth2/token");
            started_tx.send(()).unwrap();
            tokio::time::sleep(std::time::Duration::from_millis(300)).await;
            let body = serde_json::json!({
                "access_token": "late-access",
                "refresh_token": "late-refresh",
                "expires_in": 3600
            })
            .to_string();
            let wire = format!(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                body.len(),
                body
            );
            let _ = stream.write_all(wire.as_bytes()).await;
            let _ = stream.shutdown().await;
        });
        let (notifier, events) = collect_events();
        let client = QobuzClient::new_for_test(&format!("http://{addr}/"), notifier).unwrap();
        client.set_auth_state(
            Some("old-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() + 3600),
        );

        let (refresh_result, ()) = tokio::join!(
            client.refresh_oauth_token(),
            async {
                started_rx.await.unwrap();
                client.clear_auth_state();
            }
        );
        assert!(refresh_result.is_err());
        let (token, refresh, expires_at) = client.auth_state();
        assert!(token.is_none());
        assert!(refresh.is_none());
        assert!(expires_at.is_none());
        assert!(events.lock().unwrap().is_empty());
        server.await.unwrap();
    }

    #[tokio::test]
    async fn missing_lyrics_404_yields_none() {
        let server = start_mock(|req, _| match req.path() {
            "/track/lyricsUrl" => MockResponse::json(
                404,
                serde_json::json!({ "message": "not found" }),
            ),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let (notifier, _events) = collect_events();
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        assert_eq!(client.get_track_lyrics(42).await.unwrap(), None);
    }

    #[tokio::test]
    async fn lyrics_lookup_server_errors_still_fail() {
        let server = start_mock(|req, _| match req.path() {
            "/track/lyricsUrl" => MockResponse::json(
                503,
                serde_json::json!({ "message": "temporarily unavailable" }),
            ),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let (notifier, _events) = collect_events();
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        let err = client.get_track_lyrics(42).await.unwrap_err().to_string();
        assert!(err.contains("HTTP 503"), "{err}");
    }

    #[tokio::test]
    async fn account_switch_prevents_old_request_retrying_with_new_token() {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let (started_tx, started_rx) = tokio::sync::oneshot::channel();
        let unexpected_requests = StdArc::new(StdMutex::new(0usize));
        let unexpected_for_server = unexpected_requests.clone();
        let server = tokio::spawn(async move {
            let (mut first, _) = listener.accept().await.unwrap();
            let request = read_request(&mut first).await.unwrap();
            assert_eq!(request.path(), "/user/get");
            assert_eq!(request.header("authorization"), Some("Bearer account-a-token"));
            started_tx.send(()).unwrap();
            tokio::time::sleep(std::time::Duration::from_millis(150)).await;
            let body = serde_json::json!({"message": "unauthorized"}).to_string();
            let wire = format!(
                "HTTP/1.1 401 Unauthorized\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                body.len(),
                body
            );
            let _ = first.write_all(wire.as_bytes()).await;
            let _ = first.shutdown().await;

            if let Ok(Ok((mut extra, _))) = tokio::time::timeout(
                std::time::Duration::from_millis(250),
                listener.accept(),
            )
            .await
            {
                *unexpected_for_server.lock().unwrap() += 1;
                let _ = read_request(&mut extra).await;
                let body = serde_json::json!({
                    "access_token": "should-not-happen",
                    "refresh_token": "should-not-happen",
                    "expires_in": 3600,
                    "user": {"id": 1}
                })
                .to_string();
                let wire = format!(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                    body.len(),
                    body
                );
                let _ = extra.write_all(wire.as_bytes()).await;
                let _ = extra.shutdown().await;
            }
        });
        let (notifier, events) = collect_events();
        let client = QobuzClient::new_for_test(&format!("http://{addr}/"), notifier).unwrap();
        client.set_auth_state(
            Some("account-a-token".to_string()),
            Some("account-a-refresh".to_string()),
            Some(now() + 3600),
        );

        let (result, ()) = tokio::join!(
            client.get_user(),
            async {
                started_rx.await.unwrap();
                client.set_auth_state(
                    Some("account-b-token".to_string()),
                    Some("account-b-refresh".to_string()),
                    Some(now() + 3600),
                );
            }
        );
        let err = result.unwrap_err().to_string();
        assert!(err.contains("Session changed"), "{err}");
        assert_eq!(*unexpected_requests.lock().unwrap(), 0);
        let (token, refresh, _) = client.auth_state();
        assert_eq!(token.as_deref(), Some("account-b-token"));
        assert_eq!(refresh.as_deref(), Some("account-b-refresh"));
        assert!(events.lock().unwrap().is_empty());
        server.await.unwrap();
    }

    #[tokio::test]
    async fn slow_request_does_not_block_other_requests() {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let (started_tx, started_rx) = tokio::sync::oneshot::channel();
        let server = tokio::spawn(async move {
            let (mut slow, _) = listener.accept().await.unwrap();
            let slow_request = read_request(&mut slow).await.unwrap();
            assert_eq!(slow_request.path(), "/album/get");
            started_tx.send(()).unwrap();
            let slow_task = tokio::spawn(async move {
                tokio::time::sleep(std::time::Duration::from_millis(400)).await;
                let body = serde_json::json!({"id": "a", "title": "Album"}).to_string();
                let wire = format!(
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                    body.len(),
                    body
                );
                let _ = slow.write_all(wire.as_bytes()).await;
                let _ = slow.shutdown().await;
            });
            let (mut fast, _) = listener.accept().await.unwrap();
            let fast_request = read_request(&mut fast).await.unwrap();
            assert_eq!(fast_request.path(), "/user/get");
            let body = serde_json::json!({"user": {"id": 9}}).to_string();
            let wire = format!(
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                body.len(),
                body
            );
            let _ = fast.write_all(wire.as_bytes()).await;
            let _ = fast.shutdown().await;
            let _ = slow_task.await;
        });
        let (notifier, _events) = collect_events();
        let client = QobuzClient::new_for_test(&format!("http://{addr}/"), notifier).unwrap();

        let (album, fast_result) = tokio::join!(
            client.get_album("a"),
            async {
                started_rx.await.unwrap();
                tokio::time::timeout(
                    std::time::Duration::from_millis(200),
                    client.get_user(),
                )
                .await
            }
        );
        assert!(album.is_ok());
        let user = fast_result
            .expect("fast request completes while slow request is in flight")
            .unwrap();
        assert_eq!(user.id, Some(9));
        server.await.unwrap();
    }

    #[tokio::test]
    async fn login_failure_does_not_leak_password_in_url() {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        drop(listener);
        let (notifier, _events) = collect_events();
        let base_url = format!("http://{}/", addr);
        let client = QobuzClient::new_for_test(&base_url, notifier).unwrap();

        let err = client
            .login("alice@example.com", "super-secret-password")
            .await
            .unwrap_err()
            .to_string();
        assert!(!err.contains("super-secret-password"), "{err}");
        assert!(!err.contains("alice@example.com"), "{err}");
        assert!(!err.contains("http://"), "{err}");
    }

    #[tokio::test]
    async fn file_url_retry_rebuilds_playback_session_after_token_refresh() {
        let (notifier, events) = collect_events();
        let server = start_mock(|req, _| match req.path() {
            "/session/start" => {
                if req.header("authorization") == Some("Bearer fresh-access") {
                    MockResponse::json(200, serde_json::json!({ "session_id": "session-2" }))
                } else {
                    MockResponse::json(200, serde_json::json!({ "session_id": "session-1" }))
                }
            }
            "/file/url" => {
                let fresh = req.header("authorization") == Some("Bearer fresh-access");
                let session = req.header("x-session-id") == Some("session-2");
                if fresh && session {
                    MockResponse::json(
                        200,
                        serde_json::json!({
                            "track_id": 42,
                            "url": "https://example.invalid/audio.flac",
                            "format_id": 6
                        }),
                    )
                } else {
                    MockResponse::json(401, serde_json::json!({ "message": "unauthorized" }))
                }
            }
            "/oauth2/token" => MockResponse::json(
                200,
                serde_json::json!({
                    "access_token": "fresh-access",
                    "refresh_token": "fresh-refresh",
                    "expires_in": 3600
                }),
            ),
            _ => MockResponse::json(404, serde_json::json!({})),
        })
        .await;
        let client = QobuzClient::new_for_test(&server.base_url, notifier).unwrap();
        client.set_auth_state(
            Some("stale-access".to_string()),
            Some("old-refresh".to_string()),
            Some(now() + 3600),
        );

        let url = client.get_track_url(42, Format::Cd).await.unwrap();
        assert_eq!(url.url.as_deref(), Some("https://example.invalid/audio.flac"));

        let recorded = server.requests();
        assert_eq!(
            recorded
                .iter()
                .filter(|r| r.path() == "/oauth2/token")
                .count(),
            1
        );
        assert_eq!(
            recorded
                .iter()
                .filter(|r| r.path() == "/session/start")
                .count(),
            2
        );
        assert_eq!(
            recorded
                .iter()
                .filter(|r| r.path() == "/file/url")
                .count(),
            2
        );
        let final_file_req = recorded
            .iter()
            .rev()
            .find(|r| r.path() == "/file/url")
            .unwrap();
        assert_eq!(final_file_req.header("authorization"), Some("Bearer fresh-access"));
        assert_eq!(final_file_req.header("x-session-id"), Some("session-2"));
        let events = events.lock().unwrap();
        assert_eq!(events.len(), 1);
        assert!(matches!(events[0], AuthEvent::Refreshed { .. }));
    }
}

#[cfg(test)]
mod lyrics_tests {
    use super::*;

    #[test]
    fn parses_line_synced_lyrics_with_blank_markers() {
        let doc = serde_json::json!({
            "original": {
                "type": "lsync",
                "lines": [
                    { "line": "First line", "start": 5780, "end": 8710 },
                    { "line": "", "start": 9000, "end": 9100 },
                    { "line": "Second line", "start": 65250, "end": 68000 }
                ]
            }
        });
        assert_eq!(
            parse_qobuz_lyrics(&doc).as_deref(),
            Some("[00:05.78]First line\n[00:09.00]\n[01:05.25]Second line")
        );
    }

    #[test]
    fn parses_plain_lyrics_and_keeps_verse_breaks() {
        let doc = serde_json::json!({
            "original": {
                "type": "plain",
                "lines": [
                    { "line": "" },
                    { "line": "Verse one" },
                    { "line": "" },
                    { "line": "Verse two" }
                ]
            }
        });
        assert_eq!(
            parse_qobuz_lyrics(&doc).as_deref(),
            Some("Verse one\n\nVerse two")
        );
    }

    #[test]
    fn timestamp_rounding_never_emits_sixty_seconds() {
        let doc = serde_json::json!({
            "original": {
                "type": "lsync",
                "lines": [
                    { "line": "Boundary", "start": 59996, "end": 61000 }
                ]
            }
        });
        assert_eq!(parse_qobuz_lyrics(&doc).as_deref(), Some("[00:59.99]Boundary"));
    }

    #[test]
    fn missing_lyrics_yields_none() {
        assert!(parse_qobuz_lyrics(&serde_json::json!({})).is_none());
        assert!(parse_qobuz_lyrics(&serde_json::json!({
            "original": { "type": "plain", "lines": [] }
        }))
        .is_none());
    }
}

#[cfg(test)]
mod favorites_tests {
    use super::*;

    #[test]
    fn parses_favorite_albums_page_with_award_artist_shape() {
        let body = serde_json::json!({
            "albums": {
                "total": 25,
                "items": [{
                    "id": "abc",
                    "title": "Album",
                    "version": "Deluxe",
                    "artists": [
                        { "id": 1, "name": "Main Artist", "roles": ["main-artist"] }
                    ],
                    "release_date_original": "2021-04-02"
                }]
            }
        });
        let page = parse_favorite_albums_page(&body, 10, 100);
        assert_eq!(page.total, Some(25));
        assert_eq!(page.offset, Some(10));
        let items = page.items.unwrap();
        assert_eq!(items.len(), 1);
        assert_eq!(items[0].title.as_deref(), Some("Album"));
        assert_eq!(items[0].id.as_deref(), Some("abc"));
        assert!(items[0].artists.as_ref().is_some_and(|a| a.len() == 1));
    }

    #[test]
    fn parses_favorite_artists_page_with_display_names() {
        let body = serde_json::json!({
            "artists": {
                "total": 3,
                "items": [
                    { "id": 7, "name": { "display": "Display Artist" }, "albums_count": 4 },
                    { "id": 8, "name": "Plain Artist" }
                ]
            }
        });
        let page = parse_favorite_artists_page(&body, 0, 100);
        assert_eq!(page.total, Some(3));
        let items = page.items.unwrap();
        assert_eq!(items.len(), 2);
        assert_eq!(items[0].name.as_deref(), Some("Display Artist"));
        assert_eq!(items[0].albums_count, Some(4));
        assert_eq!(items[1].name.as_deref(), Some("Plain Artist"));
    }
}
