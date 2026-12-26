#!/bin/sh
# Cross-build the small OpenWrt aarch64 binary against router-provided libraries.
set -eu

if [ "$#" -ne 2 ]; then
	echo "usage: $0 <version> <output-dir>" >&2
	exit 2
fi

version="$1"
out_dir="$2"
case "$version" in
"" | *[!0-9A-Za-z._+-]*)
	echo "invalid version: $version" >&2
	exit 1
	;;
esac

SDK_URL="https://downloads.openwrt.org/releases/25.12.7/targets/mediatek/filogic/openwrt-sdk-25.12.7-mediatek-filogic_gcc-14.3.0_musl.Linux-x86_64.tar.zst"
SDK_SHA256="de190954b4beff475f1b1a4dcd076ad55612a66ab3db4e01abada876ef8348bb"
CURL_VERSION="8.23.0"
CURL_URL="https://curl.se/download/curl-${CURL_VERSION}.tar.xz"
CURL_SHA256="8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5"

ensure_archive() {
	url="$1"
	dest="$2"
	sum="$3"
	if [ -f "$dest" ] && printf '%s  %s\n' "$sum" "$dest" | sha256sum -c - >/dev/null 2>&1; then
		return 0
	fi
	tmp="$dest.tmp.$$"
	rm -f "$tmp"
	if ! curl -fsSL "$url" -o "$tmp"; then
		rm -f "$tmp"
		return 1
	fi
	if ! printf '%s  %s\n' "$sum" "$tmp" | sha256sum -c -; then
		rm -f "$tmp"
		return 1
	fi
	mv "$tmp" "$dest"
}

mkdir -p "$out_dir"
out_dir=$(cd "$out_dir" && pwd)
cache_dir="${OPENWRT_SDK_CACHE:-${TMPDIR:-/tmp}/ytsteer-openwrt-sdk}"
mkdir -p "$cache_dir"

sdk_dir="$cache_dir/sdk"
toolchain_dir="$sdk_dir/staging_dir/toolchain-aarch64_cortex-a53_gcc-14.3.0_musl"
sdk_marker="$sdk_dir/.sha256"
if [ ! -x "$toolchain_dir/bin/aarch64-openwrt-linux-musl-g++" ] ||
	[ "$(cat "$sdk_marker" 2>/dev/null || true)" != "$SDK_SHA256" ]; then
	sdk_archive="$cache_dir/openwrt-sdk-25.12.7.tar.zst"
	ensure_archive "$SDK_URL" "$sdk_archive" "$SDK_SHA256"
	sdk_tmp="$sdk_dir.tmp.$$"
	rm -rf "$sdk_tmp"
	mkdir -p "$sdk_tmp"
	tar --zstd -xf "$sdk_archive" -C "$sdk_tmp" --strip-components=1
	printf '%s\n' "$SDK_SHA256" > "$sdk_tmp/.sha256"
	rm -rf "$sdk_dir"
	mv "$sdk_tmp" "$sdk_dir"
fi

curl_base="$cache_dir/curl-${CURL_VERSION}"
curl_include="$curl_base/include"
curl_marker="$curl_base/.sha256"
if [ ! -f "$curl_include/curl/curl.h" ] ||
	[ "$(cat "$curl_marker" 2>/dev/null || true)" != "$CURL_SHA256" ]; then
	curl_archive="$cache_dir/curl-${CURL_VERSION}.tar.xz"
	ensure_archive "$CURL_URL" "$curl_archive" "$CURL_SHA256"
	curl_tmp="$curl_base.tmp.$$"
	rm -rf "$curl_tmp"
	mkdir -p "$curl_tmp"
	tar -xJf "$curl_archive" -C "$curl_tmp" --strip-components=1 "curl-${CURL_VERSION}/include"
	printf '%s\n' "$CURL_SHA256" > "$curl_tmp/.sha256"
	rm -rf "$curl_base"
	mv "$curl_tmp" "$curl_base"
fi

STAGING_DIR="$sdk_dir/staging_dir/toolchain-aarch64_cortex-a53_gcc-14.3.0_musl"
export STAGING_DIR

# OpenWrt ships sstripped shared libraries that GNU ld refuses to link directly.
# A stub records NEEDED libcurl.so.4; the router resolves symbols from libcurl4.
stub_dir="$cache_dir/libcurl-stub"
rm -rf "$stub_dir"
mkdir -p "$stub_dir"
cat > "$stub_dir/stub.c" <<'EOF'
#include <stddef.h>

void* curl_easy_init(void) { return NULL; }
int curl_easy_setopt(void* handle, int option, ...) {
	(void)handle;
	(void)option;
	return 0;
}
int curl_easy_perform(void* handle) {
	(void)handle;
	return 0;
}
int curl_easy_getinfo(void* handle, int info, ...) {
	(void)handle;
	(void)info;
	return 0;
}
void curl_easy_cleanup(void* handle) { (void)handle; }
int curl_global_init(long flags) {
	(void)flags;
	return 0;
}
void* curl_slist_append(void* list, const char* data) {
	(void)list;
	(void)data;
	return NULL;
}
void curl_slist_free_all(void* list) { (void)list; }
EOF
"$toolchain_dir/bin/aarch64-openwrt-linux-musl-gcc" -shared -fPIC \
	-Wl,-soname,libcurl.so.4 "$stub_dir/stub.c" -o "$stub_dir/libcurl.so.4"
ln -sf libcurl.so.4 "$stub_dir/libcurl.so"

src_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build_dir="$cache_dir/build"
rm -rf "$build_dir"
cmake -S "$src_dir" -B "$build_dir" -G Ninja \
	-DCMAKE_SYSTEM_NAME=Linux \
	-DCMAKE_SYSTEM_PROCESSOR=aarch64 \
	-DCMAKE_CXX_COMPILER="$toolchain_dir/bin/aarch64-openwrt-linux-musl-g++" \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS_RELEASE="-Os -DNDEBUG -ffunction-sections -fdata-sections" \
	-DCMAKE_EXE_LINKER_FLAGS="-Wl,--gc-sections" \
	-DCMAKE_SKIP_RPATH=ON \
	-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=TRUE \
	-DCURL_NO_CURL_CMAKE=ON \
	-DCURL_INCLUDE_DIR="$curl_include" \
	-DCURL_LIBRARY="$stub_dir/libcurl.so" \
	-DYTSTEER_VERSION="$version"
cmake --build "$build_dir" --target ytsteer
"$toolchain_dir/bin/aarch64-openwrt-linux-musl-strip" --strip-all "$build_dir/ytsteer"

readelf_cmd="$toolchain_dir/bin/aarch64-openwrt-linux-musl-readelf"
"$readelf_cmd" -h "$build_dir/ytsteer" |
	awk '/Machine:/ { found = ($0 ~ /AArch64/) } END { exit !found }' || {
	echo "not an AArch64 ELF" >&2
	exit 1
}
interp=$("$readelf_cmd" -l "$build_dir/ytsteer" |
	awk '/Requesting program interpreter/ { sub(/^.*interpreter: /, ""); sub(/\].*$/, ""); print; exit }')
if [ "$interp" != "/lib/ld-musl-aarch64.so.1" ]; then
	echo "unexpected ELF interpreter: $interp" >&2
	exit 1
fi
if "$readelf_cmd" -d "$build_dir/ytsteer" |
	awk '/RPATH|RUNPATH/ { found = 1 } END { exit !found }'; then
	echo "release binary must not contain RPATH/RUNPATH" >&2
	exit 1
fi
for lib in libcurl.so.4 libstdc++.so.6 libgcc_s.so.1 libc.so; do
	"$readelf_cmd" -d "$build_dir/ytsteer" |
		awk -v lib="$lib" '/NEEDED/ && index($0, "[" lib "]") { found = 1 } END { exit !found }' || {
		echo "missing NEEDED library: $lib" >&2
		exit 1
	}
done

install -m 0755 "$build_dir/ytsteer" "$out_dir/ytsteer"
printf '%s\n' "$out_dir/ytsteer"
