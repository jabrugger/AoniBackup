# AoniBackup — Arquitectura C++20 x64 + Win32

> **Objetivo:** Aplicación de backup nativa para Windows x64: **ultraliviana (~2 MB)**, **muy rápida**, **simple de usar**, **confiable**, **segura** y con licencia **MIT**.

---

## 1. Stack Tecnológico (100% MIT / BSD / Dominio Público / Nativo Windows)

| Capa | Tecnología | Licencia | Motivo |
|---|---|---|---|
| **Lenguaje y compilador** | **C++20 (MSVC x64) + CMake + Ninja** | — | Ejecutable único de ~2–3 MB, `build/` liviano (~50–80 MB), compilación incremental en segundos. |
| **Interfaz gráfica** | **Win32 API + Common Controls v6** | Nativo Windows | Arranque < 20 ms, ~5–10 MB RAM, `ListView` virtual para 100k+ archivos, bandeja nativa, diálogos modernos (`IFileOpenDialog`). |
| **Compresión** | **Zstandard (`zstd`)** | BSD-3 | Mejor relación velocidad/ratio moderna + salto automático de bloques ya comprimidos. |
| **Deduplicación y Hashing** | **FastCDC + BLAKE3** | MIT / CC0 | Chunking por contenido (512 KiB–4 MiB) + hash criptográfico SIMD ultrarrápido. |
| **Cifrado y Credenciales** | **Windows CNG (`bcrypt.dll`) + Credential Manager** | Nativo Windows | **AES-256-GCM** con aceleración AES-NI + PBKDF2-SHA256 + bóveda del SO con **0 KB** de librerías externas. |
| **Estado, tareas y logs** | **SQLite3** (amalgamation, modo WAL) | Dominio Público | Transaccional, archivo único, resistente a cortes de energía. |
| **Windows Pro (Fase 2)** | **VSS** (`vssapi`), **KeepAwake** (`SetThreadExecutionState`), **WebDAV local** | Nativo Windows | Integración directa con APIs de Windows. |

---

## 2. Formato de Repositorio (`AoniRepo v1`)

Formato abierto, simple, atómico y verificable:

* `config.json`: versión de formato (`1`), `repo_id`, `salt` (32 bytes), parámetros KDF (`pbkdf2-sha256`), `zstd_level` y un bloque de verificación cifrado con la clave maestra.
* `packs/<hh>/<pack_id>.apack`: contenedores inmutables de hasta 32 MiB escritos de forma atómica (`*.tmp` → `MoveFileExW`), compuestos por bloques cifrados con **AES-256-GCM** (nonce aleatorio de 96 bits + tag de autenticación de 128 bits).
* `index/<pack_id>.aidx`: índice cifrado con los metadatos de cada chunk del pack (`blake3_hash -> offset, packed_len, raw_len, compressed`).
* `snapshots/<snapshot_id>.asnap`: snapshot cifrado (JSON comprimido con `zstd`) con:
  * `id`, `time_utc`, `hostname`, `task_id`, `task_name`, `tags` (`partial`, `parked`, etc.), `sources`, `stats`.
  * `tree_id`: hash **BLAKE3** determinista del árbol ordenado de archivos/carpetas (permite detectar cambios reales en O(1) para retención mensual distinta).
  * Lista de entradas (`path`, `is_dir`, `size`, `mtime_ns`, `chunks: [blake3_hex...]`).

---

## 3. Reglas de Negocio Clave

1. **Un repositorio unificado por destino** (deduplica incluso entre tareas distintas).
2. **Cifrado siempre activo y transparente** (clave guardada en Windows Credential Manager + **Recovery Key** exportable `AONI-XXXXX-...`).
3. **Configuración en contexto y nombres genéricos:** cualquier destino (*Disco local / USB*, *Red local SMB / UNC*, *Unidad o carpeta en la nube*) se puede crear directamente desde el flujo donde se necesita.
4. **Multidestino independiente:** verificación previa (accesibilidad, escritura, repositorio ya inicializado, espacio libre) y aislamiento de fallos por destino.
5. **Retención inteligente:** días mínimos diarios + *N* mensuales distintas por `tree_id` real, sin duplicar meses sin cambios y sin rotar nunca ante ejecuciones `Partial` o `Failed`.
6. **Exploración y apertura sin extraer el backup:**
   - Repositorio abierto y cacheado en memoria (`OpenedRepo`) para respuesta instantánea.
   - Vista previa de texto/código en memoria (*0 escrituras en disco*).
   - Doble clic para abrir un único archivo efímero en solo lectura con su app asociada.
   - Restauración selectiva o total a carpeta nueva.
