//! OS keyring storage for the saved Qobuz session.
//!
//! Credentials are stored as one JSON payload in the platform credential store:
//! Secret Service on Linux, Keychain on macOS, Credential Manager on Windows.

use keyring::{Entry, Error as KeyringError};
use serde::{Deserialize, Serialize};

const SERVICE: &str = "qobuz-qt";
const ACCOUNT: &str = "auth";

#[derive(Debug, Serialize, Deserialize)]
pub struct StoredAuth {
    pub token: String,
    pub refresh_token: String,
    pub expires_at: u64,
}

pub enum LoadedAuth {
    NotFound,
    Found(StoredAuth),
}

pub enum LoadAuthResult {
    Ok(LoadedAuth),
    Error(String),
}

fn entry() -> Result<Entry, String> {
    Entry::new(SERVICE, ACCOUNT).map_err(|err| err.to_string())
}

pub fn store(token: &str, refresh_token: &str, expires_at: u64) -> Result<(), String> {
    if token.trim().is_empty() && refresh_token.trim().is_empty() {
        return Err("no session tokens to save".to_string());
    }
    let payload = StoredAuth {
        token: token.to_string(),
        refresh_token: refresh_token.to_string(),
        expires_at,
    };
    let json = serde_json::to_string(&payload).map_err(|err| err.to_string())?;
    entry()?.set_password(&json).map_err(|err| err.to_string())
}

pub fn load() -> LoadAuthResult {
    let entry = match entry() {
        Ok(entry) => entry,
        Err(err) => return LoadAuthResult::Error(err),
    };
    match entry.get_password() {
        Ok(json) => match serde_json::from_str::<StoredAuth>(&json) {
            Ok(stored) => LoadAuthResult::Ok(LoadedAuth::Found(stored)),
            Err(_) => LoadAuthResult::Error("stored session data is invalid".to_string()),
        },
        Err(KeyringError::NoEntry) => LoadAuthResult::Ok(LoadedAuth::NotFound),
        Err(err) => LoadAuthResult::Error(err.to_string()),
    }
}

pub fn delete() -> Result<(), String> {
    let entry = entry()?;
    match entry.delete_credential() {
        Ok(()) | Err(KeyringError::NoEntry) => Ok(()),
        Err(err) => Err(err.to_string()),
    }
}
