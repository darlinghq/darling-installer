#!/bin/sh
# Copyright (C) 2027 Lubos Dolezel
# The receipt commands of pkgutil on a volume with receipts written here. What is expected is what macOS 10.14.4, 26.7.3 and
# 27.3 print for the same receipts, in a sorted order; --file-info was compared with receipts of their root volumes.
# Run inside a disposable Darling guest as its ordinary user.
set -eu
pkgutil=${1:-/usr/sbin/pkgutil}
d=$(/usr/bin/mktemp -d /private/tmp/darling-receipts.XXXXXX)
trap 'rm -rf "$d"' EXIT
cd "$d"
v=$d/volume r=$d/volume/private/var/db/receipts
export TZ=UTC
mkdir -p "$r" files/sub
echo hello >files/f; echo data >files/sub/g; ln -s f files/link; chmod 644 files/f files/sub/g; chmod 755 files files/sub
/usr/bin/mkbom files files.bom
uid=$(id -u) gid=$(stat -f %g files/f)
receipt() { # id location groups
    groups=
    for g in $3; do groups="$groups<string>$g</string>"; done
    test -z "$groups" || groups="<key>PackageGroups</key><array>$groups</array>"
    cat >"$r/$1.plist" <<X
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>PackageIdentifier</key><string>$1</string><key>PackageVersion</key><string>1.2</string>
<key>InstallPrefixPath</key><string>$2</string><key>InstallProcessName</key><string>installer</string>
<key>PackageFileName</key><string>x.pkg</string><key>InstallDate</key><date>2026-05-06T07:08:09Z</date>$groups</dict></plist>
X
    cp files.bom "$r/$1.bom"
}
receipt org.test.one opt/one "group.a group.b"
receipt org.test.two opt/two group.b
receipt org.test.three opt/two ""

# expect status pkgutil-arguments... ; the output, both streams, is compared with the standard input
expect() {
    want=$1
    shift
    status=0
    "$pkgutil" --volume "$v" "$@" >got 2>&1 || status=$?
    cat >expected
    if ! diff expected got || test "$status" != "$want"; then
        echo "FAIL $*: status $status, want $want"
        exit 1
    fi
}
lines() { printf '%s\n' "$@"; }

lines org.test.one org.test.three org.test.two | expect 0 --pkgs
lines "Active packages on '$v':" "	org.test.one" "	org.test.three" "	org.test.two" | expect 0 -v --packages
lines org.test.three org.test.two | expect 0 '--pkgs=org\.test\.t.*'
# The whole ID has to match
expect 1 --pkgs=two </dev/null
lines group.a group.b | expect 0 --groups
lines org.test.one org.test.two | expect 0 --group-pkgs group.b
lines "No packages found in group 'group.c' on '$v'." | expect 1 --group-pkgs group.c
lines group.a group.b | expect 0 --pkg-groups org.test.one
lines "Package ID 'org.test.three' on '$v' is not part of any groups." | expect 1 --pkg-groups org.test.three
lines f link sub sub/g | expect 0 --files org.test.one
lines "Files from 'org.test.one' on '$v':" "	f" "	link" "	sub" "	sub/g" | expect 0 --verbose --files org.test.one
lines f sub/g | expect 0 --only-files --files org.test.one
lines sub | expect 0 --files org.test.one --only-dirs
lines . ./f ./link ./sub ./sub/g | expect 0 --lsbom org.test.one
lines "package-id: org.test.one" "version: 1.2" "volume: $v" "location: opt/one" "install-time: 1778051289" "groups: group.a group.b " | expect 0 --pkg-info org.test.one
lines "  package-id: org.test.three" "     version: 1.2" "      volume: $v" "    location: opt/two" "install-time: Wed May  6 07:08:09 2026" | expect 0 -v --pkg-info org.test.three

# Regular expressions: only if there is no such ID, and a blank line after every match
lines "No receipt for 'org.test.t.*' found at '$v'." | expect 1 --files 'org.test.t.*'
lines f link sub sub/g "" f link sub sub/g "" | expect 0 --regexp --files 'org.test.t.*'
lines f link sub sub/g | expect 0 --regexp --files org.test.one
lines "No receipt for 'test' found at '$v'." | expect 1 --regexp --files test

# Several commands: all of them run
lines "No receipt for 'org.no' found at '$v'." | expect 1 --export-plist org.no
status=0
"$pkgutil" --volume "$v" --pkg-info org.no --groups >got 2>/dev/null || status=$?
lines "" group.a group.b | diff - got && test $status = 1 || { echo "FAIL several commands"; exit 1; }

info="pkgid: org.test.three
pkg-version: 1.2
install-time: 1778051289
uid: $uid
gid: $gid
mode: 100644"
lines "volume: $v" "path: /opt/two/sub/g" "" "$info" "" "$info" | sed '11s/three/two/' | expect 0 --file-info /opt/two/sub/g
lines "volume: $v" "path: /opt/two/none" | expect 0 --file-info /opt/two/none

# Property lists
plist='<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">'
lines "$plist" "<array>" "	<string>group.a</string>" "	<string>group.b</string>" "</array>" "</plist>" | expect 0 --groups-plist
lines "$plist" "<dict>" "	<key>groups</key>" "	<array>" "		<string>group.b</string>" "	</array>" \
    "	<key>install-location</key>" "	<string>opt/two</string>" "	<key>install-time</key>" "	<integer>1778051289</integer>" \
    "	<key>pkg-version</key>" "	<string>1.2</string>" "	<key>pkgid</key>" "	<string>org.test.two</string>" \
    "	<key>receipt-plist-version</key>" "	<real>1</real>" "	<key>volume</key>" "	<string>$v</string>" "</dict>" "</plist>" "" | expect 0 --pkg-info-plist org.test.two
"$pkgutil" --volume "$v" --export-plist org.test.one >export.plist
value() { /usr/bin/plutil -extract "$1" xml1 -o - "$2" | sed -n 's/^<[a-z]*>\(.*\)<.*/\1/p'; }
test "$(value paths.sub/g.mode export.plist)" = 33188 || { echo "FAIL mode in --export-plist"; cat export.plist; exit 1; }
test "$(value paths.link.pkgid export.plist)" = org.test.one || { echo "FAIL pkgid in --export-plist"; exit 1; }
"$pkgutil" --volume "$v" --file-info-plist /opt/one/f >info.plist
test "$(value path-info.0.mode info.plist)" = 33188 || { echo "FAIL --file-info-plist"; cat info.plist; exit 1; }

lines "Forgot package 'org.test.one' on '$v'." | expect 0 --forget org.test.one
lines "No receipt for 'org.test.one' found at '$v'." | expect 1 --forget org.test.one
test ! -e "$r/org.test.one.plist" -a ! -e "$r/org.test.one.bom" -a -e "$r/org.test.two.bom" || { echo "FAIL --forget"; exit 1; }
status=0
"$pkgutil" --volume /no/volume --pkgs 2>got || status=$?
test "$status: $(cat got)" = "2: Error using volume '/no/volume': No such file or directory." || { echo "FAIL no volume"; exit 1; }

# The installer keeps the groups of a package. (--files used to print the location in front of every name.)
id=org.darling.project.groups.${d##*.}
mkdir pkg target
(cd files; printf 'f\nsub\nsub/g\nlink\n' | /usr/bin/cpio -o -H odc 2>/dev/null | /usr/bin/gzip -c) >pkg/Payload
cp files.bom pkg/Bom
echo "<pkg-info format-version=\"2\" identifier=\"$id\" version=\"1\" install-location=\"/\" auth=\"none\"><groups><group>group.x</group><group>group.y</group></groups></pkg-info>" >pkg/PackageInfo
"$pkgutil" --flatten pkg pkg.pkg
/usr/sbin/installer -pkg pkg.pkg -target "$d/target" >log 2>&1 || { cat log; exit 1; }
trap '"$pkgutil" --forget "$id" >/dev/null 2>&1 || :; rm -rf "$d"' EXIT
test "$("$pkgutil" --pkg-groups "$id" | tr '\n' ' ')" = "group.x group.y " || { echo "FAIL groups of an installed package"; exit 1; }
test "$("$pkgutil" --group-pkgs group.x)" = "$id" || { echo "FAIL --group-pkgs"; exit 1; }
test "$("$pkgutil" --files "$id" | tr '\n' ' ')" = "f link sub sub/g " || { echo "FAIL --files of an installed package"; exit 1; }
"$pkgutil" --file-info "$d/target/sub/g" | grep -qx "pkgid: $id" || { echo "FAIL --file-info of an installed file"; exit 1; }
echo PASS
