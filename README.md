# AoniBackup

Aplicación de respaldo nativa para Windows (x64), **muy rápida**, **liviana (~2 MB)**, **simple de usar**, **confiable** y **segura**, escrita en **C++20 + Win32** bajo licencia **MIT**.

## Características principales

- **Motor nativo C++20 x64:** deduplicación por bloques (**FastCDC** + **BLAKE3** SIMD), compresión **Zstandard (`zstd`)** con salto automático de datos incompresibles, y cifrado autenticado **AES-256-GCM** acelerado por hardware vía **Windows CNG (`bcrypt.dll`)**.
- **Credenciales transparentes:** claves guardadas en **Windows Credential Manager** + generación de **Recovery Key** exportable.
- **Multidestino con aislamiento de fallos:** discos locales/USB, carpetas de red (SMB/UNC) y unidades/carpetas sincronizadas en la nube, con verificación previa de accesibilidad y espacio libre.
- **Retención inteligente:** cobertura diaria mínima + *N* versiones mensuales **distintas por cambios reales** (`tree_id` BLAKE3), protegiendo siempre ante ejecuciones parciales o fallidas.
- **Hooks Pre/Post-Backup:** soporte nativo para scripts externos con códigos de salida (`0` OK, `2` Parcial, error).
- **UI nativa Win32 (Common Controls v6):** arranque instantáneo (< 20 ms), `ListView` virtual para cientos de miles de archivos, vista previa en memoria (*0 escrituras en disco*), doble clic para abrir archivos sin extraer el backup, planificador automático, `KeepAwake`, bandeja del sistema e inicio con Windows.

## Compilación (Windows x64 + Visual Studio)

```powershell
# Desde una consola x64 Native Tools Command Prompt for VS (o usando build.ps1):
.\build.ps1
```

## Documentación

- [Arquitectura y Plan de MVP](docs/ARCHITECTURE.md)

## Licencia

[MIT](LICENSE)
