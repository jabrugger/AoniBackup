# AoniBackup — Hoja de Ruta (Roadmap)

> Mejoras planificadas para próximas versiones, manteniendo los principios del proyecto: binario nativo liviano, arranque instantáneo, cero dependencias innecesarias, confiabilidad y licencia **MIT**.
>
> Para la arquitectura y las capacidades implementadas actualmente, ver [ARCHITECTURE.md](ARCHITECTURE.md).

---

## 1. Notificaciones y alertas

- **Notificaciones nativas de Windows:** avisos Toast / globo en bandeja ante respaldos `Failed` o `Partial`.
- **Alertas remotas opcionales:** envío configurable por **webhook HTTP/JSON** y correo **SMTP** (especialmente útil en modo Servicio y equipos sin sesión iniciada).
- **Resumen configurable:** elección de nivel de alerta (solo errores, errores y parciales, o todas las ejecuciones).

---

## 2. Salud y concurrencia del repositorio

- **Bloqueos livianos (`locks/`):** coordinación cooperativa para que múltiples equipos puedan respaldar en un mismo repositorio compartido sin interferir con procesos de `prune`.
- **Compactación de packs:** reempaquetado automático o manual de contenedores `.apack` que hayan quedado con alto porcentaje de bloques huérfanos.
- **Verificación parcial periódica:** chequeo aleatorio de un porcentaje configurable de bloques para detectar degradación silenciosa (*bit-rot*) sin leer el repositorio completo cada vez.
- **Modo *append-only* opcional:** protección adicional contra borrado accidental o ransomware desde clientes comprometidos.

---

## 3. Exploración y filtros avanzados

- **Comparador (*diff*) entre dos snapshots:** visualización en el Explorador de archivos agregados, modificados y eliminados entre dos fechas usando los índices y hashes ya cacheados.
- **Presets de exclusiones:** reglas rápidas opcionales para archivos temporales y carpetas del sistema de Windows.
- **Archivos `.aoniignore`:** soporte de exclusiones declaradas por carpeta junto a los datos respaldados.

---

## 4. Ejecución reactiva y control de recursos

- **Respaldo pendiente (*catch-up*):** ejecución automática apenas vuelva a estar accesible un destino removible o de red que no estaba disponible al momento programado.
- **Límite opcional de velocidad y concurrencia:** regulación de ancho de banda/I/O y cantidad de hilos para respaldos grandes en horario de trabajo.

---

## 5. Importadores adicionales

- Ampliación de `ImporterRegistry` con nuevos proveedores `ImportProvider` para otros formatos populares de configuración de respaldos (JSON, XML e INI), manteniendo vista previa, reasignación de destinos y autodetección de codificación.

---

## 6. Distribución e instalación

- **Instalador liviano para Windows x64:** asistente sencillo con elección directa entre **modo Aplicación** (bandeja del usuario) y **modo Servicio de Windows**, accesos directos y desinstalación limpia.
