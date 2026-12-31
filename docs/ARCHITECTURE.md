# AoniBackup — Especificación Técnica y Arquitectura (C++20 x64 + Win32)

> **Objetivo:** Aplicación de backup nativa para Windows x64: **ultraliviana (~2,6 MB)**, **muy rápida**, **simple de usar**, **confiable**, **segura** y con licencia **MIT**. Sin runtimes externos, sin drivers de kernel y sin dependencias propietarias.

---

## 1. Métricas y Objetivos de Rendimiento

| Métrica | Valor actual |
|---|---|
| **`AoniBackup.exe` (GUI nativa)** | **~2,63 MB** (Release x64) |
| **`aoni.exe` (CLI / benchmark / check)** | **~0,99 MB** (Release x64) |
| **Arranque en frío** | < 20 ms |
| **Consumo base de RAM** | ~5–10 MB |
| **Drivers / runtimes externos** | Ninguno (0 KB de WebView, .NET, Java o Electron) |

---

## 2. Stack Tecnológico (100% MIT / BSD / CC0 / Dominio Público / Nativo Windows)

| Capa | Tecnología | Licencia | Estado / Motivo |
|---|---|---|---|
| **Lenguaje y compilador** | **C++20 (MSVC x64) + CMake + Ninja** | — | Ejecutables nativos compactos, compilación incremental rápida. |
| **Interfaz gráfica** | **Win32 API + Common Controls v6 + DWM** | Nativo Windows | `ListView` virtual (`LVS_OWNERDATA`), tema Claro/Oscuro nativo (`DwmSetWindowAttribute`), bandeja del sistema, diálogos `IFileOpenDialog`. |
| **Compresión** | **Zstandard (nativo del motor)** | BSD 2-Clause | Compresión automática (`auto`), máxima (`max`) o desactivada (`off`). |
| **Deduplicación y Cifrado de repositorios** | **Motor estándar abierto v2 (`AES-256-CTR + Poly1305`)** | BSD 2-Clause | Chunking por contenido, árboles deduplicados, locks con renovación automática, GC atómico y formato recuperable de forma independiente. |
| **Bóveda y utilidades criptográficas** | **Windows CNG (`bcrypt.dll`) + Credential Manager / DPAPI Machine** | Nativo Windows | Generación/validación de Recovery Key, SHA-256 y bóveda de credenciales del SO. |
| **Estado, tareas y logs** | **SQLite3 (`3.48.0`, amalgamation, WAL)** | Dominio Público | Transaccional, archivo único, resistente a cortes de energía y migraciones idempotentes (`ensure_column`). |
| **Serialización JSON** | **`nlohmann/json` (`v3.12.0`)** | MIT | Header-only para configuración, índices, snapshots y exportación/importación JSON. |
| **Instantáneas de archivos en uso** | **Windows VSS (`vssapi.lib`)** | Nativo Windows | Copias de sombra nativas (`IVssBackupComponents`) con limpieza RAII. |
| **Energía** | **KeepAwake (`SetThreadExecutionState`)** | Nativo Windows | Evita suspensión del sistema durante respaldos activos. |
| **Montaje virtual sin extracción** | **WebDAV local RFC 4918 (`ws2_32`)** | Nativo Windows | Servidor solo lectura en `127.0.0.1` expuesto al Explorador como `\\localhost@<puerto>\aoni`. |
| **Servicio de Windows (modo dual)** | **Windows SCM + Named Pipe + DPAPI Machine (`crypt32`)** | Nativo Windows | Ejecución en Session 0 sin sesión iniciada + VSS automático sin UAC; GUI se conecta por pipe local. |
| **Notificaciones** | **Bandeja Win32 + WinHTTP (`winhttp`)** | Nativo Windows | Avisos de escritorio y alertas HTTP/JSON webhook configurables con **0 KB** de librerías externas. |

---

## 3. Arquitectura de Módulos (`src/` y `tests/`)

### Núcleo (`aoni_core.lib` — `src/core/`)

| Módulo | Responsabilidad |
|---|---|
| `models.hpp` | Tipos compartidos (`RepositoryConfig`, `TaskConfig`, `ScheduleConfig`, `RetentionPolicy`, `HookConfig`, `TaskRunRecord`, `FileEntry`, `SnapshotSummary`, `BackupReport`, `CheckReport`, `RestoreReport`, `ConfigExportBundle`) y helpers UTF-8/UTF-16/tiempo/JSON. |
| `crypto.hpp/.cpp` | CNG AES-256-GCM, PBKDF2-SHA256, generación/validación de **Recovery Key** (`AONI-XXXXX-...`), SHA-256 y almacén de credenciales en Windows Credential Manager / DPAPI Machine. |
| `vss.hpp/.cpp` | Helpers de extracción de raíz de volumen local fijo, detección de elevación y mapeo/validación de rutas VSS (el motor gestiona las copias de sombra nativas vía `--use-fs-snapshot`). |
| `repo.hpp/.cpp` | Adaptador `AoniRepo` sobre el motor de almacenamiento BSD 2-Clause v2 invocado vía `CreateProcessW` (sin `cmd.exe`, clave aislada por variable de entorno): inicialización, verificación, backup con progreso JSON en vivo, etiquetado automático `partial` ante errores o archivos bloqueados, `.aoniignore` por carpeta, lectura en memoria, streaming continuo (`stream_file_bytes`), apertura efímera, restore con fechas/atributos y política de sobrescritura (`Always`/`IfChanged`/`Never`), `diff_snapshots`, `delete_snapshots_and_prune`, `compact`, `check` (total o por muestreo) y guarda local `append_only` (`.aoni-policy.json`). |
| `store.hpp/.cpp` | Persistencia SQLite3 (modo WAL, `busy_timeout`, foreign keys) para repositorios, tareas, historial de ejecuciones, logs, ajustes (`app_settings`) y exportación sin secretos con SHA-256; migraciones idempotentes vía `ensure_column`. |
| `preflight.hpp/.cpp` | Verificaciones previas por destino (accesibilidad, escritura, repositorio inicializado y espacio libre mínimo). |
| `hooks.hpp/.cpp` | Ejecución de hooks Pre/Post-Backup con timeout y soporte de códigos de salida (`0` OK, `2` Parcial, otro error). |
| `retention.hpp/.cpp` | Cálculo de retención: días mínimos diarios + *N* versiones mensuales distintas por `tree_id` real. El snapshot más nuevo nunca se borra, y una tarea que siempre queda parcial conserva además una versión por mes desde la última completa. |
| `scheduler.hpp/.cpp` | Evaluación de programación (`Manual`, `Daily`, `Weekly` con días ISO 1..7, `Interval` en minutos) y ejecución pendiente opcional (`run_if_missed` / *catch-up*). |
| `power.hpp/.cpp` | Guardia RAII `KeepAwake` mediante `SetThreadExecutionState`. |
| `runner.hpp/.cpp` | Orquestador de ejecución de tareas multidestino: hooks pre/post, VSS opcional, aislamiento de fallos por destino, registro de logs, resumen y retención automática. Cada destino se verifica y se purga por separado: uno caído o un archivo bloqueado no frenan a los demás; un post-hook fallido sí suspende la purga de todos. `find_due_tasks` decide qué ejecutar en cada ronda del planificador, incluidos los reintentos de tareas fallidas (5 min, 15 min, 1 h y 3 h). |
| `webdav.hpp/.cpp` | `WebDavMount`: servidor WebDAV RFC 4918 estrictamente solo lectura en `127.0.0.1` (puerto efímero) con árbol `VNode` en memoria y streaming directo de a 2 MiB desde los chunks cifrados. |
| `importers.hpp/.cpp` | Interfaz extensible `ImportProvider`, `ImporterRegistry` con autodetección por contenido/extensión, lector de archivos con autodetección de encoding (UTF-8, UTF-16 LE/BE BOM, CP_ACP) y parser XML liviano propio. |
| `service.hpp/.cpp` | Modo **Servicio de Windows** (`AoniBackupService`): ciclo de vida SCM, traspaso de configuración al cambiar de modo, `ServiceEngine` (scheduler + ejecutor + Named Pipe JSON `\\.\pipe\AoniBackupService`) y `ServiceIpcClient`. |
| `monitor.hpp/.cpp` | Canal de estado de solo lectura para el monitor de bandeja (formato, lectura y decisión de avisos). La ventana está en `src/gui/monitor.cpp`. |
| `notify.hpp/.cpp` | Filtrado por nivel (`Never`, `ErrorsOnly`, `ErrorsAndPartial`, `Always`), persistencia en `app_settings` y envío de webhooks HTTP/JSON vía WinHTTP nativo. |

### Interfaz Gráfica (`AoniBackup.exe` — `src/gui/`), CLI (`aoni.exe` — `src/cli/`) y Tests (`tests/`)

| Archivo | Responsabilidad |
|---|---|
| `src/gui/main.cpp` | Ventana principal (barra superior oscura, barra lateral izquierda, panel de control con tabla de tareas + detalles/historial/logs, vistas `Explorer` y `Destinations`), bandeja del sistema, planificador en segundo plano, atajos y caché en memoria de repositorios abiertos. |
| `src/gui/dashboard.hpp` | Tarjetas KPI con gráficos Donut en GDI+ (antialiasing), barra lateral de estado por fila y sparkline de últimas 14 ejecuciones. |
| `src/gui/dialogs.hpp/.cpp` | Diálogos modales nativos: alta de repositorio (tipos genéricos de almacenamiento), Recovery Key, editor visual de Hooks Pre/Post, editor de tareas (con `+ Nuevo destino` inline y checkbox VSS), asistente de importación con vista previa y asignación de destinos, opciones de restauración (no sobrescribir / actualizar solo si cambió / sobrescribir todo), selectores `IFileOpenDialog` y registro de inicio automático / tema oscuro. |
| `src/gui/theme.hpp` | Paletas Claro/Oscuro (`UiPalette`), integración DWM para barra de título Windows 11 y botones planos `BS_OWNERDRAW` (`Primary`, `Secondary`, `Danger`, `NavTab`, `Ghost`, `SidebarItem`, `SidebarSub`, `TopBarGhost`, `TopBarPrimary`). |
| `src/gui/aoni.rc`, `resource.h`, `AoniBackup.manifest` | Icono multiresolución (`16/32/48/64` DIB + `256` PNG) y manifiesto Common Controls v6 / DPI. |
| `src/cli/main.cpp` | Subcomandos: `bench`, `check [--read-data] [--sample <1..100>]`, `compact [min_dead_pct]`, `append-only <on|off>`, `diff <base> <target>`, `import-preview <archivo>`, `service-install`, `service-uninstall`, `service-start`, `service-stop`, `service-status`, `--service` y `--service-console`. |
| `tests/main.cpp` | Suite de 14 pruebas unitarias y de integración (`aoni_tests.exe`). |
| `installer/AoniBackup.iss` | Script de instalador Windows x64 que genera `dist/AoniBackup-<ver>-Setup.exe` con elección de modo Servicio/Aplicación, motor integrado, `THIRD_PARTY_LICENSES.txt`, accesos directos y desinstalación limpia. |

---

## 4. Formato de Repositorio (Estándar v2 BSD 2-Clause)

Formato abierto, auditado, atómico y recuperable incluso fuera de AoniBackup:

* `config`: configuración cifrada y versión de formato (`2`).
* `data/<hh>/<pack_id>`: contenedores inmutables cifrados con **AES-256-CTR + Poly1305** y comprimidos con **Zstandard**.
* `index/`: índices cifrados de contenido deduplicado.
* `keys/`: claves de acceso cifradas con la contraseña / **Recovery Key**.
* `locks/`: bloqueos compartidos/exclusivos con **renovación automática** gestionados por el motor.
* `snapshots/`: árboles de directorios deduplicados y metadatos de cada snapshot (escala a cientos de miles de archivos).
* `.aoni-policy.json`: guarda opcional **del lado cliente** (`append_only`) para impedir purgas/compactaciones accidentales desde AoniBackup. **Importante:** no constituye una defensa contra ransomware ni contra atacantes con acceso directo al disco.

---

## 5. Pipeline de Backup, VSS y Confiabilidad

1. **Un repositorio unificado por destino** (deduplica incluso entre tareas distintas).
2. **Cifrado siempre activo y transparente:** clave maestra guardada en Windows Credential Manager + **Recovery Key** exportable (`AONI-XXXXX-...`).
3. **Configuración en contexto y nombres genéricos:** cualquier destino (*Disco local / USB*, *Red local SMB / UNC*, *Unidad o carpeta en la nube*) puede crearse inline desde el flujo donde se necesita.
4. **Pipeline multihilo con progreso y cancelación:** lectura, FastCDC, BLAKE3, compresión Zstd y cifrado AES-256-GCM en paralelo; omisión incremental por metadatos; reporte en vivo (`%`, archivos, bytes, MiB/s y archivo actual) vía `ProgressCallback` y cancelación segura con `cancel_flag`.
5. **Tolerancia a archivos en uso (VSS + Partial):**
   * Con elevación y checkbox **VSS** activo, `VssSnapshotSet` crea copias de sombra consistentes para los volúmenes locales fijos involucrados y traduce las rutas de forma transparente; al finalizar o fallar, elimina el snapshot set por RAII.
   * Si se ejecuta sin privilegios de Administrador, cae limpiamente a lectura normal registrando un aviso claro (sin abortar).
   * Los archivos inaccesibles se contabilizan en `files_failed` y marcan la ejecución como **`partial`**.
6. **Multidestino independiente:** verificación previa (preflight) y aislamiento de fallos por destino (un destino offline no impide completar los demás ni crea carpetas fantasma).
7. **Hooks Pre/Post-Backup:** comandos/scripts externos con timeout; código `0` = OK, `2` = Parcial, cualquier otro = error configurable (`cancel_on_error` / `skip_on_error`).
8. **Retención inteligente:** cobertura diaria mínima + *N* versiones mensuales distintas por contenido real (compara `tree_id` y, cuando difiere, confirma vía `diff` sin metadatos para ignorar cambios que solo alteren fechas), sin rotar nunca ante ejecuciones `Partial` o `Failed`. Los enlaces simbólicos se guardan como enlaces sin desreferenciar su destino. La purga requiere que todos los destinos hayan terminado bien y verifica antes la estructura de cada repositorio; además, una vez por semana relee una de 4 partes de los datos de cada destino (cobertura completa cada ~4 semanas de ejecuciones).
   * **Destinos no disponibles:** el respaldo sigue en los demás y la corrida queda anotada como pendiente (`destsync`). Cuando el destino vuelve, se copia con `restic copy` desde otro (antes del siguiente respaldo o cada ~10 min). La etiqueta `pending` se quita recién cuando todos la tienen, salvo en tareas con post-hooks o verificación de archivos.
   * **Recursos compartidos:** cada destino `\\servidor\recurso` admite usuario y contraseña propios (`netshare`); la contraseña se guarda en la bóveda de credenciales, no en la configuración.

---

## 6. Exploración sin Extraer y Montaje Virtual WebDAV

* **Explorador integrado:** repositorio abierto y cacheado en memoria, `ListView` virtual para cientos de miles de entradas, filtro instantáneo, vista previa de texto/código en memoria (*0 escrituras en disco*), doble clic para abrir un único archivo efímero en solo lectura (`%TEMP%\AoniBackup-Open\<uuid>\<nombre>`) y restauración selectiva o completa a carpeta destino.
* **Montaje virtual WebDAV (`WebDavMount`, RFC 4918):**
  * Levanta un servidor 100% local en `127.0.0.1` con puerto efímero asignado por el SO, expuesto al Explorador de Windows como `\\localhost@<puerto>\aoni` (vía WebClient integrado, **sin drivers de kernel**).
  * Métodos soportados: `OPTIONS`, `PROPFIND` (`Depth: 0/1`, `207 Multi-Status`), `HEAD`, `GET` con soporte HTTP `Range` (`206 Partial Content`) y lectura por streaming de 2 MiB directo desde `read_file_bytes(...)`.
  * **Estrictamente solo lectura:** `PUT`, `DELETE`, `MKCOL`, `MOVE`, `COPY`, `LOCK`, etc. devuelven `403 Forbidden`; rutas inexistentes devuelven `404 Not Found`.
  * Permite abrir snapshots provenientes de **otra PC** o de **tareas ya eliminadas** con cualquier aplicación de Windows sin extraer el backup.
  * Al presionar **■ Desmontar** o cerrar AoniBackup, el socket y el montaje se liberan automáticamente.

---

## 7. Interfaz Gráfica (`AoniBackup.exe`)

* **Panel de control nativo (Win32 + GDI+, doble buffer sin parpadeo):**
  * **Barra superior oscura (46 px):** marca `AoniBackup` con acento ámbar, botón **`Servicio`** (`● Servicio activo` en verde cuando corre), toggle **`Inicio automático`** y selector de tema **`Claro / Oscuro`**. La barra de título Windows 11 se fusiona con DWM.
  * **Sidebar izquierda oscura (204 px):** navegación vertical con filtros rápidos (`Panel de tareas` → *Todas*, *Con errores / avisos*, *Sin backup > 48h*, `Explorador`, `Destinos`, `Importar tareas...`, `Exportar config...`).
  * **3 tarjetas KPI con gráficos Donut GDI+ (antialiasing):**
    1. *Tareas activas* y almacenamiento (respaldado vs. escrito deduplicado).
    2. *% Completado* (sin ejecutar, completado, con avisos, en proceso, fallido) con barrita segmentada.
    3. *Frescura / % Sin backup > 48h* (`< 24h`, `24–48h`, `> 48h`, sin respaldo OK).
  * **Tabla moderna de tareas (`NM_CUSTOMDRAW`):** barra lateral de color por fila (verde/ámbar/rojo/gris), columna visual **Últimas ejecuciones** (14 cuadraditos históricos), tamaño, estado coloreado, errores y último exitoso, más barra de acciones y buscador rápido.
  * **Panel inferior dividido:** detalles e historial de ejecuciones de la tarea seleccionada (izquierda) y visor de logs monoespaciado (derecha).
  * **Vistas `Explorador` y `Destinos`:** barra responsiva con `Montar / ■ Desmontar` WebDAV, `Abrir archivo`, restauración selectiva/completa, verificación de integridad (metadatos o muestreo del 10% de bloques), compactación de packs y alta/baja de destinos.
* **Atajos de teclado:** `Ctrl+D` (tema Claro/Oscuro), `Ctrl+F` (buscar en Explorador), `Ctrl+N` (nueva tarea / nuevo destino según la vista), `F5` (actualizar), `F1` (Acerca de).
* **Integración Windows:** icono propio multiresolución, bandeja del sistema (cerrar minimiza al tray), inicio automático con `--minimized` y planificador en segundo plano.

---

## 8. Sistema Extensible de Importadores (`ImportProvider` / `ImporterRegistry`)

Arquitectura pensada para sumar migraciones desde otros programas de backup sin tocar la UI ni el resto del motor:

* **Contrato (`ImportProvider`):** cada proveedor define `id()`, `display_name()`, `file_extensions()`, `detect_confidence(utf8_content, ext_lower)` (`0..100`) y `parse(utf8_content, source_filename) -> ImportResult`.
* **Autodetección de formato y codificación:** `ImporterRegistry::default_registry()` puntúa los proveedores registrados; `read_text_file_auto_utf8()` soporta UTF-8 (con o sin BOM), **UTF-16 LE BOM** (usado por Cobian Backup 11 Gravity), UTF-16 BE BOM y fallback ANSI (`CP_ACP`).
* **Sin efectos secundarios sobre el origen:** nunca modifica ni borra configuraciones de las herramientas originales; evita colisiones de nombres agregando `(importada)` y permite reasignar destinos cifrados de AoniBackup (con auto-coincidencia por ruta y `+ Nuevo destino` inline).
* **Detección automática de carpetas predeterminadas:** `discover_default_sources()` y `best_default_directory()` localizan las rutas habituales de tareas en el equipo (también accesible vía `aoni import-discover`); en la GUI, el selector de importación apunta directamente a la carpeta detectada y ofrece un menú rápido con acceso directo a los archivos encontrados.

### Proveedores implementados

| Proveedor | Formatos | Qué mapea |
|---|---|---|
| **Cobian Reflector** | `.lst` (XML) | Nombre, activa/pausada, `UseVSC`/VSS, orígenes (omite FTP con aviso), destinos originales, exclusiones, programación (diaria/semanal con días/intervalo/manual) y eventos Pre/Post. |
| **Cobian Backup 11 / 10 Gravity** | `.lst` (texto/INI, UTF-16 LE / ANSI) | Bloques `{11//...}` / `{10//...}`: nombre, activa, VSS, orígenes CSV (omite FTP con aviso), destinos, exclusiones, programación y `EXECUTE`/`EXECUTEANDWAIT`. |
| **KLS Backup** | `.bkp`, `.kls`, `.kbp`, `.xml` | Perfiles simples o múltiples: `<General>`, `<BackupItems>` (advierte plugins/Registry/SQL/nube), `<Target>`, `<Filters>`, `<Schedule>` y `<BeforeBackup>`/`<AfterBackup>`. |
| **AoniBackup** | `.json` | Reimportación de bundles exportados desde otra PC, resolviendo etiquetas de destino originales. |

---

## 9. Modo Dual: Aplicación vs. Servicio de Windows (`AoniBackupService`)

AoniBackup puede correr como **aplicación en bandeja** o como **Servicio de Windows nativo**:

* **Base de datos y claves endurecidas (solo `SYSTEM` + `Administrators`):** en modo servicio usa `%ProgramData%\AoniBackup\aoni.db` (SQLite WAL) y **`MachineDpapiCredentialStore`** (`CRYPTPROTECT_LOCAL_MACHINE` en `%ProgramData%\AoniBackup\keys`), con ACLs protegidas **`D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;RC;;;OW)`** y propietario `Administrators`, aplicadas tanto a las carpetas como a los archivos existentes en cada arranque del servicio. Lo que no haya creado un administrador (o sea un enlace) se renombra a `*.no-confiable-*` y nunca se usa.
* **Cambio de modo en ambos sentidos (`modeswitch.hpp/.cpp`):** al instalar o desinstalar el servicio, el modo que entra recibe configuración, historial y claves del que sale. Si la copia del otro lado no cambió desde el último traspaso se reemplaza; si las dos cambiaron se combinan sin borrar nada y la GUI lo avisa.
* **Control seguro por Named Pipe:** la pipe local (`\\.\pipe\AoniBackupService`) restringe acceso exclusivamente a `SYSTEM` + `Administrators` (`D:(A;;GA;;;SY)(A;;GA;;;BA)`). Cuando el servicio está instalado, la GUI solicita elevación automáticamente (evita que usuarios sin privilegios manipulen tareas/hooks o lean claves DPAPI).
* **Monitor en la bandeja sin privilegios (`AoniBackup.exe --monitor`):** lee el estado por un segundo pipe (`\\.\pipe\AoniBackupService.status`) que es de **solo salida** y da lectura a los usuarios interactivos (`D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;FR;;;IU)`). No acepta comandos y publica solo nombres de tareas, porcentaje y resultado: sin rutas, nombres de archivo, claves ni textos de error. Avisa de respaldos fallidos o parciales y de un servicio que deja de responder. "Abrir AoniBackup" pide elevación.
* **Ventana administrativa en modo servicio:** no crea icono de bandeja y al cerrarla el proceso termina. "Abrir archivo" está bloqueado cuando la app corre elevada (hay que restaurar a una carpeta). "Inicio automático" controla el monitor (`HKLM\...\Run\AoniBackupMonitor`) en modo servicio y la app (`HKCU\...\Run\AoniBackup`) en modo aplicación.
* **Gestión integrada:** menú **Servicio** en la barra superior (con elevación UAC puntual hacia `aoni.exe service-*`) y reinicio automático ante fallos configurado en el SCM.

---

## 10. CLI (`aoni.exe`) y Suite de Tests (`aoni_tests.exe`)

### Comandos CLI

```text
aoni bench <carpeta_nueva_o_vacia> <source_dir> [zstd_level]
aoni check <repo_dir> <password> [--read-data] [--sample <1..100>]
aoni compact <repo_dir> <password> [min_dead_pct]
aoni append-only <repo_dir> <password> <on|off>
aoni diff <repo_dir> <password> <base_snap_id> <target_snap_id>
aoni import-preview <file>
aoni import-discover
aoni service-install [account] [password]
aoni service-uninstall
aoni service-start | service-stop | service-status
aoni --service | --service-console
```

### Tests automatizados (14/14)

1. `crypto_and_recovery_key` — AES-256-GCM, PBKDF2 y formato/validación de Recovery Key.
2. `service_security_acls_and_integrity` — ACLs estrictas `SY/BA` (sin `AU`/`WD`/`BU`/`IU`), regresión de archivo bloqueado exclusivo + rango bloqueado (`LockFileEx`) verificando estado `Partial` y etiqueta `partial` en el snapshot, y restauración verificando preservación exacta de fechas (`mtime`).
3. `store_crud_and_export` — SQLite WAL, CRUD, migraciones y exportación sin secretos.
4. `preflight_and_hooks` — validaciones previas y ejecución de hooks (`0` / `2` / error).
5. `retention_policy` — retención diaria mínima + mensuales distintas por `tree_id`.
6. `scheduler` — cálculo de tareas vencidas (diaria, semanal, intervalo).
7. `multi_destination_e2e` — backup multidestino, aislamiento ante destino offline, lectura en memoria, apertura efímera, restore y `check`.
8. `vss_mapping_and_fallback` — extracción de volumen, traducción ida/vuelta de rutas shadow, pass-through UNC y fallback sin elevación.
9. `webdav_readonly_mount` — `OPTIONS`, `PROPFIND`, `GET`, `Range` (`206`), `PUT` (`403`) y `404` sobre un repositorio cifrado real.
10. `importers` — Cobian Reflector XML, Cobian Gravity 11 UTF-16 LE BOM en disco, KLS Backup XML y round-trip de AoniBackup JSON.
11. `service_vault_and_ipc` — `MachineDpapiCredentialStore` (sin texto plano en disco) y ejecución end-to-end de `ServiceEngine` + `ServiceIpcClient` sobre Named Pipe real.
12. `notifications_and_webhook` — matriz de niveles de alerta, persistencia en `app_settings` (excluida del export) y envío POST JSON real vía WinHTTP contra servidor loopback local.
13. `repo_locks_compact_and_sample_check` — consulta de locks y desbloqueo de obsoletos, purga y compactación real de packs, verificación por muestreo (`25%`) y total (`100%`), detección de corrupción de 1 byte en `data/`, y guarda `append_only` persistida.
14. `diff_aoniignore_and_catchup` — exclusiones locales `.aoniignore` anidadas, presets de exclusión, `diff_snapshots` exacto (`+`/`~`/`-`) y regla `run_if_missed` (*catch-up*).
