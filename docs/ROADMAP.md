# AoniBackup — Hoja de Ruta (Roadmap)

> Mejoras planificadas para próximas versiones, manteniendo los principios del proyecto: binario nativo liviano, arranque instantáneo, cero dependencias innecesarias, confiabilidad y licencia **MIT**.
>
> Para la arquitectura y las capacidades implementadas actualmente, ver [ARCHITECTURE.md](ARCHITECTURE.md).

---

## 1. Notificaciones y alertas

- **Alertas por correo electrónico (SMTP):** envío opcional vía SMTP con TLS como complemento a las notificaciones de escritorio y webhooks HTTP/JSON ya implementados.
- **Notificaciones por tarea:** posibilidad de sobrescribir la regla global de alertas en tareas individuales.

---

## 2. Exploración y filtros avanzados

- **Comparador (*diff*) entre dos snapshots:** visualización en el Explorador de archivos agregados, modificados y eliminados entre dos fechas usando los índices y hashes ya cacheados.
- **Presets de exclusiones:** reglas rápidas opcionales para archivos temporales y carpetas del sistema de Windows.
- **Archivos `.aoniignore`:** soporte de exclusiones declaradas por carpeta junto a los datos respaldados.

---

## 3. Ejecución reactiva y control de recursos

- **Respaldo pendiente (*catch-up*):** ejecución automática apenas vuelva a estar accesible un destino removible o de red que no estaba disponible al momento programado.
- **Límite opcional de velocidad y concurrencia:** regulación de ancho de banda/I/O y cantidad de hilos para respaldos grandes en horario de trabajo.

---

## 4. Importadores adicionales

- Ampliación de `ImporterRegistry` con nuevos proveedores `ImportProvider` para otros formatos populares de configuración de respaldos (JSON, XML e INI), manteniendo vista previa, reasignación de destinos y autodetección de codificación.

---

## 5. Distribución e instalación

- **Instalador liviano para Windows x64:** asistente sencillo con elección directa entre **modo Aplicación** (bandeja del usuario) y **modo Servicio de Windows**, accesos directos y desinstalación limpia.
