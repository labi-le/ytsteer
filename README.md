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

## Releases

Pushing a tag (`v*` or any version tag) runs `.github/workflows/release.yml`,
which cross-builds a static `aarch64` musl binary with Nix and publishes:

- `ytsteer_<version>_aarch64_cortex-a53.ipk` — OpenWrt 24.10 `opkg` package
  (`Architecture: aarch64_cortex-a53`); install on the router with
  `opkg install ytsteer_<version>_aarch64_cortex-a53.ipk`, then run
  `ytsteer install` to create `/etc/init.d/ytsteer` and enable the service.
- `ytsteer_<version>_aarch64-musl.tar.gz` — the raw static binary.
- `SHA256SUMS` — checksums for both assets.

OpenWrt 24.10 uses `opkg`; the `apk` package format starts with OpenWrt 25.x.
The binary is statically linked, so it has no shared-library dependencies on
the router.

## Layout

- `src/`: daemon sources
- `tests/`: unit and fake-tool integration test sources
- `scripts/make-ipk.sh`: OpenWrt `opkg` packaging helper
- `release.nix`: Nix cross build for the static router binary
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
