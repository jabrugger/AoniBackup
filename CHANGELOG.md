# Cambios / Changelog

[Español](#español) · [English](#english)

## Español

### 0.2.1-beta (2027-01-01)

- Cancelar un respaldo, una verificación o detener el servicio ya no deja bloqueos en el repositorio, tampoco si el motor murió mientras escribía uno.
- `fetch_engine.ps1` descarga el motor sin usar la API de GitHub, con la misma verificación SHA-256.

### 0.2.0-beta (2026-12-31)

Primera versión pública.

- Diálogo «Acerca de» con versión, licencia y avisos de terceros (`F1`).
- Cada destino se verifica y se purga por separado; uno caído o un archivo bloqueado no frenan a los demás.
- Reintentos de tareas programadas fallidas (5 min, 15 min, 1 h y 3 h).
- Los bloqueos que deja un proceso terminado se liberan y la operación continúa.
- Cambiar entre modo Aplicación y Servicio conserva configuración, historial y claves.
- Verificaciones, purgas y hooks se pueden cancelar; el servicio espera al respaldo en curso al detenerse.
- Seguridad: lo que un usuario estándar deje en `%ProgramData%\AoniBackup` se aparta y no se usa.
- El desinstalador pide una confirmación extra antes de borrar las claves del modo Servicio.
- `aoni bench` solo acepta una carpeta nueva o vacía.
- Documentación reescrita.

### 0.1.x (versiones internas)

- Motor de almacenamiento restic 0.20.0, verificado por SHA-256.
- Tareas con varios destinos, programación, hooks, retención y notificaciones.
- Explorador de snapshots, comparación, restauración y montaje WebDAV de solo lectura.
- VSS, modo Servicio, monitor de bandeja e instalador.
- Importación desde Cobian Reflector, KLS Backup y JSON.
- Cuentas de red por destino y copia pendiente para destinos que vuelven.

## English

### 0.2.1-beta (2027-01-01)

- Cancelling a backup or a check, or stopping the service, no longer leaves locks in the repository, even if the engine died while writing one.
- `fetch_engine.ps1` downloads the engine without the GitHub API, with the same SHA-256 verification.

### 0.2.0-beta (2026-12-31)

First public version.

- About dialog with version, license and third-party notices (`F1`).
- Each destination is verified and pruned on its own; an offline one or a locked file no longer stops the others.
- Failed scheduled tasks are retried (5 min, 15 min, 1 h and 3 h).
- Locks left by a terminated process are released and the operation continues.
- Switching between application and service mode keeps settings, history and keys.
- Checks, pruning and hooks can be cancelled; the service waits for a running backup when stopping.
- Security: anything a standard user leaves in `%ProgramData%\AoniBackup` is moved aside and never used.
- The uninstaller asks again before deleting service mode keys.
- `aoni bench` only accepts a new or empty folder.
- Documentation rewritten.

### 0.1.x (internal versions)

- restic 0.20.0 storage engine, verified by SHA-256.
- Multi-destination tasks, scheduling, hooks, retention and notifications.
- Snapshot explorer, diff, restore and read-only WebDAV mount.
- VSS, service mode, tray monitor and installer.
- Import from Cobian Reflector, KLS Backup and JSON.
- Per-destination network accounts and catch-up copies.
