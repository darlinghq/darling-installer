# The install location stays inside the target
mkdir "$w/outside"
package location org.darling.host-test.location /../outside "--file file"
check "install location with .. is refused" eval '! install_pkg location'
check "nothing is written outside the target" absent "$w/outside/file"
