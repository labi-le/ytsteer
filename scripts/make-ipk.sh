#!/bin/sh
# Build an OpenWrt 24.10 opkg package for the router from a binary.
set -eu

if [ "$#" -ne 4 ]; then
	echo "usage: $0 <version> <architecture> <binary> <output-dir>" >&2
	exit 2
fi

version="$1"
arch="$2"
binary="$3"
out_dir="$4"

[ -f "$binary" ] || {
	echo "missing binary: $binary" >&2
	exit 1
}
mkdir -p "$out_dir"
out_dir=$(cd "$out_dir" && pwd)

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/data/usr/bin" "$work/control"
install -m 0755 "$binary" "$work/data/usr/bin/ytsteer"
size=$(wc -c < "$work/data/usr/bin/ytsteer" | tr -d ' ')

cat > "$work/control/control" <<EOF
Package: ytsteer
Version: $version
Depends: libc, libcurl4, libstdcpp6, libgcc1
Section: net
Architecture: $arch
Installed-Size: $size
Description: YouTube source-port steering daemon for OpenWrt.
EOF

printf '2.0\n' > "$work/debian-binary"
( cd "$work/data" && tar --sort=name --owner=0 --group=0 --numeric-owner --mtime='@0' -cf - . ) | gzip -n > "$work/data.tar.gz"
( cd "$work/control" && tar --sort=name --owner=0 --group=0 --numeric-owner --mtime='@0' -cf - ./control ) | gzip -n > "$work/control.tar.gz"

name="ytsteer_${version}_${arch}.ipk"
( cd "$work" && tar --sort=name --owner=0 --group=0 --numeric-owner --mtime='@0' -cf - ./debian-binary ./data.tar.gz ./control.tar.gz ) | gzip -n > "$out_dir/$name"
printf '%s\n' "$out_dir/$name"
