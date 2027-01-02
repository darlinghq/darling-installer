#!/bin/sh
# Copyright (C) 2027 Marco Rolappe
# Receipts of packages without a payload, and pkgutil on a receipt without a BOM.
# Run inside a disposable Darling guest as its ordinary user, or on macOS, where it
# installs for the current user only. Arguments: [installer [pkgutil]]
set -eu
umask 022
test "$#" -le 2
installer=${1:-/usr/sbin/installer}
pkgutil=${2:-/usr/sbin/pkgutil}
d=$(/usr/bin/mktemp -d /private/tmp/darling-nopayload.XXXXXX)
tag=${d##*.}
name=darling-nopayload-fixture.txt
prefix="org.darling.project.nopayload.$tag"
if test -e /Volumes/SystemRoot; then
    volume=/
    receipts=/private/var/db/receipts
    installed="$d/target/$name"
    mkdir "$d/target"
else
    volume=$HOME
    receipts=$HOME/Library/Receipts
    installed="$HOME/$name"
    if test -e "$installed"; then echo "FAIL $installed already exists"; rm -r "$d"; exit 1; fi
fi
cleanup() {
    rm -f "$receipts/$prefix".*.plist "$receipts/$prefix".*.bom
    test "$volume" = / || rm -f "$installed"
    rm -r "$d"
}
trap cleanup EXIT
fail() { echo "FAIL $*"; exit 1; }

# build_package name identifier version payload|scripts
build_package() {
    work="$d/$1"
    mkdir "$work" "$work/c.pkg" "$work/scripts"
    printf '#!/bin/sh\n: >"%s"\n' "$d/$1.ran" >"$work/scripts/postinstall"
    chmod 0755 "$work/scripts/postinstall"
    (cd "$work/scripts"; echo postinstall | /usr/bin/cpio -o -H odc 2>/dev/null | /usr/bin/gzip -c) >"$work/c.pkg/Scripts"
    parts="PackageInfo Scripts"
    if test "$4" = payload; then
        mkdir "$work/files"
        echo "Darling payload" >"$work/files/$name"
        (cd "$work/files"; echo "./$name" | /usr/bin/cpio -o -H odc 2>/dev/null | /usr/bin/gzip -c) >"$work/c.pkg/Payload"
        /usr/bin/base64 -D <"$d/bom.b64" | /usr/bin/gzip -dc >"$work/c.pkg/Bom"
        parts="$parts Payload Bom"
    fi
    printf '<pkg-info format-version="2" identifier="%s" version="%s" install-location="/" auth="none"><scripts><postinstall file="./postinstall"/></scripts></pkg-info>' "$2" "$3" >"$work/c.pkg/PackageInfo"
    if test "$volume" = /; then
        (cd "$work/c.pkg"; /usr/bin/xar --compression none -cf "$d/$1.pkg" $parts)
    else
        # Only a distribution can allow an install without root
        cat >"$work/Distribution" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="1"><title>test</title>
<options customize="never" require-scripts="false"/>
<domains enable_anywhere="false" enable_currentUserHome="true" enable_localSystem="false"/>
<choices-outline><line choice="c"/></choices-outline>
<choice id="c"><pkg-ref id="$2"/></choice>
<pkg-ref id="$2" version="$3">#c.pkg</pkg-ref>
</installer-gui-script>
XML
        (cd "$work"; /usr/bin/xar --compression none -cf "$d/$1.pkg" Distribution c.pkg)
    fi
}

install_package() {
    if test "$volume" = /; then target="$d/target"; else target=CurrentUserHomeDirectory; fi
    "$installer" -pkg "$d/$1.pkg" -target "$target" >"$d/$1.log" 2>&1 || { cat "$d/$1.log"; fail "install $1"; }
    test -e "$d/$1.ran" || fail "$1: postinstall did not run"
}

# no_receipt identifier pkgutil-command...
no_receipt() {
    id=$1
    shift
    status=0
    "$pkgutil" --volume "$volume" "$@" "$id" >"$d/out" 2>"$d/err" || status=$?
    test "$status" -eq 1 || fail "$* $id: status $status, want 1"
    test ! -s "$d/out" || fail "$* $id: unexpected output: $(cat "$d/out")"
    /usr/bin/grep -qF "No receipt for '$id' found at '$volume'." "$d/err" || fail "$* $id: $(cat "$d/err")"
}

cat >"$d/bom.b64" <<'B64'
H4sIAAAAAAACA+3cy2pTQRgA4MmxSbV3q7UuCkK6riCNdaOgXVm8QqkuBGmgqRZrYtMIVRB0I+JC
igsRVyKufAzfx3dwTiZNY90IKmr9PjLnz1zOnOEkq59h5q9dWWw1mrUQQiGW4yG8jGVpO4Tpcqyf
Dex3+e/e3/5WX2106nkJrWZt539RDGEsb8ryy+BmbMt6ZhiOZSikIaNeKAAAAOwPPZmBA93MQE/j
wViedkefDJ3mwZXa1p7UwdFYjoR24ilMerEAAACw71IHA53UQVueFBiJ5XAnTpRKNxbqKWHwpxXz
BffPN+4vpB0SWfF6tXV3M37r6794Oa0yhO6CQzhUWlx7XJur/AVrBwAAAH6zrBBGL3zZqd07c+5W
DMvdpEAhdj/7uKd7rHD1bXGkZ5LCSrW5vla/M1NvPKg+Wm9UV2ZW17ZaD5u1k62tVvjZHENPQmY8
lvOdh/6ySY/tTtrdMfLN9MspDHzabaqsx8tUXNBcjBPxPc6lVFE2lerjG516Png41i+l9vKH0N54
Ut5I9enbadxsjOFEHJc/qxTjamhvUpl9EuN0jO9jLMfP89ReydL9s5/T4rNTMfbF/lcpVm6m/spk
6i+/7vS/SREAAAAAAAAAAAAAAAAAAAAAAAAAAPgPFEPITof2eavj9dA+ezUbTrH8LrTPOs3yA1KH
vr/VeawAAAAAAAAAAAAAAAAAAAAAAAAAAMA/pfTj57FWXoSwtL1z41fZIzI2qN8AAA==
B64

# A package without a payload leaves no receipt
build_package scripts "$prefix.scripts" 1 scripts
install_package scripts
no_receipt "$prefix.scripts" --files
no_receipt "$prefix.scripts" --only-files --files
no_receipt "$prefix.scripts" --pkg-info
no_receipt "$prefix.scripts" --pkg-info-plist

# ... and one that upgrades an installed package removes its files but keeps its receipt
build_package v1 "$prefix.upgrade" 1 payload
build_package v2 "$prefix.upgrade" 2 scripts
install_package v1
test -e "$installed" || fail "v1: payload not installed"
install_package v2
test ! -e "$installed" || fail "v2: file of the previous version still there"
"$pkgutil" --volume "$volume" --pkg-info "$prefix.upgrade" >"$d/out" || fail "v2: receipt is gone"
/usr/bin/grep -qx 'version: 1' "$d/out" || fail "v2: receipt changed: $(cat "$d/out")"
"$pkgutil" --volume "$volume" --files "$prefix.upgrade" >"$d/out" || fail "v2: --files"
/usr/bin/grep -q "$name\$" "$d/out" || fail "v2: --files: $(cat "$d/out")"

# A receipt whose BOM is missing
rm "$receipts/$prefix.upgrade.bom"
no_receipt "$prefix.upgrade" --files
echo PASS
