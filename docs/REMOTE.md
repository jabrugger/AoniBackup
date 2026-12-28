# AoniBackup — Diseño de Gestión Remota de Servidores (`docs/REMOTE.md`)

> **Estado:** **Solo diseño (NO implementado).** Este documento define la arquitectura, el contrato de seguridad, el ciclo de vida y el modelo de amenazas para administrar de forma remota múltiples instancias de AoniBackup ejecutándose en servidores Windows.

---

## 1. Objetivos y Principios No Negociables

El objetivo es supervisar y operar instancias de AoniBackup en servidores distribuidos (oficinas, sucursales, VPS, clientes) manteniendo la simplicidad del servicio local y **reduciendo al mínimo el radio de daño** ante una eventual intrusión en la consola central.

### Invariantes de seguridad (aplicadas por el **agente**, nunca solo por la UI de la consola)

1. **Solo conexiones salientes:** el agente inicia todas las conexiones hacia la consola por **HTTPS (TLS 1.3)**. **No abre ningún puerto entrante** en el servidor, no requiere VPN ni reglas de port forwarding.
2. **Prohibición absoluta de hooks remotos:** la consola **no puede** crear, editar, habilitar ni ejecutar hooks (`pre_backup` / `post_backup`) ni comandos arbitrarios en el servidor. Todo script o comando local se define exclusivamente de forma local por un administrador del servidor.
3. **Prohibición absoluta de destrucción o debilitamiento de retención:** la consola **no puede**:
   - borrar snapshots (`forget` / `delete`),
   - ejecutar purgas destructivas o compactaciones forzadas para descartar datos,
   - desactivar o reducir políticas de retención (`daily_min_days`, `monthly_distinct_keep`, `auto_prune`),
   - desactivar el modo local `append_only`.
4. **Las claves de repositorio nunca salen del servidor:** la **Recovery Key** y las claves maestras cifradas con DPAPI (`CRYPTPROTECT_LOCAL_MACHINE`) permanecen exclusivamente en el servidor. La consola nunca solicita, recibe, almacena ni intermedia contraseñas de repositorio ni contenido de archivos respaldados.
5. **Autonomía total ante desconexión:** si la consola no está disponible o se revoca, el servicio local `AoniBackupService` sigue ejecutando sus tareas programadas, retenciones locales y notificaciones locales sin interrupción.

---

## 2. Arquitectura de Conectividad

```mermaid
flowchart LR
    subgraph ServerA["Servidor A (Windows)"]
        SvcA["AoniBackupService\n(SYSTEM + DB local + DPAPI)"]
        AgentA["Módulo Agente\n(solo saliente)"]
        RepoA[("Repositorios cifrados\n(claves locales)")]
        SvcA --> RepoA
        SvcA --- AgentA
    end

    subgraph ServerB["Servidor B (Windows)"]
        SvcB["AoniBackupService\n(SYSTEM + DB local + DPAPI)"]
        AgentB["Módulo Agente\n(solo saliente)"]
        SvcB --- AgentB
    end

    Console["Consola Central HTTPS\n(TLS 1.3 · cola de órdenes firmadas)"]
    Alerts["Alertas / Watchdog de silencio\n(email / webhook / panel)"]

    AgentA -->|"HTTPS saliente\nheartbeat + eventos + long-poll"| Console
    AgentB -->|"HTTPS saliente\nheartbeat + eventos + long-poll"| Console
    Console --> Alerts
```

### Flujo de comunicación

- **Transporte:** `WinHTTP` nativo en Windows con **TLS 1.3** obligatorio (fallback mínimo TLS 1.2 deshabilitado en modo estricto), verificación estricta de cadena de certificados y *certificate pinning* opcional de la CA privada de la organización.
- **Patrón de consulta (sin puertos entrantes):**
  - `POST /v1/agents/heartbeat` periódico (p. ej., cada 60 s con jitter aleatorio) informando versión, estado del servicio, próxima ejecución, últimas ejecuciones y salud de destinos.
  - `POST /v1/agents/events` en streaming/lote al finalizar o cambiar de estado una corrida (inicio, parcial, error, éxito, advertencia de preflight).
  - **Long-polling** (`GET /v1/agents/commands/next?wait=45s`) o canal HTTPS persistente (HTTP/2 / SSE sobre la misma conexión saliente) para recibir órdenes acotadas con latencia baja en Etapas 2 y 3.
- **Reintentos y buffer local:** si se pierde conexión con la consola, el agente guarda eventos resumidos en una cola acotada en SQLite (sin contenido de archivos ni secretos) y los reenvía en orden con backoff exponencial al reconectar.

---

## 3. Etapas de Implementación

### Etapa 1 — Monitoreo (solo lectura)

El agente **no acepta ninguna orden** que modifique estado ni dispare acciones.

- **Datos reportados por el agente:**
  - Identidad lógica (`agent_id`, `hostname`, etiquetas/grupo, versión de AoniBackup y del motor).
  - Estado del servicio local y marca de último heartbeat.
  - Lista de tareas (nombre, estado habilitada/pausada, programación, último estado, último backup exitoso, cantidad de errores, tamaños agregados respaldado/deduplicado).
  - Resumen de ejecuciones recientes (estado `success` / `partial` / `failed`, duración, `files_ok`, `files_failed`, `bytes`, código/motivo de error **sanitizado sin rutas sensibles opcionalmente**).
  - Salud de destinos (accesible/offline, espacio libre restante, fecha del último `check`).
  - Logs de ejecución **truncados y saneados** (sin variables de entorno ni tokens).
- **Watchdog de silencio (detección de servidores que dejan de reportar):**
  - La consola mantiene un `last_seen_utc` por agente y un umbral configurable (`heartbeat_timeout`, p. ej., 15 min por defecto; configurable por servidor o grupo para equipos que se apagan de noche).
  - Si un agente supera `heartbeat_timeout` sin reportar, la consola genera una alerta **`agent_silent`** (escalable a webhook/email) y marca el servidor como **Sin reporte**.
  - Distingue entre *pausa planificada* (ventana de mantenimiento registrada por el operador) y *silencio inesperado*.
  - Además, alerta por **frescura de backups** (`> 24h`, `> 48h`, sin backup exitoso) aunque el agente siga reportando normalmente.

### Etapa 2 — Acciones acotadas

El agente agrega un receptor de **lista blanca estricta** (`allowlist`). Cualquier acción fuera de esta lista se rechaza y se registra en el log local de auditoría.

| Acción permitida | Efecto en el agente | Restricciones |
|---|---|---|
| `run_task` | Encola una ejecución de una tarea existente (`task_id`) | No permite inyectar rutas, flags, env vars ni hooks; respeta preflight y locks. |
| `cancel_task` | Activa `cancel_flag` en la ejecución activa (`task_id`) | Solo cancela corridas en curso; no toca snapshots previos ni locks activos de otros procesos. |
| `check_destination` | Ejecuta verificación de integridad (`metadata` o `sample <= 10%`) | Solo lectura sobre el repositorio; rate-limited para evitar DoS de I/O. |

- **Idempotencia:** cada orden lleva un `command_id` (UUID v7), `issued_at`, `expires_at` corto (p. ej., 5 min) y `nonce`. El agente descarta órdenes vencidas o repetidas.
- **Resultado:** el agente responde en `POST /v1/agents/commands/{id}/result` con estado (`accepted`, `running`, `completed`, `rejected`, `failed`) y resumen.

### Etapa 3 — Administración acotada

Permite ajustar la configuración operativa desde la consola **sin relajar jamás los invariantes de seguridad**:

- **Permitido remotamente (validado por esquema estricto en el agente):**
  - Crear/editar **exclusiones** (patrones de exclusión de archivos/carpetas).
  - Ajustar **programación** (`Manual`, `Daily`, `Weekly`, `Interval`, `run_if_missed`) y habilitar/pausar tareas.
  - Configurar **notificaciones** (niveles de alerta locales).
  - Crear o modificar **tareas** únicamente seleccionando **destinos ya aprobados localmente** o rutas bajo una lista local permitida (`remote_allowed_roots`), **sin campo `hooks`** y **sin campo `retention`**.
- **Siempre rechazado por el agente (aunque la orden esté válidamente firmada por la consola):**
  - Cualquier campo `pre_backup`, `post_backup`, `hooks`, `command`, `args`, `shell` o `env`.
  - Cualquier reducción en `daily_min_days`, `monthly_distinct_keep` o desactivación de `auto_prune`.
  - Cualquier solicitud de `delete_snapshot`, `forget`, `prune` manual forzado, `unlock --remove-all` o desactivación de `append_only`.
  - Cualquier exportación de `Recovery Key`, credenciales DPAPI, base SQLite completa o contenido de archivos respaldados.
  - Cualquier cambio en la lista local de restricciones del agente (`remote_policy.json` en `%ProgramData%\AoniBackup`, solo editable por `SYSTEM`/`Administrators` locales).

---

## 4. Autenticación, Alta (Enrollment) y Baja (Revocation)

### Autenticación mutua (mTLS + identidad por agente)

- **Identidad de la consola:** certificado TLS válido (CA pública o CA privada fijada por *pinning* en el agente).
- **Identidad del agente:** par de claves **ECDSA P-256** (o Ed25519) generado **localmente en el servidor** (preferentemente protegido con CNG / TPM cuando esté disponible; en cualquier caso bajo `%ProgramData%\AoniBackup\keys` con ACL `SY`/`BA` y DPAPI Machine).
  - La **clave privada del agente nunca sale del servidor**.
  - El agente se autentica con **certificado cliente mTLS** emitido por la CA de la consola **o** firma por solicitud (cabecera `X-Aoni-Signature` sobre método + ruta + timestamp + SHA-256 del cuerpo) si un proxy intermedio termina TLS.
  - Recomendación: **mTLS** como transporte primario y firma de órdenes de la consola (Etapas 2–3) con **clave de comandos independiente** de la clave TLS de transporte.

### Alta (Enrollment)

1. Un administrador en la consola genera un **token de alta de un solo uso**:
   - Aleatorio (≥ 256 bits), vigencia corta (p. ej., 15 minutos), ligado a un grupo/etiqueta y **etapa máxima autorizada** (p. ej., Etapa 1 por defecto).
   - La consola almacena solo el hash SHA-256 del token.
2. En el servidor, un administrador local ejecuta (requiere elevación):
   ```text
   aoni.exe remote-enroll --url https://consola.ejemplo.internal --token <TOKEN> --stage monitor
   ```
   (o desde la GUI elevada, que muestra explícitamente qué permisos remotos quedarán habilitados).
3. El agente genera su par de claves local + CSR (Certificate Signing Request), envía el CSR junto con el token por HTTPS a `POST /v1/enroll`.
4. La consola valida y consume el token (un solo uso), emite el certificado de cliente del agente con `agent_id` único y registra su huella pública.
5. El agente guarda la configuración en `%ProgramData%\AoniBackup\remote.json` (ACL `SY`/`BA`). **La consola nunca puede elevar el nivel de etapa** (`monitor` → `actions` → `admin`) por sí sola: subir de etapa requiere confirmación local del administrador del servidor.

### Rotación y Baja (Revocation)

- **Rotación de certificados:** renovación automática antes del vencimiento (p. ej., certificados de 90 días renovados a los 60 días usando la identidad vigente), sin reemitir tokens de alta.
- **Baja desde la consola:**
  1. Un administrador revoca el `agent_id` (lista de revocación / estado `revoked` inmediato en la consola).
  2. La consola deja de aceptar heartbeats y corta cualquier orden pendiente.
  3. Opcionalmente marca el agente como *retirado* para que el watchdog de silencio deje de alertar por ese equipo.
- **Baja local desde el servidor:**
  ```text
  aoni.exe remote-unenroll
  ```
  Borra inmediatamente la identidad remota, la cola pendiente y detiene la conexión saliente. **Los backups, repositorios, tareas y claves locales permanecen intactos.**

---

## 5. Modelo de Amenazas: ¿Qué pasa si la consola central se compromete?

Se asume el **peor escenario**: un atacante obtiene control total del servidor de la consola, su base de datos y su clave TLS/de órdenes.

### Qué **SÍ** podría hacer el atacante (impacto acotado por diseño)

- **Visibilidad de metadatos:** ver nombres de servidores, nombres de tareas, horarios, tamaños agregados, estados de ejecución, errores saneados y nombres de rutas incluidas en resúmenes (si no se habilitó anonimización de rutas).
- **Falsas alarmas / supresión de alertas:** silenciar notificaciones de la consola o disparar alertas falsas hacia los operadores.
- **En agentes en Etapa 2 (`actions`):** disparar `run_task` innecesarios (consumo de CPU/red/disco), cancelar corridas en curso (`cancel_task`) o lanzar `check_destination` repetidos (mitigado por *rate limiting* local en el agente).
- **En agentes en Etapa 3 (`admin`):** pausar tareas, cambiar horarios a frecuencias inconvenientes o agregar exclusiones amplias que omitan archivos en **futuros** backups (mitigado con auditoría local, alertas locales ante cambios de exclusión/pausa y política local opcional de confirmación).

### Qué **NO** puede hacer el atacante (invariantes forzados en el agente)

- **No puede ejecutar código remoto** en ningún servidor (no existen hooks remotos, comandos remotos ni evals).
- **No puede escalar privilegios** en los servidores Windows (no hay puerto entrante, ni shell, ni acceso a `SYSTEM`).
- **No puede leer el contenido** de ningún archivo ni snapshot respaldado.
- **No puede obtener claves de repositorio** (`Recovery Key` ni DPAPI), porque nunca salen del servidor.
- **No puede borrar backups históricos ni snapshots**, ni ejecutar `forget`/`prune` destructivos, ni debilitar la política de retención local, ni desactivar `append_only`.
- **No puede elevar un agente** de Etapa 1 a Etapa 2/3 ni deshabilitar el archivo local de restricciones.

### Contención y recuperación ante compromiso de la consola

1. **Detener la consola comprometida:** los servidores continúan respaldando localmente con normalidad.
2. **Deshabilitar/desvincular en los servidores** (o bloquear el dominio de la consola en DNS/firewall perimetral): el corte de red es seguro y no afecta los backups.
3. **Revisar auditoría local** (`%ProgramData%\AoniBackup\remote-audit.log` o tabla `remote_audit` en SQLite): inspeccionar toda orden recibida durante la ventana de compromiso (en especial cambios de exclusiones, pausas o cancelaciones en Etapas 2–3).
4. **Emitir nueva CA y nueva clave de comandos** en una consola limpia desde cero y realizar un nuevo *enrollment* de cada agente. **No es necesario rotar las claves de los repositorios** porque nunca estuvieron expuestas en la consola.
5. **Defensa adicional recomendada en Etapa 3:** exigir un **quórum / aprobación de doble firma** (dos administradores distintos o llave hardware FIDO2/Ed25519 offline) para órdenes que pausen tareas o agreguen exclusiones, y opcionalmente mantener una copia inmutable *off-site* / *append-only* real del lado del almacenamiento.

---

## 6. Resumen de Decisiones Pendientes antes de Implementar

1. **Almacenamiento de eventos de consola:** base de datos y tecnología de la consola (fuera del binario Windows del agente).
2. **Nivel máximo permitido por defecto al instalar el agente:** se recomienda **Etapa 1 (Monitoreo)** por defecto, con *opt-in* explícito local para Etapas 2 y 3.
3. **Política de logs remotos:** decidir si se envían rutas completas de archivos fallidos o hashes/nombres base para entornos con datos sensibles.
4. **Alertas independientes:** mantener siempre notificaciones locales (bandeja/webhook local) en cada servidor además de la consola central, para detectar si la consola es comprometida o deja de operar.
