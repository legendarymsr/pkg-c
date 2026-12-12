/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Integration tests for pkg, run in a throwaway PKG_ROOT with file:// sources.
 * Usage: tests/run [path/to/pkg]
 */
#define _XOPEN_SOURCE 700
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { APPEND = 1, MERGE = 2 };

static char pkgbin[PATH_MAX], tmp[PATH_MAX], root[PATH_MAX], outfile[PATH_MAX];
static int pass, nfail;

static void cleanup(void);

static void fatal(const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "tests: ");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");
	cleanup();
	exit(1);
}

/* printf into one of a few rotating static buffers, for short-lived paths. */
static const char *fmt(const char *f, ...)
{
	static char buf[16][PATH_MAX];
	static int next;
	char *b = buf[next++ % 16];
	va_list ap;

	va_start(ap, f);
	if (vsnprintf(b, PATH_MAX, f, ap) >= PATH_MAX)
		fatal("path too long");
	va_end(ap);
	return b;
}

/* printf into a fresh malloc'd string. */
static char *xfmt(const char *f, ...)
{
	va_list ap;
	int n;
	char *s;

	va_start(ap, f);
	n = vsnprintf(NULL, 0, f, ap);
	va_end(ap);
	if (n < 0 || !(s = malloc((size_t)n + 1)))
		fatal("out of memory");
	va_start(ap, f);
	vsnprintf(s, (size_t)n + 1, f, ap);
	va_end(ap);
	return s;
}

static int rm_cb(const char *p, const struct stat *sb, int type, struct FTW *w)
{
	(void)sb; (void)type; (void)w;
	return remove(p);
}

static void cleanup(void)
{
	if (*tmp)
		nftw(tmp, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
	*tmp = 0;
}

static void mkdir_p(const char *path)
{
	char p[PATH_MAX], *s;

	snprintf(p, sizeof p, "%s", path);
	for (s = p + 1; (s = strchr(s, '/')); *s++ = '/') {
		*s = 0;
		if (mkdir(p, 0777) < 0 && errno != EEXIST)
			fatal("mkdir %s: %s", p, strerror(errno));
	}
	if (mkdir(p, 0777) < 0 && errno != EEXIST)
		fatal("mkdir %s: %s", p, strerror(errno));
}

static void put(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");

	if (!f || fputs(text, f) == EOF || fclose(f) == EOF)
		fatal("write %s: %s", path, strerror(errno));
}

/* Whole file as a string with trailing newlines cut; "" if unreadable. */
static char *slurp(const char *path)
{
	FILE *f = fopen(path, "r");
	size_t n = 0, cap = 256, got;
	char *buf = malloc(cap);

	if (!buf)
		fatal("out of memory");
	if (f) {
		while ((got = fread(buf + n, 1, cap - n - 1, f)) > 0) {
			n += got;
			if (cap - n < 2 && !(buf = realloc(buf, cap *= 2)))
				fatal("out of memory");
		}
		fclose(f);
	}
	while (n && buf[n - 1] == '\n')
		n--;
	buf[n] = 0;
	return buf;
}

static pid_t spawn(char *const argv[], const char *out, int flags)
{
	pid_t pid = fork();
	int fd, nul;

	if (pid < 0)
		fatal("fork: %s", strerror(errno));
	if (pid == 0) {
		fd = open(out ? out : "/dev/null", O_WRONLY | O_CREAT | ((flags & APPEND) ? O_APPEND : O_TRUNC), 0644);
		nul = open("/dev/null", O_WRONLY);
		if (fd < 0 || nul < 0 || dup2(fd, 1) < 0 || dup2((flags & MERGE) ? fd : nul, 2) < 0)
			_exit(126);
		execvp(argv[0], argv);
		_exit(127);
	}
	return pid;
}

static int reap(pid_t pid)
{
	int st;

	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			fatal("waitpid: %s", strerror(errno));
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* Start pkg with a NULL-terminated argument list; output goes to out. */
static pid_t pkg_start(const char *out, int flags, ...)
{
	char *argv[16];
	int n = 1;
	va_list ap;

	argv[0] = pkgbin;
	va_start(ap, flags);
	while (n < 15 && (argv[n] = va_arg(ap, char *)))
		n++;
	va_end(ap);
	argv[n] = NULL;
	return spawn(argv, out, flags);
}

#define pkg(out, flags, ...) reap(pkg_start(out, flags, __VA_ARGS__, (char *)NULL))

static void check(const char *desc, int ok)
{
	if (ok)
		pass++;
	else
		nfail++;
	printf("%s %s\n", ok ? "ok  " : "FAIL", desc);
}

static int has(const char *file, const char *needle)
{
	char *s = slurp(file);
	int r = strstr(s, needle) != NULL;

	free(s);
	return r;
}

static int same(const char *file, const char *want)
{
	char *s = slurp(file);
	size_t n = strlen(want);
	int r;

	while (n && want[n - 1] == '\n')
		n--;
	r = strlen(s) == n && !strncmp(s, want, n);
	free(s);
	return r;
}

/* Is the first occurrence of a before the first occurrence of b? */
static int before(const char *file, const char *a, const char *b)
{
	char *s = slurp(file);
	char *pa = strstr(s, a), *pb = strstr(s, b);
	int r = pa && pb && pa < pb;

	free(s);
	return r;
}

static int count_lines_with(const char *file, const char *needle)
{
	char *s = slurp(file), *line, *save;
	int n = 0;

	for (line = strtok_r(s, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
		if (strstr(line, needle))
			n++;
	free(s);
	return n;
}

static int is_file(const char *p) { struct stat st; return !stat(p, &st) && S_ISREG(st.st_mode); }
static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static int is_link(const char *p) { struct stat st; return !lstat(p, &st) && S_ISLNK(st.st_mode); }
static int exists(const char *p) { struct stat st; return !stat(p, &st); }

/* True if dir is missing or has nothing in it. */
static int empty_tree(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	int empty = 1;

	if (!d)
		return 1;
	while ((e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			empty = 0;
	closedir(d);
	return empty;
}

static const char *skip_prefix;
static int stray;

static int stray_cb(const char *p, const struct stat *sb, int type, struct FTW *w)
{
	(void)sb; (void)type;
	if (w->level > 0 && strncmp(p, skip_prefix, strlen(skip_prefix)))
		stray++;
	return 0;
}

/* Is there nothing under dir except dir/var...? */
static int only_var_left(const char *dir)
{
	skip_prefix = fmt("%s/var", dir);
	stray = 0;
	nftw(dir, stray_cb, 16, FTW_PHYS);
	return stray == 0;
}

static int list_is_empty(void)
{
	const char *out = fmt("%s/listout", tmp);
	char *s;
	int r;

	pkg(out, 0, "list");
	s = slurp(out);
	r = !*s;
	free(s);
	return r;
}

static void newroot(const char *name)
{
	strcpy(root, fmt("%s/root-%s", tmp, name));
	setenv("PKG_ROOT", root, 1);
	mkdir_p(root);
}

static void sha256_of(const char *file, char sum[65])
{
	const char *out = fmt("%s/sum", tmp);
	char *argv[] = { "sha256sum", "--", (char *)file, NULL };
	char *s;

	if (reap(spawn(argv, out, 0)) != 0)
		fatal("sha256sum failed on %s", file);
	s = slurp(out);
	snprintf(sum, 65, "%s", s);
	free(s);
}

/* Make a tarball and its recipe. sha is the recipe's sha256, or NULL for the real one. */
static void mkpkg(const char *name, const char *ver, const char *deps, const char *build, const char *sha)
{
	const char *srcdir = fmt("%s/src/%s-%s", tmp, name, ver);
	const char *tarball = fmt("%s/dist/%s-%s.tar.gz", tmp, name, ver);
	const char *rdir = fmt("%s/repo/%s", tmp, name);
	char *targv[] = { "tar", "-czf", (char *)tarball, "-C", (char *)fmt("%s/src", tmp),
			  (char *)fmt("%s-%s", name, ver), NULL };
	char sum[65], *text, line[256];

	mkdir_p(srcdir);
	snprintf(line, sizeof line, "%s %s\n", name, ver);
	put(fmt("%s/data.txt", srcdir), line);
	if (reap(spawn(targv, NULL, 0)) != 0)
		fatal("tar failed for %s-%s", name, ver);
	if (!sha) {
		sha256_of(tarball, sum);
		sha = sum;
	}
	mkdir_p(rdir);
	text = xfmt(
		 "# test recipe for %s\n"
		 "name = %s\n"
		 "version = %s\n"
		 "source = file://%s/dist/${name}-${version}.tar.gz\n"
		 "sha256 = %s\n"
		 "depends = %s\n"
		 "build {\n%s\n}\n",
		 name, name, ver, tmp, sha, deps, build);
	put(fmt("%s/recipe", rdir), text);
	free(text);
}

#define LIB1_BUILD \
	"\nmkdir -p \"$DESTDIR/usr/lib\" \"$DESTDIR/usr/include\"\n" \
	"cp data.txt \"$DESTDIR/usr/include/foo.h\"\n" \
	"cp data.txt \"$DESTDIR/usr/lib/libfoo.so.1\"\n" \
	"ln -s libfoo.so.1 \"$DESTDIR/usr/lib/libfoo.so\""

static void test_install_remove(void)
{
	const char *out = outfile;
	int rc;

	puts("== install, query, remove");
	newroot("main");
	rc = pkg(out, MERGE, "install", "app");
	check("install app succeeds", rc == 0);
	check("dependency lib is installed before app", before(out, "Installing lib", "Installing app"));
	check("plural file count", has(out, "Installed lib 1.0 (3 files)"));
	check("file mode is preserved", !access(fmt("%s/usr/bin/app", root), X_OK));
	check("symlink is recreated as a symlink", is_link(fmt("%s/usr/lib/libfoo.so", root)));
	check("PKG_NAME and PKG_VERSION reach the build", same(fmt("%s/usr/share/app/VERSION", root), "app 1.0"));
	check("work dir is cleaned up", empty_tree(fmt("%s/var/cache/pkg/work", root)));
	pkg(out, 0, "list");
	check("list", same(out, "app 1.0\nlib 1.0"));
	pkg(out, 0, "files", "lib");
	check("files", same(out, "/usr/include/foo.h\n/usr/lib/libfoo.so\n/usr/lib/libfoo.so.1"));
	pkg(out, 0, "owner", "/usr/lib/libfoo.so.1");
	check("owner", same(out, "/usr/lib/libfoo.so.1 is owned by lib 1.0"));
	pkg(out, 0, "owner", fmt("%s/usr/bin/app", root));
	check("owner accepts a path with the root prefix", same(out, "/usr/bin/app is owned by app 1.0"));
	check("owner of an unowned file fails", pkg(NULL, 0, "owner", "/etc/passwd") != 0);
	pkg(out, 0, "info", "app");
	check("info (installed)", same(out, "name:      app\nversion:   1.0\ndepends:   lib\nfiles:     2\ninstalled: yes"));
	pkg(out, 0, "install", "lib");
	check("reinstall reuses the verified cache", has(out, "Using cached"));
	rc = pkg(out, MERGE, "remove", "lib");
	check("removing lib while app needs it fails", rc != 0);
	check("refusal names the dependent", has(out, "pkg: lib is needed by: app"));
	check("lib files are still there", is_file(fmt("%s/usr/lib/libfoo.so.1", root)));
	rc = pkg(out, 0, "remove", "app");
	if (rc == 0)
		rc = pkg(out, APPEND, "remove", "lib");
	check("remove app then lib succeeds", rc == 0);
	check("no files or empty dirs left behind", only_var_left(root));
	check("database is empty", list_is_empty());
	pkg(out, 0, "info", "app");
	check("info (not installed) reads the recipe", same(out, "name:      app\nversion:   1.0\ndepends:   lib\ninstalled: no"));
	if (pkg(NULL, MERGE, "install", "app") == 0)
		pkg(NULL, 0, "remove", "app", "lib");
	check("remove app lib in one command", list_is_empty());
}

static void test_upgrade(void)
{
	const char *out = outfile;

	puts("== upgrade");
	pkg(NULL, MERGE, "install", "lib");
	mkpkg("lib", "2.0", "",
	      "\nmkdir -p \"$DESTDIR/usr/lib\"\n"
	      "cp data.txt \"$DESTDIR/usr/lib/libfoo.so.2\"", NULL);
	pkg(out, MERGE, "install", "lib");
	check("upgrade installs the new version", same(fmt("%s/usr/lib/libfoo.so.2", root), "lib 2.0"));
	check("upgrade removes files the new version dropped", !exists(fmt("%s/usr/include/foo.h", root)));
	check("upgrade removes dirs the new version dropped", !exists(fmt("%s/usr/include", root)));
	pkg(out, 0, "files", "lib");
	check("upgrade rewrites the file list", same(out, "/usr/lib/libfoo.so.2"));
	pkg(out, 0, "remove", "lib");
	check("singular file count", has(out, "Removed lib 2.0 (1 file)"));
	mkpkg("lib", "1.0", "", LIB1_BUILD, NULL);
}

static void test_merged_usr(void)
{
	puts("== merged /usr");
	newroot("merged");
	mkdir_p(fmt("%s/usr/lib", root));
	if (symlink("usr/lib", fmt("%s/lib", root)) < 0)
		fatal("symlink: %s", strerror(errno));
	mkpkg("mlib", "1.0", "",
	      "\nmkdir -p \"$DESTDIR/lib\"\n"
	      "cp data.txt \"$DESTDIR/lib/libm.so.1\"", NULL);
	pkg(NULL, MERGE, "install", "mlib");
	check("install through lib -> usr/lib succeeds", is_file(fmt("%s/usr/lib/libm.so.1", root)));
	check("lib is still a symlink after install", is_link(fmt("%s/lib", root)));
	pkg(NULL, 0, "remove", "mlib");
	check("file is gone after remove", !exists(fmt("%s/usr/lib/libm.so.1", root)));
	check("lib is still a symlink after remove", is_link(fmt("%s/lib", root)));
	check("usr/lib still exists after remove", is_dir(fmt("%s/usr/lib", root)));
}

static void test_failures(void)
{
	const char *out = outfile;
	int rc;

	puts("== failures");
	newroot("fail");
	mkpkg("badsum", "1.0", "", "true", "0000000000000000000000000000000000000000000000000000000000000000");
	rc = pkg(out, MERGE, "install", "badsum");
	check("bad sha256 fails", rc != 0);
	check("mismatch shows expected and actual", has(out, "expected: 0000") && has(out, "actual: "));
	check("bad download is deleted from the cache", !exists(fmt("%s/var/cache/pkg/src/badsum/badsum-1.0.tar.gz", root)));
	mkpkg("broken", "1.0", "", "echo building; false", NULL);
	rc = pkg(out, MERGE, "install", "broken");
	check("failing build fails", rc != 0);
	check("failing build reports the kept work dir",
	      has(out, fmt("work dir kept at %s/var/cache/pkg/work/broken", root)));
	check("work dir is kept", is_file(fmt("%s/var/cache/pkg/work/broken/src/broken-1.0/data.txt", root)));
	pkg(out, 0, "info", "broken");
	check("failed package is not recorded", !has(out, "installed: yes"));
	mkpkg("clash", "1.0", "",
	      "\nmkdir -p \"$DESTDIR/usr/include\"\n"
	      "cp data.txt \"$DESTDIR/usr/include/foo.h\"", NULL);
	if (rename(fmt("%s/repo/clash/recipe", tmp), fmt("%s/repo/clash.recipe", tmp)) < 0 ||
	    rmdir(fmt("%s/repo/clash", tmp)) < 0)
		fatal("cannot move the clash recipe");
	pkg(NULL, MERGE, "install", "lib");
	rc = pkg(out, MERGE, "install", "clash");
	check("file conflict is refused", rc != 0);
	check("conflict names the owner", has(out, "/usr/include/foo.h is already owned by lib"));
	check("conflicting file is untouched", same(fmt("%s/usr/include/foo.h", root), "lib 1.0"));
	mkpkg("selfish", "1.0", "selfish", "true", NULL);
	pkg(out, MERGE, "install", "selfish");
	check("self-dependency is a cycle", has(out, "pkg: dependency cycle: selfish -> selfish"));
	mkpkg("cyca", "1.0", "cycb", "true", NULL);
	mkpkg("cycb", "1.0", "cyca", "true", NULL);
	pkg(out, MERGE, "install", "cyca");
	check("two-package cycle shows the chain", has(out, "pkg: dependency cycle: cyca -> cycb -> cyca"));
	put(fmt("%s/repo/bad.recipe", tmp),
	    "name = bad\nversion = 1\nsource = file:///x\nsha256 = abc\nbuild {\ntrue\n}\n");
	pkg(out, MERGE, "install", "bad");
	check("malformed sha256 is reported with file:line", has(out, "bad.recipe:4: sha256 must be 64 hex characters"));
	put(fmt("%s/repo/nobuild.recipe", tmp), "name = nobuild\nversion = 1\nsource = file:///x\n");
	pkg(out, MERGE, "install", "nobuild");
	check("missing keys are reported", has(out, "nobuild.recipe: missing required key 'sha256'"));
}

static void test_locking(void)
{
	char lock1[PATH_MAX], lock2[PATH_MAX], started[PATH_MAX], *build;
	struct timespec tick = { 0, 100000000 };
	pid_t first;
	int i, second;

	puts("== locking");
	strcpy(lock1, fmt("%s/lock1", tmp));
	strcpy(lock2, fmt("%s/lock2", tmp));
	strcpy(started, fmt("%s/slow.started", tmp));
	newroot("lock");
	build = xfmt(
		 "touch '%s'; sleep 2\n"
		 "mkdir -p \"$DESTDIR/usr/share\"\n"
		 "cp data.txt \"$DESTDIR/usr/share/slow\"", started);
	mkpkg("slow", "1.0", "", build, NULL);
	free(build);
	first = pkg_start(lock1, MERGE, "install", "slow", (char *)NULL);
	for (i = 0; !exists(started) && i < 100; i++)
		nanosleep(&tick, NULL);
	second = pkg(lock2, MERGE, "install", "lib");
	check("first pkg finishes", reap(first) == 0);
	check("second pkg finishes", second == 0);
	check("second pkg waited for the lock", has(lock2, "==> waiting for another pkg to finish"));
	check("waiting message is printed once", count_lines_with(lock2, "waiting") == 1);
}

/* Run git with a NULL-terminated argument list; fatal on failure. */
static void git(const char *dir, ...)
{
	char *argv[16] = { "git", "-C", (char *)dir };
	int n = 3;
	va_list ap;

	va_start(ap, dir);
	while (n < 15 && (argv[n] = va_arg(ap, char *)))
		n++;
	va_end(ap);
	argv[n] = NULL;
	if (reap(spawn(argv, NULL, 0)) != 0)
		fatal("git %s failed in %s", argv[3], dir);
}

/* Commit name's test recipe from the scratch repo into the upstream git repo. */
static void publish(const char *up, const char *name, const char *msg)
{
	char *text = slurp(fmt("%s/repo/%s/recipe", tmp, name));

	mkdir_p(fmt("%s/recipes/%s", up, name));
	put(fmt("%s/recipes/%s/recipe", up, name), text);
	free(text);
	git(up, "add", "recipes", (char *)NULL);
	git(up, "commit", "-q", "-m", msg, (char *)NULL);
}

static void test_sync(void)
{
	const char *out = outfile;
	char up[PATH_MAX], *saved = strdup(getenv("PKG_PATH"));
	int rc;

	puts("== sync");
	strcpy(up, fmt("%s/upstream", tmp));
	newroot("sync");
	if (!saved)
		fatal("out of memory");
	setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
	setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
	setenv("GIT_AUTHOR_NAME", "test", 1);
	setenv("GIT_AUTHOR_EMAIL", "test@example.org", 1);
	setenv("GIT_COMMITTER_NAME", "test", 1);
	setenv("GIT_COMMITTER_EMAIL", "test@example.org", 1);
	mkdir_p(up);
	git(up, "init", "-q", (char *)NULL);
	mkpkg("synced", "1.0", "",
	      "\nmkdir -p \"$DESTDIR/usr/share\"\n"
	      "cp data.txt \"$DESTDIR/usr/share/synced\"", NULL);
	publish(up, "synced", "add synced 1.0");
	unsetenv("PKG_PATH");
	setenv("PKG_REPO", fmt("file://%s", up), 1);

	rc = pkg(out, MERGE, "sync");
	check("first sync clones the repository", rc == 0 && has(out, "==> Cloning file://"));
	check("clone lands in var/db/pkg-repo", is_file(fmt("%s/var/db/pkg-repo/recipes/synced/recipe", root)));
	pkg(out, 0, "info", "synced");
	check("default PKG_PATH finds synced recipes", has(out, "version:   1.0"));
	rc = pkg(out, MERGE, "install", "synced");
	check("install a synced package by name", rc == 0 && same(fmt("%s/usr/share/synced", root), "synced 1.0"));
	mkpkg("synced", "2.0", "",
	      "\nmkdir -p \"$DESTDIR/usr/share\"\n"
	      "cp data.txt \"$DESTDIR/usr/share/synced\"", NULL);
	publish(up, "synced", "update synced to 2.0");
	rc = pkg(out, MERGE, "sync");
	check("second sync pulls the update", rc == 0 && has(out, "==> Updating"));
	pkg(out, 0, "info", "synced");
	check("pulled recipe is the new version",
	      has(fmt("%s/var/db/pkg-repo/recipes/synced/recipe", root), "version = 2.0"));
	pkg(NULL, MERGE, "install", "synced");
	check("upgrade from the synced recipe", same(fmt("%s/usr/share/synced", root), "synced 2.0"));
	pkg(NULL, 0, "remove", "synced");
	setenv("PKG_REPO", fmt("file://%s/missing", tmp), 1);
	newroot("sync-bad");
	rc = pkg(out, MERGE, "sync");
	check("sync from a missing repository fails", rc != 0 && has(out, "pkg: git failed"));
	check("extra arguments to sync are refused", pkg(NULL, 0, "sync", "x") != 0);
	unsetenv("PKG_REPO");
	setenv("PKG_PATH", saved, 1);
	free(saved);
}

/* Copy name's test recipe from the scratch repo into dir. */
static void copy_recipe(const char *dir, const char *name)
{
	char *text = slurp(fmt("%s/repo/%s/recipe", tmp, name));

	mkdir_p(fmt("%s/%s", dir, name));
	put(fmt("%s/%s/recipe", dir, name), text);
	free(text);
}

#define MARK(path) "\nmkdir -p \"$DESTDIR/usr/share\"\ncp data.txt \"$DESTDIR/usr/share/" path "\""

static void test_path(void)
{
	const char *out = outfile;
	char local[PATH_MAX], shared[PATH_MAX];
	int rc;

	puts("== PKG_PATH search");
	strcpy(local, fmt("%s/path/local", tmp));
	strcpy(shared, fmt("%s/path/shared", tmp));
	newroot("path");
	/* "mine" and "app" exist in both dirs; app 2.0 in local marks a different file. */
	mkpkg("mine", "1.0", "", MARK("mine-local"), NULL);
	copy_recipe(local, "mine");
	mkpkg("mine", "1.0", "", MARK("mine-shared"), NULL);
	copy_recipe(shared, "mine");
	mkpkg("theirs", "1.0", "", MARK("theirs"), NULL);
	copy_recipe(shared, "theirs");
	mkpkg("app", "2.0", "lib", MARK("app-local"), NULL);
	copy_recipe(local, "app");
	mkpkg("app", "1.0", "lib", MARK("app-shared"), NULL);
	copy_recipe(shared, "app");
	copy_recipe(shared, "lib");

	setenv("PKG_PATH", fmt("%s:%s", local, shared), 1);
	rc = pkg(out, MERGE, "install", "mine");
	check("local recipe overrides the synced one with the same name",
	      rc == 0 && is_file(fmt("%s/usr/share/mine-local", root)) && !exists(fmt("%s/usr/share/mine-shared", root)));
	rc = pkg(out, MERGE, "install", "theirs");
	check("falls through to the synced recipe when not in local",
	      rc == 0 && is_file(fmt("%s/usr/share/theirs", root)));
	rc = pkg(out, MERGE, "install", "app");
	check("dependency is found in the other directory",
	      rc == 0 && is_file(fmt("%s/usr/lib/libfoo.so.1", root)));
	check("local app recipe is used, not the synced one",
	      is_file(fmt("%s/usr/share/app-local", root)) && !exists(fmt("%s/usr/share/app-shared", root)));
	pkg(NULL, 0, "remove", "mine", "theirs", "app", "lib");

	setenv("PKG_PATH", fmt("%s/path/does-not-exist:%s", tmp, shared), 1);
	rc = pkg(out, MERGE, "install", "theirs");
	check("a missing directory in PKG_PATH is skipped", rc == 0);
	pkg(NULL, 0, "remove", "theirs");

	unsetenv("PKG_PATH");
	strcpy(local, fmt("%s/var/db/pkg-local", root));
	mkdir_p(local);
	mkpkg("mine", "1.0", "", MARK("mine-local"), NULL);
	copy_recipe(local, "mine");
	mkdir_p(fmt("%s/var/db/pkg-repo", root));
	if (rename(shared, fmt("%s/var/db/pkg-repo/recipes", root)) < 0)
		fatal("cannot move the shared recipes");
	rc = pkg(out, MERGE, "install", "mine");
	check("default path searches var/db/pkg-local first",
	      rc == 0 && is_file(fmt("%s/usr/share/mine-local", root)) && !exists(fmt("%s/usr/share/mine-shared", root)));
	rc = pkg(out, MERGE, "install", "theirs");
	check("default path falls through to var/db/pkg-repo/recipes", rc == 0);
	pkg(NULL, 0, "remove", "mine", "theirs");
	strcpy(shared, fmt("%s/var/db/pkg-repo/recipes", root));

	rc = pkg(out, MERGE, "install", "nobody");
	check("missing recipe names the whole search path",
	      rc != 0 && has(out, fmt("no recipe for 'nobody' in %s/var/db/pkg-local:%s", root, shared)));

	setenv("PKG_PATH", fmt("relative:%s", shared), 1);
	rc = pkg(out, MERGE, "install", "theirs");
	check("relative PKG_PATH entry is rejected",
	      rc != 0 && has(out, "pkg: PKG_PATH entries must be absolute paths"));
	setenv("PKG_PATH", fmt("%s:relative", shared), 1);
	check("relative later PKG_PATH entry is rejected", pkg(out, MERGE, "install", "theirs") != 0);
	setenv("PKG_PATH", fmt("%s:", shared), 1);
	check("empty PKG_PATH entry is rejected", pkg(out, MERGE, "install", "theirs") != 0);
	setenv("PKG_PATH", fmt(":%s", shared), 1);
	check("leading empty PKG_PATH entry is rejected", pkg(out, MERGE, "install", "theirs") != 0);

	setenv("PKG_PATH", fmt("%s/repo", tmp), 1);
}

int main(int argc, char **argv)
{
	const char *want = argc > 1 ? argv[1] : "./pkg";
	const char *base = getenv("TMPDIR");

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (!realpath(want, pkgbin) || access(pkgbin, X_OK) < 0)
		fatal("no pkg binary at %s (run make first)", want);
	snprintf(tmp, sizeof tmp, "%s/pkg-test.XXXXXX", base && *base ? base : "/tmp");
	if (!mkdtemp(tmp))
		fatal("mkdtemp: %s", strerror(errno));
	strcpy(outfile, fmt("%s/out", tmp));
	mkdir_p(fmt("%s/dist", tmp));
	mkdir_p(fmt("%s/repo", tmp));
	mkdir_p(fmt("%s/src", tmp));
	setenv("PKG_PATH", fmt("%s/repo", tmp), 1);
	unsetenv("PKG_DB");
	unsetenv("PKG_CACHE");

	mkpkg("lib", "1.0", "", LIB1_BUILD, NULL);
	mkpkg("app", "1.0", "lib",
	      "\nmkdir -p \"$DESTDIR/usr/bin\" \"$DESTDIR/usr/share/app\"\n"
	      "printf \"#!/bin/sh\\necho hi\\n\" >\"$DESTDIR/usr/bin/app\"\n"
	      "chmod 755 \"$DESTDIR/usr/bin/app\"\n"
	      "echo \"$PKG_NAME $PKG_VERSION\" >\"$DESTDIR/usr/share/app/VERSION\"", NULL);

	test_install_remove();
	test_upgrade();
	test_merged_usr();
	test_failures();
	test_locking();
	test_sync();
	test_path();

	printf("\n%d passed, %d failed\n", pass, nfail);
	cleanup();
	return nfail != 0;
}
