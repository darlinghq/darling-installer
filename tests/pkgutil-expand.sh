#!/bin/sh
# Copyright (C) 2027 Lubos Dolezel
# The file commands of pkgutil: --expand, --flatten, --bom and --payload-files. Messages and results are those of macOS
# 10.14.4 and 26.7.3 for the same kind of packages, except where archives lead out of their directory.
# Run inside a disposable Darling guest as its ordinary user.
set -eu
umask 022
pkgutil=${1:-/usr/sbin/pkgutil}
here=$(cd "$(dirname "$0")" && pwd)
d=$(/usr/bin/mktemp -d /private/tmp/darling-expand.XXXXXX)
trap 'chmod -R u+w "$d"; rm -rf "$d"' EXIT
cd "$d"
fail() { echo "FAIL $*"; exit 1; }
# expect status "last line of the error output" pkgutil-arguments...
expect() {
    want=$1 message=$2
    shift 2
    status=0
    "$pkgutil" "$@" >out 2>err || status=$?
    test "$status" = "$want" || fail "$*: status $status, want $want: $(cat err)"
    test "$(tail -1 err)" = "$message" || fail "$*: $(cat err)"
}
archive() { (cd "$1"; /usr/bin/cpio -o -H odc 2>/dev/null | /usr/bin/gzip -c); }
tree() { (cd "$1"; /usr/bin/find . | sort); }

# An expanded package
mkdir -p one/Scripts files/sub files/closed
echo hello >files/f; echo data >files/sub/g; echo locked >files/closed/h
chmod 755 files/sub/g; chmod 555 files/closed
ln -s f files/link; ln -s /private/var files/absolute
/usr/bin/xattr -w org.darlinghq.test value files/f
printf '#!/bin/sh\n' >one/Scripts/postinstall; chmod 755 one/Scripts/postinstall; echo more >one/Scripts/extra
/usr/bin/mkbom files one/Bom
echo '<pkg-info format-version="2" identifier="org.darlinghq.test.one" version="1" install-location="/"/>' >one/PackageInfo
cp -R files one/Payload

# The payload too: the extended attributes go into AppleDouble members
expect 0 "" --flatten-full one one.pkg
expect 0 "" --payload-files one.pkg
grep -qx './sub/g' out && grep -qx './._f' out && grep -qx . out || fail "payload files: $(cat out)"
expect 0 "" --expand one.pkg e
test "$(tree e | tr '\n' ' ')" = ". ./Bom ./PackageInfo ./Payload ./Scripts ./Scripts/extra ./Scripts/postinstall " || fail "expanded: $(tree e)"
test -x e/Scripts/postinstall || fail "mode of a script"
cmp one/Bom e/Bom
expect 0 "" --expand-full one.pkg full/
diff -r one full || fail "--expand-full differs"
test "$(readlink full/Payload/absolute)" = /private/var || fail "symbolic link"
test "$(/usr/bin/xattr -p org.darlinghq.test full/Payload/f)" = value || fail "extended attribute"
test ! -e full/Payload/._f || fail "AppleDouble member left"
test "$(stat -f %Lp full/Payload/closed)" = 555 || fail "mode of a directory"

# Without the payload, and a distribution with two components
expect 0 "" --flatten e again.pkg
expect 0 "" --expand-full again.pkg again
diff -r one again || fail "--flatten differs"
mkdir dist; cp -R e dist/one.pkg; cp -R e dist/two.pkg; rm -r dist/two.pkg/Scripts; echo '<installer-gui-script/>' >dist/Distribution
expect 0 "" --flatten dist dist.pkg
/usr/bin/xar -tf dist.pkg | sort >out
printf 'Distribution\none.pkg\none.pkg/Bom\none.pkg/PackageInfo\none.pkg/Payload\none.pkg/Scripts\ntwo.pkg\ntwo.pkg/Bom\ntwo.pkg/PackageInfo\ntwo.pkg/Payload\n' | diff - out || fail "flattened distribution"
expect 0 "" --expand dist.pkg dist2
diff -r dist dist2 || fail "distribution differs"
expect 0 "" --payload-files dist.pkg
test "$(grep -cx ./f out)" = 2 || fail "payloads of a distribution"

# Bills of materials
expect 0 "" --bom dist.pkg
test "$(sed 's/boms\.[A-Za-z0-9]*/boms/' out | tr '\n' ' ')" = "/tmp/dist.pkg.boms/one.pkg/Bom /tmp/dist.pkg.boms/two.pkg/Bom " || fail "--bom: $(cat out)"
while read -r bom; do cmp one/Bom "$bom"; done <out
rm -r "$(dirname "$(dirname "$(head -1 out)")")"

# A package without either
mkdir -p none/Scripts; cp one/PackageInfo none; cp one/Scripts/postinstall none/Scripts
expect 0 "" --flatten none none.pkg
expect 1 "No Bom found in package: none.pkg" --bom none.pkg
expect 0 "" --payload-files none.pkg
test ! -s out || fail "payload of a package without one"

# What goes wrong
expect 1 "Error encountered while creating e. Error 17: File exists" --expand one.pkg e
expect 1 "Error encountered while creating no/e. Error 2: No such file or directory" --expand one.pkg no/e
expect 1 "Could not unarchive one.pkg (File exists)" --expand-full one.pkg e
expect 1 "Could not open package for expansion: none" --expand none x
expect 1 "Could not open package for expansion: missing" --expand missing x
expect 1 "Could not open directory: missing" --flatten missing x.pkg
expect 1 "Could not open directory: one.pkg" --flatten one.pkg x.pkg
expect 1 "Could not open package for creation: no/x.pkg" --flatten one no/x.pkg
expect 1 "Could not open package to extract Bom: missing" --bom missing
expect 1 "Could not open package to list files: missing" --payload-files missing
test ! -e x -a ! -e x.pkg || fail "something was created"
"$pkgutil" --expand one.pkg >out 2>&1 && fail "one argument"
grep -qx "error: 'pkgutil --expand' requires two arguments" out || fail "one argument: $(cat out)"

# Damaged packages
mkdir signed; /usr/bin/tar xzf "$here/signed-packages.tar.gz" -C signed
expect 0 "" --payload-files signed/pbzx.pkg
printf '.\n./first\n./second\n./third\n' | diff - out || fail "names in a pbzx payload"
expect 0 "" --expand-full signed/pbzx.pkg pbzx
test "$(wc -c <pbzx/Payload/first | tr -d ' ') $(wc -c <pbzx/Payload/second | tr -d ' ') $(cat pbzx/Payload/third)" = "200000 70000 end" || fail "pbzx payload"
expect 1 "Problem extracting file from package: p/Payload" --expand signed/payload.pkg p
test ! -e p/Payload || fail "damaged payload kept"
expect 1 "Could not unarchive signed/payload.pkg (archive verify failed)" --expand-full signed/payload.pkg p2
expect 1 "Problem extracting file from package: t/Payload" --expand signed/truncated-no-checksums.pkg t
expect 1 "Could not open package for expansion: signed/toc.pkg" --expand signed/toc.pkg p3
expect 1 "Could not open product archive: signed/toc.pkg" --expand-full signed/toc.pkg p3

# Quirk: an AppleDouble member without its file is dropped; one that is no AppleDouble data is kept as ._name__
mkdir double bad; echo data >double/f; echo junk >double/._f; echo junk >double/._alone
(cd double; printf '%s\n' f ._f ._alone | /usr/bin/cpio -o -H odc 2>/dev/null | /usr/bin/gzip -c) >bad/Payload
cp one/PackageInfo bad; "$pkgutil" --flatten bad bad.pkg
expect 0 "" --expand-full bad.pkg double2
test "$(tree double2/Payload | tr '\n' ' ')" = ". ./._f__ ./f " -a "$(cat double2/Payload/._f__)" = junk || fail "AppleDouble members: $(tree double2)"
rm -r bad bad.pkg

# Nothing is written outside of the directory: not by names in the package ...
mkdir jail
expect 1 "Problem extracting file from package: jail/n/../climbed" --expand signed/name-climbs.pkg jail/n
"$pkgutil" --expand signed/name-through-link.pkg jail/l >/dev/null 2>&1 && fail "a file through a symbolic link"
# ... nor by names in the payload, and through no link that is in there
mkdir jail/files outside
echo bad >jail/climbed
echo ../climbed >names
rm -rf bad; mkdir bad; cp one/PackageInfo bad; archive jail/files <names >bad/Payload; rm jail/climbed
"$pkgutil" --flatten bad bad.pkg
"$pkgutil" --expand-full bad.pkg jail/x >out 2>&1 && fail "a payload name with .."
grep -q 'Refusing an archive entry outside the destination: ../climbed' out || fail "a payload name with ..: $(cat out)"
test ! -e jail/climbed || fail "a payload name with .. wrote outside"
ln -s "$d/outside" jail/files/link; echo bad >outside/climbed
printf 'link\nlink/climbed\n' >names
rm -rf bad jail/x; mkdir bad; cp one/PackageInfo bad; archive jail/files <names >bad/Payload; rm outside/climbed
"$pkgutil" --flatten bad bad.pkg
"$pkgutil" --payload-files bad.pkg | grep -qx link/climbed || fail "the package does not have the link"
"$pkgutil" --expand-full bad.pkg jail/x >out 2>&1 && fail "a payload file through a symbolic link"
test -z "$(ls outside)" || fail "a payload file went through a symbolic link"
test ! -e climbed -a ! -e jail/climbed || fail "wrote outside"
echo PASS
