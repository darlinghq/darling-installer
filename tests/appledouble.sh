#!/bin/sh
# Copyright (C) 2027 Lubos Dolezel
#
# "._name" payload members are unpacked onto "name". Run inside a disposable Darling guest as its ordinary user.
# The expected results are those of pkgutil --expand-full on macOS 26.7.3 for the same payload.
set -eu
umask 022
test "$#" -le 1
installer=${1:-/usr/sbin/installer}
d=$(/usr/bin/mktemp -d /private/tmp/darling-appledouble.XXXXXX)
id="org.darling.project.appledouble.${d##*.}"
trap '/usr/bin/pkgutil --forget "$id" >/dev/null 2>&1 || :; rm -rf "$d"' EXIT
mkdir "$d/files" "$d/archive" "$d/target"
cd "$d/files"
mkdir t dir
# Written by pkgbuild on macOS for a file with the attribute org.darlinghq.test ("value-file"), Finder info
# "TEXTttxt" and the resource fork "rsrcdata"
base64 -D >double <<'DATA'
AAUWBwACAABNYWMgT1MgWCAgICAgICAgAAIAAAAJAAAAMgAAAHAAAAACAAAAogAAAAhURVhUdHR4
dAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAQVRUUgAAAAAAAACiAAAAmAAAAAoAAAAAAAAAAAAA
AAAAAAABAAAAmAAAAAoAABNvcmcuZGFybGluZ2hxLnRlc3QAAAB2YWx1ZS1maWxlcnNyY2RhdGE=
DATA
# The same for a directory with the attribute org.darlinghq.test ("value-dir")
base64 -D >double-dir <<'DATA'
AAUWBwACAABNYWMgT1MgWCAgICAgICAgAAIAAAAJAAAAMgAAAG8AAAACAAAAoQAAAAAAAAAAAAAA
AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAQVRUUgAAAAAAAAChAAAAmAAAAAkAAAAAAAAAAAAA
AAAAAAABAAAAmAAAAAkAABNvcmcuZGFybGluZ2hxLnRlc3QAAAB2YWx1ZS1kaXI=
DATA
echo data >t/file
cp double t/._file
cp double t/._before
echo data >t/before
cp double t/._lone
echo 'not appledouble' >t/._junk
echo data >t/plain
echo 'not appledouble' >t/._plain
mkdir t/folder
cp double-dir t/._folder
echo data >t/other
ln -s other t/link
cp double t/._link
printf '%s\n' t t/file t/._file t/._before t/before t/._lone t/._junk t/plain t/._plain t/folder t/._folder \
	t/other t/link t/._link | COPYFILE_DISABLE=1 /usr/bin/cpio -o -H odc | /usr/bin/gzip -c >"$d/archive/Payload"
printf '%s\n' "<pkg-info format-version=\"2\" identifier=\"$id\" version=\"1\" install-location=\"/\" auth=\"none\"><payload installKBytes=\"1\" numberOfFiles=\"14\"/></pkg-info>" >"$d/archive/PackageInfo"
(cd "$d/archive"; /usr/bin/xar -cf "$d/application.pkg" PackageInfo Payload)
"$installer" -pkg "$d/application.pkg" -target "$d/target"

cd "$d/target/t"
failed=0
check() { what=$1; shift; if "$@"; then echo "ok: $what"; else echo "FAIL: $what"; failed=1; fi; }
attribute() { test "$(/usr/bin/xattr -p org.darlinghq.test "$1" 2>/dev/null)" = value-file; }
no_attribute() { ! /usr/bin/xattr -p org.darlinghq.test "$1" >/dev/null 2>&1; }
for f in file before; do
	check "$f: extended attribute" attribute $f
	check "$f: Finder info" eval "/usr/bin/xattr -px com.apple.FinderInfo $f | tr -d ' \\n' | grep -q ^5445585474747874"
done
check "folder: extended attribute" test "$(/usr/bin/xattr -p org.darlinghq.test folder 2>/dev/null)" = value-dir
for f in file before; do
	check "$f: resource fork" test "$(cat $f/..namedfork/rsrc)" = rsrcdata
done
check "no ._ file is left, except the one that cannot be unpacked" test "$(find . -name '._*')" = ./._plain__
check "the one that cannot be unpacked keeps its contents" test "$(cat ._plain__)" = 'not appledouble'
check "the file beside it is installed" test "$(cat plain)" = data
check "a lone member makes no file" test ! -e lone -a ! -e junk
check "a symbolic link's target gets no attribute" no_attribute other
check "no temporary file is left" test -z "$(find . -name '.appledouble.*')"
exit $failed
