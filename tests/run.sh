#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Integration tests for pkg, run in a throwaway PKG_ROOT with file:// sources.
# Usage: tests/run.sh [path/to/pkg]
set -u

PKG=$(cd "$(dirname "${1:-./pkg}")" && pwd)/$(basename "${1:-./pkg}")
[ -x "$PKG" ] || { echo "no pkg binary at $PKG (run make first)"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/pkg-test.XXXXXX")
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/dist" "$T/repo" "$T/src"
export PKG_PATH="$T/repo"
unset PKG_DB PKG_CACHE

pass=0 fail=0
check() {
	desc=$1
	shift
	if "$@" >/dev/null 2>&1; then
		pass=$((pass + 1))
		echo "ok   $desc"
	else
		fail=$((fail + 1))
		echo "FAIL $desc"
	fi
}

# newroot NAME: point PKG_ROOT at a fresh, empty root
newroot() {
	export PKG_ROOT="$T/root-$1"
	mkdir -p "$PKG_ROOT"
}

# mkpkg NAME VERSION DEPENDS BUILD [SHA256]: make a tarball and its recipe
mkpkg() {
	mkdir -p "$T/src/$1-$2"
	echo "$1 $2" >"$T/src/$1-$2/data.txt"
	tar -czf "$T/dist/$1-$2.tar.gz" -C "$T/src" "$1-$2"
	sum=${5:-$(sha256sum "$T/dist/$1-$2.tar.gz" | cut -d' ' -f1)}
	mkdir -p "$T/repo/$1"
	cat >"$T/repo/$1/recipe" <<EOF
# test recipe for $1
name = $1
version = $2
source = file://$T/dist/\${name}-\${version}.tar.gz
sha256 = $sum
depends = $3
build {
$4
}
EOF
}

has() { grep -qF -- "$2" "$1"; }
same() { [ "$(cat "$1")" = "$2" ]; }
before() { [ "$(grep -n -- "$2" "$1" | head -1 | cut -d: -f1)" -lt "$(grep -n -- "$3" "$1" | head -1 | cut -d: -f1)" ]; }
empty_tree() { [ -z "$(find "$1" -mindepth 1 -print -quit)" ]; }

mkpkg lib 1.0 "" '
mkdir -p "$DESTDIR/usr/lib" "$DESTDIR/usr/include"
cp data.txt "$DESTDIR/usr/include/foo.h"
cp data.txt "$DESTDIR/usr/lib/libfoo.so.1"
ln -s libfoo.so.1 "$DESTDIR/usr/lib/libfoo.so"'
mkpkg app 1.0 lib '
mkdir -p "$DESTDIR/usr/bin" "$DESTDIR/usr/share/app"
printf "#!/bin/sh\necho hi\n" >"$DESTDIR/usr/bin/app"
chmod 755 "$DESTDIR/usr/bin/app"
echo "$PKG_NAME $PKG_VERSION" >"$DESTDIR/usr/share/app/VERSION"'

echo "== install, query, remove"
newroot main
"$PKG" install app >"$T/out" 2>&1
check "install app succeeds" test $? -eq 0
check "dependency lib is installed before app" before "$T/out" "Installing lib" "Installing app"
check "plural file count" has "$T/out" "Installed lib 1.0 (3 files)"
check "file mode is preserved" test -x "$PKG_ROOT/usr/bin/app"
check "symlink is recreated as a symlink" test -L "$PKG_ROOT/usr/lib/libfoo.so"
check "PKG_NAME and PKG_VERSION reach the build" same "$PKG_ROOT/usr/share/app/VERSION" "app 1.0"
check "work dir is cleaned up" empty_tree "$PKG_ROOT/var/cache/pkg/work"
"$PKG" list >"$T/out"
check "list" same "$T/out" "app 1.0
lib 1.0"
"$PKG" files lib >"$T/out"
check "files" same "$T/out" "/usr/include/foo.h
/usr/lib/libfoo.so
/usr/lib/libfoo.so.1"
"$PKG" owner /usr/lib/libfoo.so.1 >"$T/out"
check "owner" same "$T/out" "/usr/lib/libfoo.so.1 is owned by lib 1.0"
"$PKG" owner "$PKG_ROOT/usr/bin/app" >"$T/out"
check "owner accepts a path with the root prefix" same "$T/out" "/usr/bin/app is owned by app 1.0"
check "owner of an unowned file fails" sh -c '! "$1" owner /etc/passwd' sh "$PKG"
"$PKG" info app >"$T/out"
check "info (installed)" same "$T/out" "name:      app
version:   1.0
depends:   lib
files:     2
installed: yes"
"$PKG" install lib >"$T/out"
check "reinstall reuses the verified cache" has "$T/out" "Using cached"
"$PKG" remove lib >"$T/out" 2>&1
check "removing lib while app needs it fails" test $? -ne 0
check "refusal names the dependent" has "$T/out" "pkg: lib is needed by: app"
check "lib files are still there" test -f "$PKG_ROOT/usr/lib/libfoo.so.1"
"$PKG" remove app >"$T/out" && "$PKG" remove lib >>"$T/out"
check "remove app then lib succeeds" test $? -eq 0
check "no files or empty dirs left behind" sh -c '[ -z "$(find "$1" -mindepth 1 ! -path "$1/var*" -print -quit)" ]' sh "$PKG_ROOT"
check "database is empty" sh -c '[ -z "$("$1" list)" ]' sh "$PKG"
"$PKG" info app >"$T/out"
check "info (not installed) reads the recipe" same "$T/out" "name:      app
version:   1.0
depends:   lib
installed: no"
"$PKG" install app >/dev/null 2>&1 && "$PKG" remove app lib >/dev/null
check "remove app lib in one command" sh -c '[ -z "$("$1" list)" ]' sh "$PKG"

echo "== upgrade"
"$PKG" install lib >/dev/null 2>&1
mkpkg lib 2.0 "" '
mkdir -p "$DESTDIR/usr/lib"
cp data.txt "$DESTDIR/usr/lib/libfoo.so.2"'
"$PKG" install lib >"$T/out" 2>&1
check "upgrade installs the new version" same "$PKG_ROOT/usr/lib/libfoo.so.2" "lib 2.0"
check "upgrade removes files the new version dropped" test ! -e "$PKG_ROOT/usr/include/foo.h"
check "upgrade removes dirs the new version dropped" test ! -e "$PKG_ROOT/usr/include"
"$PKG" files lib >"$T/out"
check "upgrade rewrites the file list" same "$T/out" "/usr/lib/libfoo.so.2"
"$PKG" remove lib >"$T/out"
check "singular file count" has "$T/out" "Removed lib 2.0 (1 file)"
mkpkg lib 1.0 "" '
mkdir -p "$DESTDIR/usr/lib" "$DESTDIR/usr/include"
cp data.txt "$DESTDIR/usr/include/foo.h"
cp data.txt "$DESTDIR/usr/lib/libfoo.so.1"
ln -s libfoo.so.1 "$DESTDIR/usr/lib/libfoo.so"'

echo "== merged /usr"
newroot merged
mkdir -p "$PKG_ROOT/usr/lib"
ln -s usr/lib "$PKG_ROOT/lib"
mkpkg mlib 1.0 "" '
mkdir -p "$DESTDIR/lib"
cp data.txt "$DESTDIR/lib/libm.so.1"'
"$PKG" install mlib >/dev/null 2>&1
check "install through lib -> usr/lib succeeds" test -f "$PKG_ROOT/usr/lib/libm.so.1"
check "lib is still a symlink after install" test -L "$PKG_ROOT/lib"
"$PKG" remove mlib >/dev/null
check "file is gone after remove" test ! -e "$PKG_ROOT/usr/lib/libm.so.1"
check "lib is still a symlink after remove" test -L "$PKG_ROOT/lib"
check "usr/lib still exists after remove" test -d "$PKG_ROOT/usr/lib"

echo "== failures"
newroot fail
mkpkg badsum 1.0 "" 'true' 0000000000000000000000000000000000000000000000000000000000000000
"$PKG" install badsum >"$T/out" 2>&1
check "bad sha256 fails" test $? -ne 0
check "mismatch shows expected and actual" sh -c 'grep -q "expected: 0000" "$1" && grep -q "actual: " "$1"' sh "$T/out"
check "bad download is deleted from the cache" test ! -e "$PKG_ROOT/var/cache/pkg/src/badsum/badsum-1.0.tar.gz"
mkpkg broken 1.0 "" 'echo building; false'
"$PKG" install broken >"$T/out" 2>&1
check "failing build fails" test $? -ne 0
check "failing build reports the kept work dir" has "$T/out" "work dir kept at $PKG_ROOT/var/cache/pkg/work/broken"
check "work dir is kept" test -f "$PKG_ROOT/var/cache/pkg/work/broken/src/broken-1.0/data.txt"
check "failed package is not recorded" sh -c '! "$1" info broken | grep -q "installed: yes"' sh "$PKG"
mkpkg clash 1.0 "" '
mkdir -p "$DESTDIR/usr/include"
cp data.txt "$DESTDIR/usr/include/foo.h"'
mv "$T/repo/clash/recipe" "$T/repo/clash.recipe" && rmdir "$T/repo/clash"
"$PKG" install lib >/dev/null 2>&1
"$PKG" install clash >"$T/out" 2>&1
check "file conflict is refused" test $? -ne 0
check "conflict names the owner" has "$T/out" "/usr/include/foo.h is already owned by lib"
check "conflicting file is untouched" same "$PKG_ROOT/usr/include/foo.h" "lib 1.0"
mkpkg selfish 1.0 selfish 'true'
"$PKG" install selfish >"$T/out" 2>&1
check "self-dependency is a cycle" has "$T/out" "pkg: dependency cycle: selfish -> selfish"
mkpkg cyca 1.0 cycb 'true'
mkpkg cycb 1.0 cyca 'true'
"$PKG" install cyca >"$T/out" 2>&1
check "two-package cycle shows the chain" has "$T/out" "pkg: dependency cycle: cyca -> cycb -> cyca"
printf 'name = bad\nversion = 1\nsource = file:///x\nsha256 = abc\nbuild {\ntrue\n}\n' >"$T/repo/bad.recipe"
"$PKG" install bad >"$T/out" 2>&1
check "malformed sha256 is reported with file:line" has "$T/out" "bad.recipe:4: sha256 must be 64 hex characters"
printf 'name = nobuild\nversion = 1\nsource = file:///x\n' >"$T/repo/nobuild.recipe"
"$PKG" install nobuild >"$T/out" 2>&1
check "missing keys are reported" has "$T/out" "nobuild.recipe: missing required key 'sha256'"

echo "== locking"
newroot lock
mkpkg slow 1.0 "" "touch '$T/slow.started'; sleep 2
mkdir -p \"\$DESTDIR/usr/share\"
cp data.txt \"\$DESTDIR/usr/share/slow\""
"$PKG" install slow >"$T/lock1" 2>&1 &
first=$!
i=0
while [ ! -e "$T/slow.started" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
"$PKG" install lib >"$T/lock2" 2>&1
second=$?
wait $first
check "first pkg finishes" test $? -eq 0
check "second pkg finishes" test $second -eq 0
check "second pkg waited for the lock" has "$T/lock2" "==> waiting for another pkg to finish"
check "waiting message is printed once" test "$(grep -c waiting "$T/lock2")" -eq 1

echo
echo "$pass passed, $fail failed"
[ $fail -eq 0 ]
