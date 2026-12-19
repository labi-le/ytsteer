{ pkgs ? import <nixpkgs> { }, version ? "0.1.0" }:
let
  inherit (pkgs) lib;
  cross = pkgs.pkgsCross.aarch64-multiplatform-musl;
  static = cross.pkgsStatic;
  src = lib.cleanSourceWith {
    src = ./.;
    filter = path: type:
      let base = baseNameOf path; in base != "build" && base != ".git" && base != "dist";
  };
in
static.stdenv.mkDerivation {
  pname = "ytsteer";
  inherit version src;

  nativeBuildInputs = [
    pkgs.cmake
    pkgs.ninja
    pkgs.pkg-config
  ];
  buildInputs = [
    static.curl
  ];

  dontFixup = true;
  configurePhase = ''
    cmake -S . -B build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$out" \
      -DYTSTEER_VERSION="${version}" \
      -DCMAKE_CXX_FLAGS_RELEASE="-Os -DNDEBUG -ffunction-sections -fdata-sections" \
      -DCMAKE_EXE_LINKER_FLAGS="-Wl,--gc-sections"
  '';
  buildPhase = ''
    cmake --build build --target ytsteer -j"$NIX_BUILD_CORES"
  '';
  installPhase = ''
    install -Dm755 build/ytsteer "$out/bin/ytsteer"
    aarch64-unknown-linux-musl-strip --strip-all "$out/bin/ytsteer"
  '';
}
