# Receipt and BOM names stay inside their directories
mkdir "$w/target/good" "$w/target/id" "$w/target/bom"

# Identifiers that real packages use keep working, spaces and dots included
for id in org.darling.host-test_1 "My Package (beta)" ..; do
	python3 -I "$tests/make-bundle.py" "$w/good.pkg" "$id" /good --file file --bom file
	check "install '$id'" install_pkg good
	check "receipt of '$id'" test -f "$receipts/$id.plist"
	check "uninstall '$id'" run uninstaller "$id"
	check "file of '$id' removed" absent "$w/target/good/file"
	rm -r "$w/good.pkg"
done

# A package identifier must not name a path
package escape ../../escape /id "--file file --bom file"
check "identifier with ../ is refused" eval '! install_pkg escape'
check "no receipt outside the receipts directory" absent "$w/escape.plist"
check "no BOM outside the receipts directory" absent "$w/escape.bom"
check "the refused package writes no payload" absent "$w/target/id/file"

# The refusal comes before the package's scripts and their temporary directory
package scripted ../../scripted /id "--file scripted"
mkdir "$w/scripted.pkg/Contents/Resources"
printf '#!/bin/sh\ntouch "%s"\n' "$w/preflight-ran" >"$w/scripted.pkg/Contents/Resources/preflight"
chmod 755 "$w/scripted.pkg/Contents/Resources/preflight"
script_dirs() { ls -d /tmp/installer?????? 2>/dev/null | wc -l; }
before=$(script_dirs)
check "a scripted package with a bad identifier is refused" eval '! install_pkg scripted'
check "its preflight does not run" absent "$w/preflight-ran"
check "it leaves no scripts directory" test "$(script_dirs)" = "$before"

# Neither must an identifier given on the command line. The files outside are a copy of a real
# receipt, so a tool that followed the path would act on them.
python3 -I "$tests/make-bundle.py" "$w/kept.pkg" org.darling.host-test.kept /good --file kept --bom kept
check "install the package whose receipt is copied out" install_pkg kept
for tool in "pkgutil --forget" uninstaller; do
	cp "$receipts/org.darling.host-test.kept.plist" "$w/victim.plist"
	cp "$receipts/org.darling.host-test.kept.bom" "$w/victim.bom"
	check "$tool refuses ../../victim" eval "! run $tool ../../victim"
	check "$tool leaves files outside the receipts directory" test -f "$w/victim.plist" -a -f "$w/victim.bom"
	check "$tool leaves the files that forged receipt names" test -f "$w/target/good/kept"
done

# BOM names are single path components
printf 'sentinel\n' >"$w/target/sentinel-name"
printf 'sentinel\n' >"$w/target/sentinel-dir"
package bom org.darling.host-test.bom /bom "--file file --bom file --bom ../sentinel-name --bom ..:sentinel-dir"
check "install package with climbing BOM names" install_pkg bom
check "uninstall it" run uninstaller org.darling.host-test.bom
check "its own file is removed" absent "$w/target/bom/file"
check "a BOM name with a slash removes nothing outside" test -f "$w/target/sentinel-name"
check "a BOM directory named .. removes nothing outside" test -f "$w/target/sentinel-dir"
