#!/bin/sh
# Run inside a Darling guest: pkgutil accepts --verbose and -v, which add a heading and indent what is listed.
set -eu
pkgutil=${1:-pkgutil}
# The status is 1 when there are no receipts
want=$(echo "Active packages on '/':"; "$pkgutil" --pkgs | sed 's/^/	/')
for option in --verbose -v; do
    got=$("$pkgutil" "$option" --pkgs) || test $? = 1
    test "$got" = "$want" || { echo "FAIL $option"; exit 1; }
done
echo PASS
