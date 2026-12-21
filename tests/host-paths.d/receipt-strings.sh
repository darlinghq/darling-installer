# Receipt strings come back byte for byte, whatever their UTF-8 length
eacute=$(printf '\303\251')                        # 2 bytes
cjk=$(printf '\346\227\245\346\234\254')           # 3 bytes each, nothing shorter
emoji=$(printf '\360\237\223\246')                 # 4 bytes, a surrogate pair
decomposed=$(printf 'e\314\201')                   # e and a combining accent, kept as is
pkg_info() { "$w/build/pkgutil" --pkg-info "$1" 2>>"$w/tools.log"; }
n=0
for id in "org.$eacute.probe" "$cjk" "org.$emoji.probe" "org.$decomposed.probe"; do
	n=$((n + 1))
	package "utf$n" "$id" / "--file utf$n --bom utf$n"
	check "install '$id'" install_pkg "utf$n"
	check "pkgutil prints '$id' whole" eval 'pkg_info "$id" | grep -qxF "package-id: $id"'
	check "uninstall '$id'" run uninstaller "$id"
done

# A prefix that lost its last bytes would name the sibling directory "dat"
prefix="$w/$eacute$eacute/data"
mkdir -p "$prefix" "$w/$eacute$eacute/dat"
printf 'sentinel\n' >"$w/$eacute$eacute/dat/ufile"
package prefix org.darling.host-test.prefix / "--file ufile --bom ufile"
check "install into a non-ASCII target" eval '"$w/build/installer" -pkg "$w/prefix.pkg" -target "$prefix" >"$w/prefix.log" 2>&1'
check "pkgutil prints the whole prefix" eval 'pkg_info org.darling.host-test.prefix | grep -qxF "location: $prefix/"'
check "uninstall it" run uninstaller org.darling.host-test.prefix
check "its file is removed" absent "$prefix/ufile"
check "the same name next to the prefix stays" test -f "$w/$eacute$eacute/dat/ufile"

# Receipts written by hand: empty and missing strings, and a prefix that is not valid UTF-16
receipt() { # identifier, prefix ("surrogate": a lone one, "missing": no key), BOM entry
	python3 -I -c '
import datetime, plistlib, sys
path, prefix = sys.argv[1], sys.argv[2]
info = {"PackageIdentifier": "x", "PackageVersion": "", "InstallDate": datetime.datetime(2026, 1, 1),
        "InstallPrefixPath": "\u00e9" if prefix == "surrogate" else prefix}
data = plistlib.dumps(info, fmt=plistlib.FMT_BINARY)
if prefix == "missing":
    del info["InstallPrefixPath"]
    data = plistlib.dumps(info, fmt=plistlib.FMT_BINARY)
if prefix == "surrogate":
    assert data.count(b"\x00\xe9") == 1
    data = data.replace(b"\x00\xe9", b"\xd8\x00")
open(path, "wb").write(data)' "$receipts/$1.plist" "$2"
	python3 -I "$tests/make-bundle.py" "$w/$1.pkg" "$1" / --bom "$3"
	cp "$w/$1.pkg/Contents/Archive.bom" "$receipts/$1.bom"
}
receipt org.darling.host-test.empty "" unused
check "an empty version and a missing file name are read" eval 'pkg_info org.darling.host-test.empty | grep -qx "version: "'
# An unreadable prefix must not turn into "", which would make the BOM names absolute paths
printf 'sentinel\n' >"$w/root-sentinel"
receipt org.darling.host-test.bad surrogate "$(printf '%s' "${w#/}/root-sentinel" | tr / :)"
check "pkgutil reports a prefix it cannot convert" eval '! pkg_info org.darling.host-test.bad >/dev/null'
check "uninstaller refuses that receipt" eval '! run uninstaller org.darling.host-test.bad'
check "nothing is removed from the root" test -f "$w/root-sentinel"

# Without a prefix nothing is removed, on uninstall or upgrade; the receipt can still be read and dropped
chain=$(printf '%s' "${w#/}/root-sentinel" | tr / :)
for kind in empty missing; do
	id="org.darling.host-test.$kind-prefix"
	prefix_value=""
	if [ "$kind" = missing ]; then prefix_value=missing; fi
	package "$kind-upgrade" "$id" / "--file $kind-new"
	receipt "$id" "$prefix_value" "$chain"
	check "$kind prefix: upgrade is refused" eval '! install_pkg "$kind-upgrade"'
	check "$kind prefix: upgrade says why" grep -q "no InstallPrefixPath" "$w/$kind-upgrade.log"
	check "$kind prefix: upgrade writes no payload" absent "$w/target/$kind-new"
	check "$kind prefix: upgrade removes nothing from the root" test -f "$w/root-sentinel"
	printf 'sentinel\n' >"$w/root-sentinel"
	# Written again: an upgrade that was not refused has replaced the receipt
	rm -r "$w/$id.pkg"
	receipt "$id" "$prefix_value" "$chain"
	check "$kind prefix: uninstaller refuses" eval '! run uninstaller "$id"'
	check "$kind prefix: uninstaller removes nothing from the root" test -f "$w/root-sentinel"
	check "$kind prefix: the receipt stays" test -f "$receipts/$id.plist"
	check "$kind prefix: pkg-info still reads it" eval 'pkg_info "$id" | grep -qx "location: "'
	check "$kind prefix: pkgutil --forget drops it" run pkgutil --forget "$id"
	check "$kind prefix: the receipt is gone" absent "$receipts/$id.plist"
	printf 'sentinel\n' >"$w/root-sentinel"
done

# "/" is a prefix like any other
receipt org.darling.host-test.root-prefix / "$chain"
check "prefix /: uninstall" run uninstaller org.darling.host-test.root-prefix
check "prefix /: the file the BOM names is removed" absent "$w/root-sentinel"
