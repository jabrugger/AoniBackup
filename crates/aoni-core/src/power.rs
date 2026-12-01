/// RAII guard that prevents Windows from going to sleep while a backup is running.
///
/// Uses `SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)`; the display may still
/// turn off. The state is cleared when the guard is dropped (must stay on the same thread).
pub struct KeepAwake {
    _private: (),
}

impl KeepAwake {
    pub fn new() -> Self {
        #[cfg(windows)]
        {
            use windows_sys::Win32::System::Power::{
                ES_CONTINUOUS, ES_SYSTEM_REQUIRED, SetThreadExecutionState,
            };
            // SAFETY: plain Win32 call with constant flags.
            unsafe {
                SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            }
        }
        Self { _private: () }
    }
}

impl Default for KeepAwake {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for KeepAwake {
    fn drop(&mut self) {
        #[cfg(windows)]
        {
            use windows_sys::Win32::System::Power::{ES_CONTINUOUS, SetThreadExecutionState};
            // SAFETY: plain Win32 call restoring default execution state.
            unsafe {
                SetThreadExecutionState(ES_CONTINUOUS);
            }
        }
    }
}
