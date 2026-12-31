# AoniBackup

Aplicación de respaldo nativa para Windows (x64), **muy rápida**, **liviana (~2,6 MB)**, **simple de usar**, **confiable** y **segura**, escrita en **C++20 + Win32** bajo licencia **MIT**.

## Características principales

- **Motor nativo C++20 x64:** pipeline multihilo con progreso en vivo y cancelación, deduplicación por bloques (**FastCDC** + **BLAKE3** SIMD), compresión **Zstandard (`zstd`)** con salto automático de datos incompresibles, y cifrado autenticado **AES-256-GCM** acelerado por hardware vía **Windows CNG (`bcrypt.dll`)**.
- **Credenciales transparentes:** claves guardadas en **Windows Credential Manager** + generación de **Recovery Key** exportable.
- **Archivos en uso (VSS nativo):** soporte de **Volume Shadow Copy Service** (`vssapi.lib`) con limpieza RAII y fallback automático con aviso si no se ejecuta como Administrador.
- **Multidestino con aislamiento de fallos:** discos locales/USB, carpetas de red (SMB/UNC) y unidades/carpetas sincronizadas en la nube, con verificación previa de accesibilidad y espacio libre.
- **Retención inteligente:** cobertura diaria mínima + *N* versiones mensuales **distintas por cambios reales** (`tree_id` BLAKE3), protegiendo siempre ante ejecuciones parciales o fallidas.
- **Hooks Pre/Post-Backup:** editor visual y soporte nativo para scripts externos con códigos de salida (`0` OK, `2` Parcial, error).
- **Exploración sin extraer + Montaje virtual WebDAV:** `ListView` virtual para cientos de miles de archivos, vista previa en memoria (*0 escrituras en disco*), doble clic para abrir archivos efímeros en solo lectura y botón **Montar** (`\\localhost@<puerto>\aoni`, solo lectura, RFC 4918, sin drivers de kernel) para explorar snapshots de esta u otra PC directo en el Explorador de Windows.
- **Importación extensible de tareas:** autodetección e importación con vista previa desde **Cobian Reflector / Backup 11 Gravity** (`.lst`), **KLS Backup** (`.bkp`/`.kls`/`.kbp`/`.xml`) y **AoniBackup** (`.json`), preparada para sumar otros backupers mediante `ImportProvider`.
- **Modo dual (App en bandeja o Servicio de Windows):** instalá `AoniBackupService` para correr respaldos sin sesión iniciada y con **VSS automático sin UAC**, compartiendo base de datos (`%ProgramData%\AoniBackup`) y bóveda DPAPI máquina con la GUI vía Named Pipe en vivo.
- **UI nativa Win32 + GDI+ (Common Controls v6):** barra lateral oscura, 3 tarjetas KPI con gráficos Donut, tabla de tareas con barra de estado e historial visual, panel inferior de detalles/logs, tema **Claro/Oscuro** (`Ctrl+D`), arranque instantáneo (< 20 ms), planificador automático, `KeepAwake`, bandeja del sistema e inicio con Windows.

## Compilación y tests (Windows x64 + Visual Studio)

```powershell
# Compilar en Release:
.\build.ps1

# Compilar y ejecutar las 11 suites de tests:
.\build.ps1 -Config Release -RunTests
```

## CLI (`aoni.exe`)

```text
aoni bench <carpeta_nueva_o_vacia> <source_dir> [zstd_level]
aoni check <repo_dir> <password> [--read-data]
aoni import-preview <file>
aoni service-install [account] [password]
aoni service-uninstall
aoni service-start | service-stop | service-status
```

## Documentación

- [Especificación Técnica y Arquitectura](docs/ARCHITECTURE.md)
- [Hoja de Ruta (Roadmap)](docs/ROADMAP.md)

## Licencia

[MIT](LICENSE)
