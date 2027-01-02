#!/bin/sh
# Builds the installer's sources for the host and runs installer, uninstaller and pkgutil
# on generated packages, all inside one scratch directory.
# Needs clang++, python3, libxml2, zlib, liblzma and a Swift toolchain for CoreFoundation:
#   SWIFT_LIB=<toolchain>/usr/lib/swift tests/host-paths.sh [scratch-dir]
set -eu
: "${SWIFT_LIB:?set SWIFT_LIB to <swift toolchain>/usr/lib/swift}"
tests=$(cd "$(dirname "$0")" && pwd)
src="$tests/../src"
if [ $# -ge 1 ]; then w=$1; mkdir -p "$w"; else w=$(mktemp -d); fi
w=$(cd "$w" && pwd)
test -z "$(ls -A "$w")" || { echo "scratch directory is not empty: $w" >&2; exit 2; }
receipts="$w/db/receipts"
mkdir "$w/build" "$w/target"
# The installer creates this only when its parent already exists
mkdir -p "$receipts"

for f in "$src"/main*.cpp "$src"/pkg/Installer.cpp "$src"/pkg/BundlePackage.cpp "$src"/pkg/PackageInfoXml.cpp \
		"$src"/pkg/ReceiptsDb.cpp "$src"/pkg/Uninstaller.cpp "$src"/pkg/InstallerDelegate.cpp \
		"$src"/bom/*.cpp "$src"/archive/*.cpp; do
	case $f in */main-test.cpp) continue ;; esac
	clang++ -std=c++11 -fblocks -D_FILE_OFFSET_BITS=64 -DRECEIPTS_DIR="\"$receipts\"" -I"$src" \
		-include algorithm -include stdexcept -include cstring -isystem "$SWIFT_LIB" \
		'-Dstrmode(mode, text)=(*(text) = 0)' \
		$(pkg-config --cflags libxml-2.0) -w -c "$f" -o "$w/build/$(basename "$f" .cpp).o"
done
# The Objective-C++ parts (Distribution scripts, choices) are left out: a bundle package never reaches them
clang++ -no-pie "$w"/build/*.o -o "$w/build/installer" -L"$SWIFT_LIB/linux" -Wl,-rpath,"$SWIFT_LIB/linux" \
	-Wl,--unresolved-symbols=ignore-all -lFoundation -lBlocksRuntime -lxml2 -lz -llzma -lbz2
ln -s installer "$w/build/uninstaller"
ln -s installer "$w/build/pkgutil"

failed=0
check() { # description, command...
	what=$1; shift
	if "$@"; then echo "ok: $what"; else echo "FAIL: $what"; failed=1; fi
}
absent() { test ! -e "$1"; }
package() { python3 -I "$tests/make-bundle.py" "$w/$1.pkg" "$2" "$3" $4; }
install_pkg() { "$w/build/installer" -pkg "$w/$1.pkg" -target "$w/target" >"$w/$1.log" 2>&1; }
run() { bin=$1; shift; "$w/build/$bin" "$@" >>"$w/tools.log" 2>&1; }

for cases in "$tests"/host-paths.d/*.sh; do
	if [ -e "$cases" ]; then . "$cases"; fi
done

exit $failed
