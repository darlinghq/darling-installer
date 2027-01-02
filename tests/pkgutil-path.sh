#!/bin/sh
# Run inside a Darling guest: scripts call pkgutil by the path it has on macOS.
set -eu
# The status is 1 when there are no receipts
want=$(pkgutil --pkgs; echo $?)
got=$(/usr/sbin/pkgutil --pkgs; echo $?)
test "$got" = "$want" || { echo "FAIL /usr/sbin/pkgutil prints something else"; exit 1; }
echo PASS
