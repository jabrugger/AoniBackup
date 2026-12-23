# AoniBackup — Hoja de Ruta (Roadmap)

> Mejoras planificadas para próximas versiones, manteniendo los principios del proyecto: binario nativo liviano, arranque instantáneo, cero dependencias innecesarias, confiabilidad y licencia **MIT**.
>
> Para la arquitectura y las capacidades implementadas actualmente, ver [ARCHITECTURE.md](ARCHITECTURE.md).

---

## 1. Notificaciones y alertas

- **Alertas por correo electrónico (SMTP):** envío opcional vía SMTP con TLS como complemento a las notificaciones de escritorio y webhooks HTTP/JSON ya implementados.
- **Notificaciones por tarea:** posibilidad de sobrescribir la regla global de alertas en tareas individuales.

---

## 2. Control de recursos y concurrencia avanzada

- **Límite opcional de velocidad y concurrencia:** regulación de ancho de banda/I/O y cantidad de hilos para respaldos grandes en horario de trabajo.
- **Detección activa de reconexión de destino:** disparador inmediato en segundo plano cuando vuelve a montarse un disco externo o carpeta de red con ejecuciones pendientes.

---

## 3. Importadores adicionales

- Ampliación de `ImporterRegistry` con nuevos proveedores `ImportProvider` para otros formatos populares de configuración de respaldos (JSON, XML e INI), manteniendo vista previa, reasignación de destinos y autodetección de codificación.

---

## 4. Distribución e instalación

- **Instalador liviano para Windows x64:** asistente sencillo con elección directa entre **modo Aplicación** (bandeja del usuario) y **modo Servicio de Windows**, accesos directos y desinstalación limpia.
