<p align="center">
  <img src="assets/aoni-256.png" width="112" alt="Icono de AoniBackup">
</p>

<h1 align="center">AoniBackup</h1>

<p align="center">
  Copias de seguridad cifradas y deduplicadas para Windows, con interfaz nativa y motor <a href="https://github.com/restic/restic">restic</a>.<br>
  <a href="README.en.md">English</a> · <a href="https://ideaworks.com.ar/software/aonibackup/">Ficha del programa</a> · <a href="CHANGELOG.md">Cambios</a>
</p>

> **Estado: Beta (0.2.1-beta).** Respalda y restaura, pero todavía no tiene rodaje en equipos reales y el modo Servicio no se probó de punta a punta. No lo uses como única copia de datos que no puedas perder. Ver [límites](#límites).

![Panel de tareas con datos de ejemplo](docs/img/panel.png)

## Qué hace

- **Tareas de respaldo** con una o varias carpetas de origen y uno o varios destinos. Programación manual, diaria, semanal o por intervalo, con ejecución de las corridas perdidas y reintentos a los 5 min, 15 min, 1 h y 3 h.
- **Destinos:** disco local o USB, carpeta de red (SMB/UNC, con usuario y contraseña propios) o una carpeta de nube montada en Windows. Si un destino no está disponible, los demás siguen y la copia pendiente se completa cuando vuelve.
- **Cifrado y deduplicación** con el formato de repositorio v2 de restic (AES-256, compresión zstd).
- **Recovery Key** por destino. Es la contraseña del repositorio: sirve para abrir los respaldos desde otra PC, con AoniBackup o con `restic`.
- **Archivos en uso** mediante instantáneas VSS (requiere modo Servicio o permisos de administrador). Lo que no se pudo leer marca la corrida como parcial.
- **Retención:** 35 días diarios y 6 versiones mensuales con cambios reales, configurable. La versión más nueva nunca se borra.
- **Verificación** de cada repositorio antes de purgar, relectura semanal de una cuarta parte de los datos y verificación a pedido.
- **Explorador** de snapshots con vista previa, comparación entre versiones, restauración total o parcial y montaje de solo lectura (WebDAV local).
- **Hooks** antes y después del respaldo, notificaciones de Windows y webhook.
- **Importación** de tareas desde Cobian Reflector / Backup 11, KLS Backup y JSON de AoniBackup.
- **Dos modos:** aplicación en la bandeja, o servicio de Windows que respalda sin sesión iniciada.

## Capturas

| Explorador de snapshots | Destinos |
|---|---|
| ![Explorador](docs/img/explorador.png) | ![Destinos](docs/img/destinos.png) |

<p align="center"><img src="docs/img/restaurar.png" width="440" alt="Diálogo de restauración"></p>

Las capturas usan archivos y nombres inventados.

## Instalación

Requisitos: Windows 10 u 11 de 64 bits.

1. Descargá `AoniBackup-<versión>-Setup.exe` desde [Releases](https://github.com/jabrugger/AoniBackup/releases).
2. Compará el SHA-256 con el publicado en la release:

```powershell
Get-FileHash .\AoniBackup-0.2.1-beta-Setup.exe -Algorithm SHA256
```

3. Ejecutalo. El ejecutable no está firmado, así que Windows SmartScreen puede advertirlo.
4. Elegí el modo. **Servicio de Windows** respalda sin sesión iniciada y usa VSS sin pedir elevación; **Aplicación** corre en la bandeja de tu usuario. Mientras el proyecto esté en Beta, el modo Aplicación es el más probado.

El instalador incluye `restic.exe`; no hace falta instalar nada más.

## Primer respaldo

1. **Destinos → Nuevo destino:** elegí el tipo y la carpeta. Dejá vacío el campo *Recovery Key existente*.
2. **Guardá la Recovery Key fuera de la PC** (gestor de contraseñas o impresa). Sin la clave y sin este equipo, los respaldos no se pueden descifrar y nadie puede recuperarlos.
3. **Panel de tareas → Nueva:** carpetas de origen, destinos y horario.
4. **Respaldar**, y revisá el estado y el log.
5. **Probá una restauración** antes de darlo por bueno.

## Restaurar

**En la misma PC:** *Explorador* → elegí destino y snapshot → *Restaurar* o *Restaurar todo*. Por defecto no sobrescribe archivos existentes.

**En otra PC, o después de reinstalar:** instalá AoniBackup, *Destinos → Nuevo destino*, apuntá a la carpeta del respaldo, pegá la Recovery Key y restaurá desde el *Explorador*.

**Sin AoniBackup**, con [restic](https://github.com/restic/restic/releases) (pide la Recovery Key como contraseña):

```powershell
restic -r D:\Backups\AoniBackup snapshots
```

```powershell
restic -r D:\Backups\AoniBackup restore latest --target C:\Restaurado
```

## Dónde guarda las cosas

| | Modo Aplicación | Modo Servicio |
|---|---|---|
| Configuración e historial | `%LOCALAPPDATA%\AoniBackup` | `%ProgramData%\AoniBackup` |
| Claves | Administrador de credenciales de Windows | DPAPI de máquina (solo SYSTEM y Administradores) |

## Límites

- Solo Windows x64. La interfaz está solo en español.
- Sin S3, SFTP, FTP ni APIs de nube: un destino es una carpeta que Windows pueda abrir. En modo Servicio, las unidades virtuales montadas en la sesión del usuario suelen no verse.
- No hace imagen de disco ni restauración *bare metal*; respalda carpetas y archivos.
- La CLI (`aoni.exe`) no respalda ni restaura. Donde pide la contraseña la recibe como argumento, visible en el historial de la consola.
- El modo *append-only* es una protección local contra borrados accidentales, **no** contra ransomware: quien pueda escribir en el destino puede borrarlo. Mantené una copia desconectada.
- Ejecutables sin firma digital y sin actualización automática.
- Pendiente de validar en equipos reales: instalación, actualización y cambio de modo del servicio; VSS; recursos de red; volúmenes grandes.
- La administración remota descrita en [docs/REMOTE.md](docs/REMOTE.md) es un diseño, no está implementada.

## Compilar desde el código

Requiere Visual Studio con las herramientas de C++ x64 (incluye CMake y Ninja) y conexión a internet en la primera compilación.

```powershell
./scripts/fetch_engine.ps1
```

```powershell
./build.ps1 -Config Release -RunTests
```

Para armar el instalador con [Inno Setup 7](https://jrsoftware.org/isinfo.php):

```powershell
& "C:\Program Files\Inno Setup 7\ISCC.exe" installer\AoniBackup.iss
```

## CLI

```text
aoni bench <carpeta_nueva_o_vacia> <origen> [nivel_zstd]
aoni check <repo> <contraseña> [--read-data] [--sample <1..100>]
aoni compact <repo> <contraseña> [porcentaje_minimo]
aoni append-only <repo> <contraseña> <on|off>
aoni diff <repo> <contraseña> <snapshot_base> <snapshot_nuevo>
aoni import-preview <archivo>
aoni import-discover
aoni service-install [cuenta] [contraseña]
aoni service-uninstall | service-start | service-stop | service-status
```

## Más

- [Arquitectura](docs/ARCHITECTURE.md) · [Hoja de ruta](docs/ROADMAP.md)
- [Seguridad](SECURITY.md) · [Cómo contribuir](CONTRIBUTING.md) · [Cambios](CHANGELOG.md)

## Licencia

[MIT](LICENSE) © Jorge Andrés Brugger · [ideaworks](https://ideaworks.com.ar/). Componentes de terceros en [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
