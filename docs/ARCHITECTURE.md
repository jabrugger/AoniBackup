# AoniBackup — Arquitectura y Plan de MVP

> **Objetivo:** Reemplazar Cobian Reflector (y su ecosistema de scripts auxiliares) con una aplicación de backup moderna, **muy rápida**, **simple de usar**, **confiable**, **segura** y con licencia **MIT**.

---

## 1. Principios de Diseño

1. **Velocidad real:** Deduplicación por bloques + compresión **Zstandard (`zstd`)** + escaneo incremental por metadata + salto automático de archivos ya comprimidos. Sin "completas pesadas de los domingos" en 7z.
2. **Simplicidad en la superficie:** Al crear una tarea el usuario solo define **Qué**, **Dónde** y **Cuándo**. La deduplicación, compresión, verificación y retención inteligente funcionan con defaults óptimos desde el primer minuto.
3. **Confiabilidad sin parches:**
   - Sin dependencia del atributo *Archive* de Windows (las tareas nunca interfieren entre sí).
   - Cada snapshot es un árbol completo exacto (incluye borrados sin necesidad de inventarios JSON externos).
   - Una copia parcial o con error **nunca** dispara la purga ni reemplaza versiones sanas verificadas.
4. **Seguridad y cero *vendor lock-in*:**
   - Formato de repositorio estándar compatible con **Restic / Rustic** (abierto, probado y recuperable incluso fuera de AoniBackup).
   - Cifrado autenticado con gestión transparente de credenciales (Windows Credential Manager + clave de recuperación exportable).
   - Los respaldos de configuración nunca exportan contraseñas ni claves privadas.
5. **Licencia MIT:** Todas las dependencias del núcleo y la interfaz utilizan licencias permisivas compatibles (MIT / Apache-2.0 / BSD).

---

## 2. Stack Tecnológico

| Capa | Tecnología | Licencia | Motivo |
|---|---|---|---|
| **Core / Motor / Agente / CLI** | **Rust** (Cargo Workspace) | MIT / Apache-2.0 | Velocidad nativa tipo C++, seguridad de memoria y concurrencia verificada al compilar. |
| **Motor de repositorio** | **`rustic_core`** | MIT / Apache-2.0 | Librería embebida en Rust compatible con formato Restic v2: deduplicación CDC, `zstd`, cifrado autenticado, `forget`/`prune`/`check`, lectura en streaming. |
| **Estado, tareas y logs** | **SQLite** (modo WAL) | Dominio Público | Transaccional, archivo único, resistente a cortes de energía. |
| **Archivos abiertos (Windows)** | **VSS** vía crate `windows` | MIT / Apache-2.0 | Captura consistente de archivos en uso (`AppData`, `Mailboxes`, bases de datos). |
| **Backends remotos (Fase 3)** | **`opendal`** (+ `rclone` opcional) | Apache-2.0 / MIT | S3, Backblaze B2, Cloudflare R2, SFTP, WebDAV, pCloud, Google Drive, OneDrive. |
| **Interfaz gráfica (Desktop)** | **Tauri v2** + TypeScript + React | MIT / Apache-2.0 | Binario liviano (~10–15 MB), usa WebView2 nativo de Windows, bandeja del sistema integrada. |

---

## 3. Arquitectura de Componentes

```mermaid
flowchart LR
    UI["aoni-ui (Tauri v2 + Tray)"] -->|IPC / HTTP Local + Token| AGENT["aoni-agent (Servicio / Agente)"]
    CLI["aoni-cli"] -->|IPC o Directo| AGENT
    AGENT --> CORE["aoni-core (Motor Rust)"]
    CORE --> RUSTIC["rustic_core (CDC + zstd + Cifrado)"]
    CORE --> VSS["Windows VSS"]
    CORE --> HOOKS["Hooks Pre/Post (Exit Codes)"]
    CORE --> DB[("SQLite: Tareas, Logs, Estado")]
    AGENT --> WEBDAV["WebDAV Local Solo Lectura (Z:)"]
    RUSTIC --> D1["Disco Local / USB (E:)"]
    RUSTIC --> D2["Red LAN (SMB / UNC)"]
    RUSTIC --> D3["Unidad Virtual / Nube (P:, S3, SFTP...)"]
```

### Módulos del Workspace

* **`crates/aoni-core`** *(librería)*
  * Modelo de tareas, repositorios, destinos, filtros (rutas, globs, regex, no seguir symlinks por defecto).
  * Integración con `rustic_core`: backup, listado instantáneo de árboles, lectura en streaming de archivos individuales, restauración selectiva/total, `check`, `forget` y `prune`.
  * Motor de **retención inteligente** (diarias mínimas + *N* mensuales distintas por cambios reales).
  * Ejecutor de **hooks Pre-Backup y Post-Backup** con interpretación de códigos de salida (`0` = OK, `2` = Parcial/Aviso, otro = Error).
  * Módulo **VSS** para Windows.
  * Exportación/verificación automática de configuración (reemplazo nativo de paquetes de recuperación manuales).

* **`crates/aoni-agent`** *(demonio en segundo plano)*
  * Planificador (*scheduler*): diario, semanal, mensual, intervalos y recuperación de tareas perdidas (*missed backups*).
  * Cola de ejecución (secuencial o paralela configurable) + prevención de suspensión (*prevent-sleep*) durante backups activos.
  * Verificación previa de cada destino (accesibilidad + espacio libre mínimo) antes de ejecutar.
  * API local segura (Named Pipe o `127.0.0.1` con token) para la UI y el CLI.
  * Servidor **WebDAV local en modo solo lectura** para montar snapshots como unidad virtual (`Z:\`).

* **`crates/aoni-cli`** *(consola)*
  * Ejecutar tareas manualmente, consultar estado, verificar integridad y restaurar en escenarios headless o de emergencia.

* **`apps/aoni-ui`** *(Tauri v2)*
  * Bandeja del sistema (*System Tray*) con estado en vivo y notificaciones.
  * Gestión simple de tareas con presets y opciones avanzadas colapsadas.
  * Historial claro con métricas reales (duración, archivos escaneados, bytes nuevos transferidos, ahorro por deduplicación + `zstd`).
  * **Explorador de Snapshots** unificado: navegar fechas, buscar archivos, previsualizar en memoria, abrir al vuelo con doble clic, montar como unidad `Z:\` o restaurar.

### Nota crítica de Windows: Servicio vs Unidad Virtual (ej. pCloud Drive)

En Windows, unidades virtuales montadas en la sesión del usuario (como `P:\` en pCloud Drive o unidades mapeadas de red) suelen ser invisibles para un Servicio corriendo como `LOCAL SYSTEM`. Para contemplarlo desde el diseño:

1. **Fase 1–2:** `aoni-agent` soportará ejecutarse tanto como **Agente de sesión de usuario** (con acceso directo a unidades virtuales y recursos SMB de la sesión, solicitando elevación para VSS vía servicio auxiliar liviano) como **Servicio de Windows** tradicional.
2. **Fase 3:** Con acceso directo a la nube vía backend remoto (`opendal`/`rclone`), las tareas podrán correr 100% como Servicio desatendido incluso sin sesión abierta ni unidades virtuales montadas.

---

## 4. Reglas de Negocio Clave (basadas en uso real)

### 4.1 Multidestino independiente
Cada tarea puede escribir en **1, 2 o más destinos** (por ejemplo un disco local `E:\Backups`, un recurso de red `\\nas\Backups` y una unidad cloud montada `P:\Backups`).
* Cada destino se valida antes de iniciar (conectividad y espacio disponible).
* Si un destino está temporalmente caído, los demás destinos siguen ejecutándose con normalidad y el fallo queda registrado **sin rotar ni borrar** copias previas del destino afectado.

### 4.2 Política de retención inteligente (Diarias + Mensuales distintas)
Inspirada directamente en la política operativa actual, pero sin duplicar archivos ni depender de scripts externos:
* **Cobertura diaria:** conservar como mínimo `daily_min_days` días (ej. 35 días) de snapshots verificados.
* **Mensuales distintas (`monthly_distinct_keep`, ej. 6 o 24):**
  * Para cada mes `AAAA-MM`, se selecciona el último snapshot completo y verificado.
  * Se compara el **ID del árbol raíz** (`tree_id` criptográfico del snapshot) con la mensual anterior:
    * Si el contenido **no cambió**, no se cuenta como una nueva versión mensual distinta ni se purga una versión anterior más vieja.
    * Si **cambió**, se conserva la versión y solo cuando existan más de *N* versiones mensuales *distintas* verificadas se libera la más antigua.
* **Protección ante ejecuciones parciales o fallidas:**
  * Si un hook Pre-Backup devuelve código `2` (ej. captura parcial de Webserver) o hubo archivos ilegibles, el snapshot se guarda marcado con tag `partial`.
  * Los snapshots `partial` **nunca** reemplazan una mensual verificada y **nunca** disparan `forget`/`prune`.
* **Verificación previa a purga:** no se eliminan snapshots ni bloques huérfanos si la ejecución actual falló o si el destino no pasó la verificación de integridad.

### 4.3 Navegación y apertura sin extraer el backup
Tres niveles complementarios dentro del Explorador de Snapshots:
1. **Vista previa en memoria:** clic en archivos de texto, código, logs, imágenes o PDF → lectura en *streaming* directo desde los chunks del repositorio, sin tocar el disco.
2. **Apertura efímera (doble clic):** reconstruye únicamente ese archivo en una carpeta temporal protegida (solo lectura), lo abre con la app asociada de Windows (Word, Excel, VS Code, etc.) y lo limpia al cerrar.
3. **Montaje virtual (`Z:\`):** un botón levanta el servidor WebDAV local solo lectura para navegar y abrir cualquier archivo del snapshot desde el Explorador de Windows.
4. **Restauración segura:** selectiva (archivos/carpetas) o completa, siempre a carpeta nueva por defecto (protección anti-sobrescritura accidental).

### 4.4 Hooks Pre/Post-Backup y recuperación propia
* Soporte nativo para ejecutar scripts/comandos (PowerShell, BAT, ejecutables) antes y después de la tarea, capturando stdout/stderr en el log y respetando exit codes (`0` OK, `2` Parcial, otro Error).
* **Auto-respaldo de configuración:** genera un paquete liviano con tareas, políticas e historial (sin contraseñas ni claves SSH) con manifiesto SHA-256 y lo replica en los destinos configurados.

---

## 5. Plan de Implementación por Fases

> **Estrategia de validación:** Todas las pruebas de Fase 0 y Fase 1 se ejecutarán contra un destino de pruebas (ej. `E:\AoniBackup-Test`) leyendo carpetas reales en modo solo lectura, **sin tocar ni interferir con Cobian Reflector en producción**.

### Fase 0 — Spike Técnico y Benchmark (1–2 días)
* Inicializar workspace Cargo con licencia MIT.
* Validar `rustic_core` en Windows 10/11:
  * Crear repositorio local con `zstd`.
  * Ejecutar backup real de prueba sobre una carpeta local grande hacia un disco de prueba.
  * Medir tiempo y tamaño de 1.ª ejecución vs 2.ª ejecución incremental (y comparar contra 7z monolítico).
  * Validar lectura de árbol y lectura de un archivo individual en memoria/streaming.

### Fase 1 — MVP Usable (Core + CLI + UI Base)
* **`aoni-core` + SQLite:**
  * CRUD de tareas y repositorios (local, disco externo, SMB/UNC, `P:\`).
  * Filtros de exclusión (rutas, globs, regex, no seguir symlinks).
  * Ejecución multidestino con verificación previa de disponibilidad y espacio.
  * Gestión transparente de clave del repositorio en Windows Credential Manager + exportación de *Recovery Key*.
  * Hooks Pre/Post-Backup con manejo de exit codes (`0`, `2`, error) y soporte de estado `Partial`.
  * Motor de retención **Diarias + N Mensuales distintas** + `prune` y `check` seguros.
* **`aoni-agent` + `aoni-cli`:**
  * Scheduler diario/semanal/intervalo + cola de tareas + prevent-sleep.
  * API local para progreso en tiempo real e historial.
* **`aoni-ui` (Tauri v2):**
  * Dashboard de tareas (ejecutar, pausar/cancelar, ver progreso y estadísticas de ahorro).
  * Alta/edición simple de tareas (modo simple + pestaña avanzada).
  * Historial y visor de logs por ejecución.
  * **Explorador de Snapshots:** navegar árbol por fecha, buscar archivos, **doble clic para abrir archivo sin extraer el backup**, y restaurar selección/completo.

### Fase 2 — Paridad Completa con Cobian + Windows Pro
* Integración nativa con **Windows VSS** para archivos bloqueados (`AppData`, `Mailboxes`, BD locales).
* **Montaje virtual (`Z:\`)** vía WebDAV local + **vista previa integrada en la UI** (texto, código, imágenes, PDF).
* Icono en *System Tray* + modo Servicio de Windows + recuperación de backups perdidos.
* Auto-respaldo automático de configuración de AoniBackup.
* Notificaciones: Windows Toast, Email (SMTP/TLS) y Webhooks (Telegram/Slack/Discord).
* Importador opcional de tareas desde `MainList.lst` de Cobian Reflector.

### Fase 3 — Nube Nativa y Capacidades Avanzadas
* Backends directos vía `opendal` / `rclone` (pCloud API/WebDAV, S3, Backblaze B2, Cloudflare R2, SFTP, Google Drive, OneDrive) sin depender de letras montadas ni sesión abierta.
* Límite de ancho de banda (*throttling*) y prioridad de CPU.
* Snapshots protegidos (*parked*) excluidos de retención.
* Agente/CLI opcional para Linux (ej. respaldar un servidor Linux remoto nativamente conservando permisos/UIDs sin pasar `tar` por Windows).

---

## 6. Decisiones Abiertas antes de Arrancar Fase 0

1. **Granularidad de repositorios en cada destino:**
   - **Opción A (Recomendada): Un repositorio por destino** (ej. `\\nas\backups\AoniBackup` y `P:\Cloud\AoniBackup`), separando las tareas con tags/rutas. *Ventaja:* deduplica incluso **entre tareas distintas** (ej. si un archivo existe en `Documentos` y en `Proyectos`, se guarda una sola vez).
   - **Opción B: Un repositorio por tarea en cada destino.** *Ventaja:* aislamiento total si querés borrar o mover una sola tarea a mano.
2. **Cifrado de repositorios:**
   - **Recomendado:** siempre cifrado (estándar nativo de `rustic_core`), pero **invisible en el uso diario** guardando la clave en *Windows Credential Manager* + generando una **Recovery Key** imprimible/guardable al crear el repositorio.
3. **Framework de UI para Tauri:**
   - **React + TypeScript** (recomendado: ecosistema enorme, componentes de árbol virtualizado muy maduros) vs **Svelte + TypeScript**.
