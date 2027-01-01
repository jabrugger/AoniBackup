<p align="center">
  <img src="assets/aoni-256.png" width="112" alt="AoniBackup icon">
</p>

<h1 align="center">AoniBackup</h1>

<p align="center">
  Encrypted, deduplicated backups for Windows, with a native interface and the <a href="https://github.com/restic/restic">restic</a> engine.<br>
  <a href="README.md">Español</a> · <a href="https://ideaworks.com.ar/software/aonibackup/">Product page</a> · <a href="CHANGELOG.md">Changelog</a>
</p>

> **Status: Beta (0.2.1-beta).** It backs up and restores, but it has little real-world mileage and service mode has not been tested end to end. Do not use it as the only copy of data you cannot lose. See [limitations](#limitations).

![Task panel with sample data](docs/img/panel.png)

## What it does

- **Backup tasks** with one or more source folders and one or more destinations. Manual, daily, weekly or interval schedules, catch-up of missed runs and retries after 5 min, 15 min, 1 h and 3 h.
- **Destinations:** local or USB disk, network share (SMB/UNC, with its own user and password) or a cloud folder mounted in Windows. If one destination is unavailable the others still run, and the pending copy is completed when it comes back.
- **Encryption and deduplication** using the restic v2 repository format (AES-256, zstd compression).
- **Recovery Key** per destination. It is the repository password: it opens the backups from another PC, with AoniBackup or with `restic`.
- **Open files** through VSS snapshots (needs service mode or administrator rights). Anything that could not be read marks the run as partial.
- **Retention:** 35 daily versions and 6 monthly versions with real changes, configurable. The newest version is never deleted.
- **Verification** of each repository before pruning, a weekly re-read of a quarter of the data, and on-demand checks.
- **Snapshot explorer** with preview, version comparison, full or partial restore and read-only mount (local WebDAV).
- **Hooks** before and after a backup, Windows notifications and webhook.
- **Task import** from Cobian Reflector / Backup 11, KLS Backup and AoniBackup JSON.
- **Two modes:** tray application, or a Windows service that backs up with nobody logged in.

## Screenshots

| Snapshot explorer | Destinations |
|---|---|
| ![Explorer](docs/img/explorador.png) | ![Destinations](docs/img/destinos.png) |

<p align="center"><img src="docs/img/restaurar.png" width="440" alt="Restore dialog"></p>

The interface is in Spanish. All files and names in the screenshots are made up.

## Installation

Requirements: 64-bit Windows 10 or 11.

1. Download `AoniBackup-<version>-Setup.exe` from [Releases](https://github.com/jabrugger/AoniBackup/releases).
2. Compare its SHA-256 with the one published in the release:

```powershell
Get-FileHash .\AoniBackup-0.2.1-beta-Setup.exe -Algorithm SHA256
```

3. Run it. The binaries are not signed, so Windows SmartScreen may warn you.
4. Pick a mode. **Windows service** (*Servicio de Windows*) backs up with nobody logged in and uses VSS without elevation prompts; **Application** (*Modo Aplicación*) runs in your tray. While the project is in Beta, application mode is the better tested one.

The installer ships `restic.exe`; nothing else is needed.

## First backup

1. **Destinos → Nuevo destino** (new destination): choose type and folder. Leave the existing Recovery Key field empty.
2. **Store the Recovery Key away from the PC.** Without the key and without this computer the backups cannot be decrypted, by anyone.
3. **Panel de tareas → Nueva** (new task): sources, destinations and schedule.
4. **Respaldar** (back up now) and check the status and log.
5. **Test a restore** before you rely on it.

## Restoring

**On the same PC:** *Explorador* → pick destination and snapshot → *Restaurar* or *Restaurar todo*. Existing files are not overwritten by default.

**On another PC, or after reinstalling:** install AoniBackup, *Destinos → Nuevo destino*, point it at the backup folder, paste the Recovery Key and restore from *Explorador*.

**Without AoniBackup**, using [restic](https://github.com/restic/restic/releases) (enter the Recovery Key as the password):

```powershell
restic -r D:\Backups\AoniBackup snapshots
```

```powershell
restic -r D:\Backups\AoniBackup restore latest --target C:\Restored
```

## Where things are stored

| | Application mode | Service mode |
|---|---|---|
| Settings and history | `%LOCALAPPDATA%\AoniBackup` | `%ProgramData%\AoniBackup` |
| Keys | Windows Credential Manager | Machine DPAPI (SYSTEM and Administrators only) |

## Limitations

- Windows x64 only. Spanish interface only.
- No S3, SFTP, FTP or cloud APIs: a destination is a folder Windows can open. In service mode, virtual drives mounted in a user session are usually not visible.
- No disk imaging or bare-metal restore; it backs up files and folders.
- The CLI (`aoni.exe`) does not back up or restore. Where it needs a password it takes it as an argument, which stays in shell history.
- *Append-only* mode is a local guard against accidental deletion, **not** ransomware protection: whoever can write to the destination can delete it. Keep an offline copy.
- Unsigned binaries, no automatic updates.
- Not yet validated on real machines: service install, upgrade and mode switching; VSS; network shares; large data sets.
- The remote management in [docs/REMOTE.md](docs/REMOTE.md) is a design only, not implemented.

## Building from source

Needs Visual Studio with the C++ x64 tools (includes CMake and Ninja) and internet access on the first build.

```powershell
./scripts/fetch_engine.ps1
```

```powershell
./build.ps1 -Config Release -RunTests
```

To build the installer with [Inno Setup 7](https://jrsoftware.org/isinfo.php):

```powershell
& "C:\Program Files\Inno Setup 7\ISCC.exe" installer\AoniBackup.iss
```

## More

- [Architecture](docs/ARCHITECTURE.md) (Spanish) · [Roadmap](docs/ROADMAP.md) (Spanish)
- [Security](SECURITY.md) · [Contributing](CONTRIBUTING.md) · [Changelog](CHANGELOG.md)

## License

[MIT](LICENSE) © Jorge Andrés Brugger · [ideaworks](https://ideaworks.com.ar/). Third-party components in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
