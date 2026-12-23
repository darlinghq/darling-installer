# A directory the payload does not list is searchable; a listed one gets its own mode
saved_umask=$(umask)
mode_is() { test "$(stat -c %a "$w/target/$1" 2>/dev/null)" = "$2"; }
for mask in 022 000 077; do
	umask "$mask"
	parent=$(printf '%o' $((0755 & ~0$mask)))
	for mode in 700 775; do
		own=$(printf '%o' $((0$mode & ~0$mask)))
		name="dirs-$mask-$mode"
		package "$name" "org.darling.host-test.$name" "/$name/loc" "--dir $mode:. --file sub/file --dir $mode:slash/"
		check "umask $mask, mode $mode: install" install_pkg "$name"
		check "umask $mask, mode $mode: the file is installed" test -f "$w/target/$name/loc/sub/file"
		check "umask $mask, mode $mode: unlisted parent above has $parent" mode_is "$name" "$parent"
		check "umask $mask, mode $mode: unlisted parent below has $parent" mode_is "$name/loc/sub" "$parent"
		check "umask $mask, mode $mode: the . entry has $own" mode_is "$name/loc" "$own"
		check "umask $mask, mode $mode: the entry with a trailing slash has $own" mode_is "$name/loc/slash" "$own"
	done
done

# Entries after a "." entry still go where they are named
umask 022
package after org.darling.host-test.after /after/loc "--dir 700:. --dir 750:sub --file sub/file --link sub/link:file"
check "after a . entry: install" install_pkg after
check "after a . entry: the . entry has 700" mode_is after/loc 700
check "after a . entry: the directory has 750" mode_is after/loc/sub 750
check "after a . entry: the file has 644" mode_is after/loc/sub/file 644
check "after a . entry: the file's contents" eval 'test "$(cat "$w/target/after/loc/sub/file")" = payload'
check "after a . entry: the symlink" eval 'test "$(readlink "$w/target/after/loc/sub/link")" = file'
umask "$saved_umask"
