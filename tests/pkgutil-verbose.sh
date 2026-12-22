#!/bin/sh
# Run inside a Darling guest: pkgutil accepts --verbose and -v, and prints the same with them.
set -eu
pkgutil=${1:-/usr/sbin/pkgutil}
want=$("$pkgutil" --pkgs)
for option in --verbose -v; do
    # assigned first: a failure inside the test's own $(...) would go unnoticed when there are no receipts
    got=$("$pkgutil" "$option" --pkgs) || { echo "FAIL $option"; exit 1; }
    test "$got" = "$want" || { echo "FAIL $option"; exit 1; }
done
echo PASS
