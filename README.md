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

Pushing a version tag runs `.github/workflows/release.yml`, which builds a
small `aarch64` musl binary with the OpenWrt 24.10.4 SDK toolchain and
publishes:

- `ytsteer_<version>_aarch64_cortex-a53.ipk` — OpenWrt 24.10 `opkg` package
  (`Architecture: aarch64_cortex-a53`, depends on `libc`, `libcurl4`,
  `libstdcpp6`, `libgcc1`); install on the router with
  `opkg install ytsteer_<version>_aarch64_cortex-a53.ipk`, then run
  `ytsteer install` to create `/etc/init.d/ytsteer` and enable the service.
- `ytsteer_<version>_aarch64-musl.tar.gz` — the raw dynamically linked binary.
- `SHA256SUMS` — checksums for both assets.

OpenWrt 24.10 uses `opkg`; the `apk` package format starts with OpenWrt 25.x.
The binary links against the libraries already installed on the router
(`libcurl.so.4`, `libstdc++.so.6`, `libgcc_s.so.1`, `libc.so`).

## Layout

- `src/`: daemon sources
- `tests/`: unit and fake-tool integration test sources
- `scripts/build-openwrt.sh`: OpenWrt SDK cross build for the router binary
- `scripts/make-ipk.sh`: OpenWrt `opkg` packaging helper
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
