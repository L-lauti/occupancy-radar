# Cómo contribuir

Reglas de trabajo del repositorio. El diseño objetivo está en [docs/design.md](docs/design.md) y el plan en [ROADMAP.md](ROADMAP.md).

## Idioma

Todo se escribe en español: documentación, comentarios, mensajes de commit, issues y pull requests.

Quedan en inglés los nombres que forman parte del código o de una interfaz: identificadores de C y Python, símbolos de Kconfig, topics y campos MQTT, claves del log (`device_id=`, `reset=`...), nombres de archivos y carpetas, y los tipos de [Conventional Commits](https://www.conventionalcommits.org/es/v1.0.0/) (`feat`, `fix`...). Así coinciden con las APIs de ESP-IDF y con las herramientas que leen esos datos.

## Secretos

Este repositorio es público. **Nunca se commitean secretos.** Las claves de firma, el material de la CA, los certificados de los dispositivos, las credenciales Wi-Fi y los archivos `.env` están en el `.gitignore`; las herramientas de `tools/` los generan localmente en carpetas `out/`, también ignoradas. El CI corre gitleaks sobre todo el historial en cada push y en cada pull request.

Si alguna vez queda un secreto en el stage, hay que frenar antes de commitear. Si alguna vez se pushea uno, se lo trata como filtrado: primero se rota y después se lo saca del historial.

Las claves de firma nunca salen de la máquina del dueño del proyecto y nunca entran al repositorio ni al CI.

## Flujo de trabajo

- Se trabaja fase por fase según el roadmap. Cada fase es un milestone de GitHub, con una issue por tarea.
- Pull requests pequeños contra `main`, con [Conventional Commits](https://www.conventionalcommits.org/es/v1.0.0/): tipo en inglés y descripción en español, por ejemplo `feat(radar-node): ...`, `fix: ...`, `test: ...`, `ci: ...`, `docs: ...`, `chore: ...`.
- Una fase está terminada cuando el CI está en verde, los tests pasan, la documentación está actualizada y hay una nota de demo corta en `docs/demo/` (qué mostrar y cómo reproducirlo).

## Datos de hardware

Ante la duda sobre un dato de hardware, se consulta la hoja de datos o se mide; no se adivina. La fuente se anota en la documentación.

## Operaciones irreversibles

Quemar eFuses (Secure Boot, cifrado de flash) o cualquier otra operación irreversible nunca forma parte del trabajo normal. Se hace solo en una placa de repuesto, la hace el dueño del proyecto y sigue el procedimiento documentado (fase 6).

## Tests

Cómo correr cada chequeo localmente: [docs/testing.md](docs/testing.md).
