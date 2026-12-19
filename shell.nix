{ pkgs ? import <nixpkgs> { } }:

pkgs.mkShell {
  packages = with pkgs; [
    cmake
    ninja
    gcc
    clang-tools
    gnumake
    pkg-config
    git
    curl
    xz
    zstd
  ];

  shellHook = ''
    echo "ytsteer dev shell ready."
  '';
}
