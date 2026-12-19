# ytsteer

YouTube source-port steering daemon for OpenWrt.

## Prerequisites

Install Nix. The development shell in `shell.nix` provides CMake, Ninja, GCC,
`clang-tools`, GNU Make, `pkg-config`, Git, and curl/libcurl. Run every project
command inside the shell so local tools match the versions the repository
expects.

## Development

```sh
nix-shell --run "make check"
```

`make check` builds, checks formatting, runs `clang-tidy`, and runs CTest.
Bare `make` runs the default target `configure`; name an explicit target.

| Target | Action |
|---|---|
| `make configure` | Configure the selected CMake preset |
| `make build` | Configure and build the `release` preset |
| `make format` | Format sources with `clang-format` |
| `make format-check` | Fail when sources need formatting |
| `make lint` | Run `clang-tidy` on the build database |
| `make test` | Build and run CTest |
| `make check` | Build, format-check, lint, and test |
| `make clean` | Remove `build/` |

Use `PRESET=debug-asan` or `PRESET=debug-tsan` to select the sanitizer presets.

## Layout

- `src/`: daemon sources
- `tests/`: unit and fake-tool integration test sources
- `CMakeLists.txt`, `CMakePresets.json`: CMake build and sanitizer definitions
- `Makefile`: configure, build, format, lint, and test targets
- `shell.nix`: pinned development shell
- `.clang-format`, `.clang-tidy`: C++ formatting and static analysis settings
- `docs/guides/`: development workflow guide
- `docs/guidelines/`: shared coding guidelines
- `.github/workflows/`: CI, Dependabot automerge, and stale issue cleanup

## Documentation

- [AGENTS.md](AGENTS.md): repository instructions for agents
- [docs/guides/workflow.md](docs/guides/workflow.md): review workflow
- [docs/guidelines/README.md](docs/guidelines/README.md): coding guidelines index
- [docs/guidelines/cpp/README.md](docs/guidelines/cpp/README.md): C++ guidelines
