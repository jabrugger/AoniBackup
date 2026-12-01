use std::path::Path;

use anyhow::Result;
use tray_icon::menu::{Menu, MenuId, MenuItem};
use tray_icon::{Icon, TrayIcon, TrayIconBuilder};

#[cfg(windows)]
const RUN_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Run";
#[cfg(windows)]
const RUN_VALUE: &str = "AoniBackup";

pub fn get_autostart() -> bool {
    #[cfg(windows)]
    {
        use winreg::RegKey;
        use winreg::enums::HKEY_CURRENT_USER;
        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        hkcu.open_subkey(RUN_KEY)
            .ok()
            .and_then(|k| k.get_value::<String, _>(RUN_VALUE).ok())
            .is_some()
    }
    #[cfg(not(windows))]
    {
        false
    }
}

pub fn set_autostart(enabled: bool) -> Result<bool> {
    #[cfg(windows)]
    {
        use winreg::RegKey;
        use winreg::enums::HKEY_CURRENT_USER;
        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        let (key, _) = hkcu.create_subkey(RUN_KEY)?;
        if enabled {
            let exe = std::env::current_exe()?;
            key.set_value(RUN_VALUE, &format!("\"{}\" --minimized", exe.display()))?;
        } else if let Err(e) = key.delete_value(RUN_VALUE) {
            if e.kind() != std::io::ErrorKind::NotFound {
                return Err(e.into());
            }
        }
        Ok(enabled)
    }
    #[cfg(not(windows))]
    {
        let _ = enabled;
        anyhow::bail!("Inicio automático solo disponible en Windows")
    }
}

pub fn open_file_in_os(path: &Path) -> Result<()> {
    let s = path.to_string_lossy().to_string();
    #[cfg(windows)]
    {
        std::process::Command::new("cmd")
            .args(["/C", "start", "", &s])
            .spawn()?;
    }
    #[cfg(not(windows))]
    {
        std::process::Command::new("xdg-open").arg(&s).spawn()?;
    }
    Ok(())
}

/// Generate a crisp circular blue-ring AoniBackup icon in RGBA8 format.
pub fn generate_icon_rgba(size: u32) -> Vec<u8> {
    let mut rgba = vec![0u8; (size * size * 4) as usize];
    let c = (size as f32 - 1.0) * 0.5;
    let r_outer = size as f32 * 0.46;
    let r_ring_outer = size as f32 * 0.30;
    let r_ring_inner = size as f32 * 0.19;

    for y in 0..size {
        for x in 0..size {
            let dx = x as f32 - c;
            let dy = y as f32 - c;
            let dist = (dx * dx + dy * dy).sqrt();
            let idx = ((y * size + x) * 4) as usize;

            if dist <= r_outer {
                // Smooth blue circle background
                let is_ring = dist >= r_ring_inner && dist <= r_ring_outer && !(dx > 0.0 && dy.abs() < size as f32 * 0.09);
                if is_ring {
                    rgba[idx..idx + 4].copy_from_slice(&[248, 250, 252, 255]);
                } else {
                    rgba[idx..idx + 4].copy_from_slice(&[37, 99, 235, 255]);
                }
            } else {
                rgba[idx..idx + 4].copy_from_slice(&[0, 0, 0, 0]);
            }
        }
    }
    rgba
}

pub struct TrayHandle {
    pub _tray: TrayIcon,
    pub show_id: MenuId,
    pub quit_id: MenuId,
}

pub fn create_tray() -> Result<TrayHandle> {
    let show_item = MenuItem::new("Abrir AoniBackup", true, None);
    let quit_item = MenuItem::new("Salir de AoniBackup", true, None);
    let show_id = show_item.id().clone();
    let quit_id = quit_item.id().clone();

    let menu = Menu::new();
    menu.append(&show_item)?;
    menu.append(&quit_item)?;

    let rgba = generate_icon_rgba(32);
    let icon = Icon::from_rgba(rgba, 32, 32)?;

    let tray = TrayIconBuilder::new()
        .with_tooltip("AoniBackup — en espera")
        .with_menu(Box::new(menu))
        .with_icon(icon)
        .build()?;

    Ok(TrayHandle {
        _tray: tray,
        show_id,
        quit_id,
    })
}
