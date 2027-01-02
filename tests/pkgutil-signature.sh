#!/bin/sh
# Copyright (C) 2027 Lubos Dolezel
# pkgutil --check-signature on the packages of make-signed-packages.py, all signed by certificates nobody trusts, and again
# with their root certificate trusted for a moment. Run inside a disposable Darling guest as its ordinary user.
# Without trust the results are those of macOS 10.14.4, 26.7.3 and 27.3, except for no-file-checksums. The trusted ones cannot be
# compared without changing the trust settings of a Mac.
set -eu
pkgutil=${1:-/usr/sbin/pkgutil}
here=$(cd "$(dirname "$0")" && pwd)
d=$(/usr/bin/mktemp -d /private/tmp/darling-signature.XXXXXX)
trusted=0
cleanup() {
    test "$trusted" = 0 || /usr/bin/sudo -n /usr/bin/security remove-trusted-cert -d "$d/root.pem" || :
    rm -rf "$d"
}
trap cleanup EXIT
/usr/bin/tar xzf "$here/signed-packages.tar.gz" -C "$d"
cd "$d"
failed=0
# The place of its checksum only fits into 64 bits; the signed checksum is where the lower 32 bits of it point (a sparse file)
sh ./far-checksum.sh 2>/dev/null

# check package status certificates "text"
check() {
    got=0
    "$pkgutil" --check-signature "$1.pkg" >out 2>&1 || got=$?
    text=$(sed -n 's/^   Status: //p' out)
    test -n "$text" || text=$(tail -1 out)
    count=$(grep -c '^    [1-9]\. ' out || :)
    if test "$got" -ne "$2" -o "$count" -ne "$3" -o "$text" != "$4"; then
        echo "FAIL $1: $got, $count certificates, $text; want $2, $3, $4"
        failed=1
    fi
}
# What no trust can make valid
never() {
    check unsigned 1 0 "no signature"
    check unsigned-toc 1 0 "Could not open package: unsigned-toc.pkg"
    check unsigned-payload 1 0 "package is invalid (checksum did not verify)"
    check toc 1 0 "Could not open package: toc.pkg"
    check no-toc-checksum 1 0 "Could not open package: no-toc-checksum.pkg"
    for p in toc-rehashed toc-rehashed-cms wrong-key damaged-rsa damaged-cms other-cms no-certificates rsa-sha256 \
            expired-other-stamp expired-stranger-stamp far-checksum; do
        check $p 1 0 "invalid signature"
    done
    # macOS does not look for files without a checksum, so their data could be anything
    for p in payload truncated no-file-checksums; do
        check $p 1 0 "package is invalid (checksum did not verify)"
    done
    check leaf-only 1 1 "signed by untrusted certificate"
    check alone 1 1 "signed by untrusted certificate"
    check server 1 3 "signed by untrusted certificate"
    check future 1 3 "signed by untrusted certificate"
}

never
for p in rsa both cms cms-sha256 reordered expired; do
    check $p 1 3 "signed by untrusted certificate"
done
# The timestamp authority is not trusted either
check expired-stamped 1 0 "invalid signature"

# The whole output, and --verbose changes nothing (darlinghq/darling#1044); an .xip file is the same kind of archive
cp rsa.pkg "a b.xip"
"$pkgutil" --verbose --check-signature "a b.xip" >out || :
sed -e '/^           /s/[0-9A-F][0-9A-F]/H/g' out >got
line="H H H H H H H H H H H H H H H H H H H H H H "
last="H H H H H H H H H H"
rule="       ------------------------------------------------------------------------"
{
    printf 'Package "a b.xip":\n   Status: signed by untrusted certificate\n   Certificate Chain:\n'
    n=1
    for name in Installer Intermediate Root; do
        test $n = 1 || echo "$rule"
        printf '    %s. Darling Test %s\n       Expires: 2120-01-01 00:00:00 +0000\n       SHA256 Fingerprint:\n           %s\n           %s\n' $n $name "$line" "$last"
        n=$((n + 1))
    done
    echo
} >want
diff want got || { echo "FAIL output"; failed=1; }
# The fingerprint is that of the certificate
want=$(/usr/bin/openssl x509 -in root.pem -noout -fingerprint -sha256 | sed 's/.*=//' | tr -d ': \n')
got=$(tail -3 out | tr -d ' \n')
test "$want" = "$got" || { echo "FAIL fingerprint $got, want $want"; failed=1; }
# An expired certificate has no expiry date
"$pkgutil" --check-signature expired.pkg >out || :
test "$(grep -c Expires: out)" = 2 || { echo "FAIL expiry dates"; failed=1; }

status=0
"$pkgutil" --check-signature missing.pkg >out 2>&1 || status=$?
test "$status: $(cat out)" = "1: Package does not exist: missing.pkg" || { echo "FAIL missing: $(cat out)"; failed=1; }

# The system keychain of the guest is not touched, only its trust settings
if ! /usr/bin/sudo -n /usr/bin/security add-trusted-cert -d -r trustRoot root.pem; then
    echo "FAIL cannot trust the root certificate"
    exit 1
fi
trusted=1
never
for p in rsa both cms cms-sha256 reordered; do
    check $p 0 3 "signed by a certificate trusted by macOS"
done
check expired 1 3 "signed by a certificate that has since expired"
# A trusted timestamp shows that the certificate was valid when the package was signed ... or was not
check expired-stamped 0 3 "signed by a certificate trusted by macOS"
"$pkgutil" --check-signature expired-stamped.pkg >out
grep -qx '   Signed with a trusted timestamp on: 2017-05-06 07:08:09 +0000' out || { echo "FAIL timestamp"; failed=1; }
check expired-stamped-late 1 3 "signed by a certificate that has since expired"

test $failed = 0 || exit 1
echo PASS
