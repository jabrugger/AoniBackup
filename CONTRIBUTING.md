# Cómo contribuir / Contributing

[Español](#español) · [English](#english)

## Español

- Para fallas y propuestas, abrí un issue. Indicá versión, modo (Aplicación o Servicio), versión de Windows y el log de la corrida, **sin rutas ni nombres que no quieras publicar**. Las fallas de seguridad van por [SECURITY.md](SECURITY.md).
- Para cambios grandes, conversalos antes en un issue.
- Compilá y probá con `./scripts/fetch_engine.ps1` y `./build.ps1 -RunTests`. Todas las pruebas deben pasar.
- Si tocás respaldo, retención, restauración o claves, agregá una prueba que falle sin tu cambio.
- En pruebas y capturas usá solo datos inventados.
- Mensajes de commit en inglés, estilo `tipo(área): descripción`.
- Los aportes se publican bajo la [licencia MIT](LICENSE).

## English

- Open an issue for bugs and proposals. Include version, mode (application or service), Windows version and the run log, **without paths or names you do not want public**. Security problems go through [SECURITY.md](SECURITY.md).
- Discuss large changes in an issue first.
- Build and test with `./scripts/fetch_engine.ps1` and `./build.ps1 -RunTests`. All tests must pass.
- If you touch backup, retention, restore or keys, add a test that fails without your change.
- Use made-up data only in tests and screenshots.
- Commit messages in English, `type(scope): description`.
- Contributions are released under the [MIT license](LICENSE).
