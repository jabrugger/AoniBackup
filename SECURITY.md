# Seguridad / Security

[Español](#español) · [English](#english)

## Español

### Informar una vulnerabilidad

No abras un issue público. Usá **Security → Report a vulnerability** en este repositorio. Incluí versión, modo (Aplicación o Servicio), pasos para reproducir e impacto. Es un proyecto mantenido por una persona: no hay plazos de respuesta garantizados.

Solo se corrige la última versión publicada.

### Modelo de seguridad

- Los respaldos van cifrados con el formato de repositorio de restic. La Recovery Key es la contraseña: quien la tenga y acceda al destino puede leer todo.
- Modo Aplicación: las claves quedan en el Administrador de credenciales de tu usuario.
- Modo Servicio: las claves se protegen con DPAPI de máquina y la carpeta de datos es solo para SYSTEM y Administradores. Los hooks corren con la cuenta del servicio (por defecto SYSTEM).
- El montaje WebDAV es de solo lectura y escucha en `127.0.0.1`, **sin autenticación**: mientras está montado, otros procesos o usuarios del mismo equipo que encuentren el puerto pueden leer el snapshot.
- La variable de entorno `AONI_ENGINE_PATH` reemplaza el motor que se ejecuta. Está pensada para desarrollo.
- El modo *append-only* no protege contra quien tenga acceso de escritura al destino.

## English

### Reporting a vulnerability

Please do not open a public issue. Use **Security → Report a vulnerability** on this repository. Include version, mode (application or service), steps to reproduce and impact. This is a one-person project: there is no guaranteed response time.

Only the latest published version receives fixes.

### Security model

- Backups are encrypted with the restic repository format. The Recovery Key is the password: anyone holding it with access to the destination can read everything.
- Application mode: keys are kept in your user's Windows Credential Manager.
- Service mode: keys are protected with machine DPAPI and the data folder is restricted to SYSTEM and Administrators. Hooks run as the service account (SYSTEM by default).
- The WebDAV mount is read-only and listens on `127.0.0.1` **without authentication**: while mounted, other processes or users on the same machine that find the port can read the snapshot.
- The `AONI_ENGINE_PATH` environment variable replaces the engine that gets executed. It is meant for development.
- *Append-only* mode does not protect against anyone with write access to the destination.
