# Cómo armar una release

1. Partí de `main` actualizado y limpio.
2. Ajustá la versión en los tres lugares: `CMakeLists.txt` (`project(... VERSION)` y `AONI_VERSION_LABEL`), `installer/AoniBackup.iss` (`MyAppVersion`) y `src/gui/AoniBackup.manifest`.
3. Actualizá `CHANGELOG.md` y agregá las notas en `docs/releases/`.
4. Compilá, probá y armá el instalador:

```powershell
./scripts/fetch_engine.ps1
```

```powershell
./build.ps1 -Config Release -RunTests
```

```powershell
& "C:\Program Files\Inno Setup 7\ISCC.exe" installer\AoniBackup.iss
```

5. Generá la suma de verificación:

```powershell
Get-ChildItem dist\*-Setup.exe | ForEach-Object { "$((Get-FileHash $_ -Algorithm SHA256).Hash.ToLower())  $($_.Name)" } | Set-Content -Encoding ascii dist\SHA256SUMS.txt
```

6. Probá el instalador en una máquina virtual limpia: instalación en ambos modos, actualización, cambio de modo, un respaldo, una restauración y desinstalación.
7. Publicá la release con la etiqueta `v<versión>`, marcada como *pre-release* mientras sea Beta o RC.

| Archivo a adjuntar | Contenido |
|---|---|
| `dist/AoniBackup-<versión>-Setup.exe` | Instalador con la aplicación, la CLI, `restic.exe` y las licencias. |
| `dist/SHA256SUMS.txt` | SHA-256 del instalador. |
