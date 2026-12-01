use std::collections::HashMap;
use std::sync::Mutex;

use anyhow::{Context, Result, anyhow};
use rand::Rng;

const KEYRING_SERVICE: &str = "AoniBackup";
const RECOVERY_ALPHABET: &[u8] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // Crockford-like, no O/0/I/1

/// Abstraction over secret storage (Windows Credential Manager in production, in-memory in tests).
pub trait CredentialStore: Send + Sync {
    fn set_repo_key(&self, repo_id: &str, key: &str) -> Result<()>;
    fn get_repo_key(&self, repo_id: &str) -> Result<String>;
    fn delete_repo_key(&self, repo_id: &str) -> Result<()>;
}

/// Generates a cryptographically strong, human-readable Recovery Key (256-bit entropy).
/// Format: `AONI-XXXXX-XXXXX-XXXXX-...` (easy to print or store in a password manager).
pub fn generate_recovery_key() -> String {
    let mut raw = [0u8; 32];
    rand::rng().fill_bytes(&mut raw);

    // Encode 32 bytes (256 bits) into 52 base-32 chars (5 bits each, 52*5 = 260 bits).
    let mut chars = Vec::with_capacity(52);
    let mut buffer: u32 = 0;
    let mut bits: u8 = 0;

    for byte in raw {
        buffer = (buffer << 8) | u32::from(byte);
        bits += 8;
        while bits >= 5 {
            bits -= 5;
            let idx = ((buffer >> bits) & 0x1F) as usize;
            chars.push(RECOVERY_ALPHABET[idx] as char);
        }
    }
    if bits > 0 {
        let idx = ((buffer << (5 - bits)) & 0x1F) as usize;
        chars.push(RECOVERY_ALPHABET[idx] as char);
    }

    let mut out = String::from("AONI");
    for chunk in chars.chunks(5) {
        out.push('-');
        for ch in chunk {
            out.push(*ch);
        }
    }
    out
}

/// Native OS credential vault backed by Windows Credential Manager (serialized via Mutex).
pub struct OsCredentialStore {
    lock: Mutex<()>,
}

impl OsCredentialStore {
    pub fn new() -> Self {
        Self {
            lock: Mutex::new(()),
        }
    }

    fn account_name(repo_id: &str) -> String {
        format!("repo:{repo_id}")
    }
}

impl Default for OsCredentialStore {
    fn default() -> Self {
        Self::new()
    }
}

impl CredentialStore for OsCredentialStore {
    fn set_repo_key(&self, repo_id: &str, key: &str) -> Result<()> {
        let _guard = self.lock.lock().map_err(|_| anyhow!("credential lock poisoned"))?;
        let entry = keyring::Entry::new(KEYRING_SERVICE, &Self::account_name(repo_id))
            .context("failed to create OS keyring entry")?;
        entry
            .set_password(key)
            .with_context(|| format!("failed to store key for repo '{repo_id}' in OS keyring"))?;
        Ok(())
    }

    fn get_repo_key(&self, repo_id: &str) -> Result<String> {
        let _guard = self.lock.lock().map_err(|_| anyhow!("credential lock poisoned"))?;
        let entry = keyring::Entry::new(KEYRING_SERVICE, &Self::account_name(repo_id))
            .context("failed to create OS keyring entry")?;
        entry
            .get_password()
            .with_context(|| format!("failed to read key for repo '{repo_id}' from OS keyring"))
    }

    fn delete_repo_key(&self, repo_id: &str) -> Result<()> {
        let _guard = self.lock.lock().map_err(|_| anyhow!("credential lock poisoned"))?;
        let entry = keyring::Entry::new(KEYRING_SERVICE, &Self::account_name(repo_id))
            .context("failed to create OS keyring entry")?;
        match entry.delete_credential() {
            Ok(()) | Err(keyring::Error::NoEntry) => Ok(()),
            Err(e) => Err(e).with_context(|| format!("failed to delete key for repo '{repo_id}'")),
        }
    }
}

/// In-memory credential store for automated tests and ephemeral CLI sessions.
#[derive(Default)]
pub struct MemoryCredentialStore {
    map: Mutex<HashMap<String, String>>,
}

impl MemoryCredentialStore {
    pub fn new() -> Self {
        Self::default()
    }
}

impl CredentialStore for MemoryCredentialStore {
    fn set_repo_key(&self, repo_id: &str, key: &str) -> Result<()> {
        let mut guard = self.map.lock().map_err(|_| anyhow!("memory keyring lock poisoned"))?;
        guard.insert(repo_id.to_string(), key.to_string());
        Ok(())
    }

    fn get_repo_key(&self, repo_id: &str) -> Result<String> {
        let guard = self.map.lock().map_err(|_| anyhow!("memory keyring lock poisoned"))?;
        guard
            .get(repo_id)
            .cloned()
            .ok_or_else(|| anyhow!("key not found for repository '{repo_id}'"))
    }

    fn delete_repo_key(&self, repo_id: &str) -> Result<()> {
        let mut guard = self.map.lock().map_err(|_| anyhow!("memory keyring lock poisoned"))?;
        guard.remove(repo_id);
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovery_key_is_unique_and_formatted() {
        let k1 = generate_recovery_key();
        let k2 = generate_recovery_key();
        assert_ne!(k1, k2);
        assert!(k1.starts_with("AONI-"));
        assert!(k1.len() >= 60);
        // Random body must not contain ambiguous chars (0/1/O/I)
        let body = &k1["AONI-".len()..];
        assert!(!body.contains('0'));
        assert!(!body.contains('1'));
        assert!(!body.contains('O'));
        assert!(!body.contains('I'));
    }

    #[test]
    fn memory_store_roundtrip() {
        let store = MemoryCredentialStore::new();
        store.set_repo_key("r1", "secret-key").unwrap();
        assert_eq!(store.get_repo_key("r1").unwrap(), "secret-key");
        store.delete_repo_key("r1").unwrap();
        assert!(store.get_repo_key("r1").is_err());
    }
}
