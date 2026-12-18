#!/bin/sh
set -eu
umask 022
# Run inside a disposable Darling guest as its ordinary user.
test "$#" -le 1
installer=${1:-/usr/sbin/installer}
d=$(/usr/bin/mktemp -d /private/tmp/darling-scripted.XXXXXX)
tag=${d##*.}
good_id="org.darling.project.script-smoke.$tag"
bad_id="org.darling.project.script-signal.$tag"
cleanup() {
    /usr/bin/pkgutil --forget "$good_id" >/dev/null 2>&1 || :
    /usr/bin/pkgutil --forget "$bad_id" >/dev/null 2>&1 || :
    rm -r "$d"
}
trap cleanup EXIT
build_package(){
    work="$d/$1"
    identifier="$2"
    mkdir "$work" "$work/files" "$work/scripts" "$work/archive" "$work/target"
    cp "$d/$1-preinstall" "$work/scripts/preinstall"
    cp "$d/postinstall" "$work/scripts/postinstall"
    chmod 0755 "$work/scripts/preinstall" "$work/scripts/postinstall"
    printf '%s\n' 'Darling scripted payload' >"$work/files/payload.txt"
    (cd "$work/files"; printf '%s\n' payload.txt | /usr/bin/cpio -o -H odc | /usr/bin/gzip -c) >"$work/archive/Payload"
    (cd "$work/scripts"; printf '%s\n' preinstall postinstall | /usr/bin/cpio -o -H odc | /usr/bin/gzip -c) >"$work/archive/Scripts"
    printf '%s\n' "<pkg-info format-version=\"2\" identifier=\"$identifier\" version=\"1\" install-location=\"/\" auth=\"none\"><payload installKBytes=\"1\" numberOfFiles=\"1\"/><scripts><preinstall file=\"./preinstall\"/><postinstall file=\"./postinstall\"/></scripts></pkg-info>" >"$work/archive/PackageInfo"
    (cd "$work/archive"; /usr/bin/xar -cf "$work/application.pkg" PackageInfo Payload Scripts)
}
cat >"$d/good-preinstall" <<'SCRIPT'
#!/bin/sh
set -eu
test ! -e "$DSTVOLUME/payload.txt"
printf 'preinstall\n' >"$DSTVOLUME/preinstall.marker"
SCRIPT
cat >"$d/postinstall" <<'SCRIPT'
#!/bin/sh
set -eu
/usr/bin/grep -qx 'Darling scripted payload' "$DSTVOLUME/payload.txt"
printf 'postinstall\n' >"$DSTVOLUME/postinstall.marker"
SCRIPT
cat >"$d/signal-preinstall" <<'SCRIPT'
#!/bin/sh
set -eu
printf 'started\n' >"$DSTVOLUME/signal.marker"
kill -TERM "$$"
exit 41
SCRIPT
build_package good "$good_id"
build_package signal "$bad_id"
good="$d/good"
bad="$d/signal"
good_result=0
"$installer" -pkg "$good/application.pkg" -target "$good/target" >"$good/install.log" 2>&1 || good_result=$?
cat "$good/install.log"
test "$good_result" -eq 0
/usr/bin/cmp "$good/files/payload.txt" "$good/target/payload.txt"
/usr/bin/grep -qx preinstall "$good/target/preinstall.marker"
/usr/bin/grep -qx postinstall "$good/target/postinstall.marker"
/usr/bin/pkgutil --pkg-info "$good_id"
bad_result=0
"$installer" -pkg "$bad/application.pkg" -target "$bad/target" >"$bad/install.log" 2>&1 || bad_result=$?
cat "$bad/install.log"
/usr/bin/grep -qx started "$bad/target/signal.marker"
test "$bad_result" -ne 0
/usr/bin/grep -qF 'The script has terminated with exit code 143' "$bad/install.log"
test ! -e "$bad/target/payload.txt"
test ! -e "$bad/target/postinstall.marker"
if /usr/bin/pkgutil --pkg-info "$bad_id"; then
    exit 43
fi
