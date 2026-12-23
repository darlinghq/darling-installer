#!/bin/sh
# Run inside a Darling guest: scripts call pkgutil by the path it has on macOS.
set -eu
want=$(pkgutil --pkgs)
got=$(/usr/sbin/pkgutil --pkgs) || { echo "FAIL /usr/sbin/pkgutil"; exit 1; }
test "$got" = "$want" || { echo "FAIL /usr/sbin/pkgutil prints something else"; exit 1; }
echo PASS
