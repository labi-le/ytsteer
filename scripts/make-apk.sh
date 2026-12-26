#!/bin/sh
set -eu

if [ "$#" -ne 4 ]; then
	echo "usage: $0 <version> <architecture> <binary> <output-dir>" >&2
	exit 2
fi

version="$1"
arch="$2"
binary="$3"
out_dir="$4"

case "$version" in
"" | *[!0-9A-Za-z._+-]*)
	echo "invalid version: $version" >&2
	exit 1
	;;
esac

[ -f "$binary" ] || {
	echo "missing binary: $binary" >&2
	exit 1
}
mkdir -p "$out_dir"
out_dir=$(cd "$out_dir" && pwd)

apk="${APK:-apk}"
fakeroot="${FAKEROOT:-fakeroot}"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/root/usr/bin" "$work/root/lib/apk/packages"
install -m 0755 "$binary" "$work/root/usr/bin/ytsteer"
printf '/usr/bin/ytsteer\n' > "$work/root/lib/apk/packages/ytsteer.list"

name="ytsteer-${version}-r1.apk"
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-0}" "$fakeroot" "$apk" mkpkg \
	--info "name:ytsteer" \
	--info "version:${version}-r1" \
	--info "description:YouTube source-port steering daemon for OpenWrt." \
	--info "arch:$arch" \
	--info "origin:ytsteer" \
	--info "url:https://github.com/labi-le/ytsteer" \
	--info "depends:libc libcurl4 libstdcpp6 libgcc1" \
	--files "$work/root" \
	--output "$out_dir/$name"
printf '%s\n' "$out_dir/$name"
