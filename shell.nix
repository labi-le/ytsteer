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
  ];

  shellHook = ''
    echo "ytsteer dev shell ready."
  '';
}
