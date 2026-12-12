/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* What a build put into DESTDIR, as sorted paths relative to it. */
struct stage {
	char *dir;
	struct strlist dirs, files; /* files includes symlinks */
};

/* nftw() has no user-data argument, so the walk reports into this. */
static struct stage *walking;

static char *sha256_of(const char *file)
{
	char *argv[] = { "sha256sum", "--", (char *)file, NULL };
	char *out;
	if (run_capture(argv, NULL, &out) != 0 || strspn(out, "0123456789abcdef") != 64)
		die("sha256sum failed on %s", file);
	out[64] = '\0';
	return out;
}

/* Cache file name: the last URL component, or name-version if that is unusable. */
static char *cache_name(const struct recipe *r)
{
	const char *base = strrchr(r->source, '/') + 1;
	size_t n = strcspn(base, "?#");
	if (n == 0 || (n <= 2 && !strncmp(base, "..", n)))
		return xasprintf("%s-%s", r->name, r->version);
	return xasprintf("%.*s", (int)n, base);
}

static char *fetch(const struct recipe *r)
{
	char *dir = xasprintf("%s/src/%s", cfg.cache, r->name), *base = cache_name(r);
	char *file = xasprintf("%s/%s", dir, base), *sum;
	char *argv[] = { "curl", "-fL", "--progress-bar", "-o", file, r->source, NULL };
	free(base);
	if (mkdir_p(dir) < 0) die("cannot create %s: %s", dir, strerror(errno));
	free(dir);
	if (access(file, F_OK) == 0) {
		sum = sha256_of(file);
		if (!strcmp(sum, r->sha256)) {
			msg("Using cached %s", file);
			free(sum);
			return file;
		}
		free(sum);
	}
	msg("Fetching %s", r->source);
	if (run(argv, NULL, NULL) != 0) {
		unlink(file);
		die("download failed: %s", r->source);
	}
	sum = sha256_of(file);
	if (strcmp(sum, r->sha256)) {
		unlink(file);
		die("sha256 mismatch for %s (cached file deleted)\n  expected: %s\n  actual:   %s",
		    r->source, r->sha256, sum);
	}
	free(sum);
	return file;
}

/* Extract into srcdir; returns the directory to build in. */
static char *extract(const char *archive, const char *srcdir)
{
	char *argv[] = { "tar", "-x", "--no-same-owner", "-f", (char *)archive,
			 "-C", (char *)srcdir, NULL };
	DIR *d;
	struct dirent *e;
	char *only = NULL, *dir;
	size_t count = 0;
	struct stat st;
	msg("Extracting %s", archive);
	if (run(argv, NULL, NULL) != 0) die("cannot extract %s", archive);
	if (!(d = opendir(srcdir))) die("%s: %s", srcdir, strerror(errno));
	while ((e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && ++count == 1)
			only = xstrdup(e->d_name);
	closedir(d);
	dir = count == 1 ? xasprintf("%s/%s", srcdir, only) : xstrdup(srcdir);
	free(only);
	if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
		free(dir);
		dir = xstrdup(srcdir);
	}
	return dir;
}

static void build(const struct recipe *r, const char *dir, const char *destdir, const char *work)
{
	char *env[] = { xasprintf("DESTDIR=%s", destdir), xasprintf("PKG_NAME=%s", r->name),
			xasprintf("PKG_VERSION=%s", r->version), NULL };
	char *argv[] = { "sh", "-e", "-c", r->build, NULL };
	int rc;
	msg("Building %s %s", r->name, r->version);
	if ((rc = run(argv, env, dir)) != 0)
		die("build of %s failed (exit %d); work dir kept at %s", r->name, rc, work);
	for (int i = 0; env[i]; i++) free(env[i]);
}

/* Reject ".." components, and newlines, which would corrupt the line-based db. */
static int unsafe_path(const char *rel)
{
	if (strchr(rel, '\n')) return 1;
	for (const char *p = rel; (p = strstr(p, "..")); p += 2)
		if ((p == rel || p[-1] == '/') && (p[2] == '\0' || p[2] == '/')) return 1;
	return 0;
}

static int stage_entry(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	const char *rel = path + strlen(walking->dir) + 1;
	if (ftw->level == 0) return 0;
	if (unsafe_path(rel)) die("unsafe path in staging dir: %s", rel);
	if (type == FTW_D) sl_push(&walking->dirs, rel);
	else if ((type == FTW_F && S_ISREG(st->st_mode)) || type == FTW_SL || type == FTW_SLN)
		sl_push(&walking->files, rel);
	else die("%s: unreadable or unsupported file type", path);
	return 0;
}

static void collect(struct stage *st)
{
	walking = st;
	if (nftw(st->dir, stage_entry, 32, FTW_PHYS) != 0)
		die("cannot walk %s: %s", st->dir, strerror(errno));
	walking = NULL;
	/* sorted order also puts every directory before its children */
	sl_sort(&st->dirs);
	sl_sort(&st->files);
}

static void check_conflicts(const char *name, const struct strlist *files)
{
	struct strlist pkgs = { NULL, 0, 0 };
	db_list(&pkgs);
	for (size_t i = 0; i < pkgs.n; i++) {
		struct strlist owned = { NULL, 0, 0 };
		if (!strcmp(pkgs.v[i], name)) continue;
		db_read(pkgs.v[i], "files", &owned);
		sl_sort(&owned);
		for (size_t j = 0; j < files->n; j++)
			if (sl_find(&owned, files->v[j]))
				die("%s: /%s is already owned by %s", name, files->v[j], pkgs.v[i]);
		sl_free(&owned);
	}
	sl_free(&pkgs);
}

/* Directories recorded by any installed package, including an older self. */
static void known_dirs(struct strlist *out)
{
	struct strlist pkgs = { NULL, 0, 0 };
	db_list(&pkgs);
	for (size_t i = 0; i < pkgs.n; i++) db_read(pkgs.v[i], "dirs", out);
	sl_free(&pkgs);
	sl_sort(out);
}

static void check_inside(const char *rootreal, const char *path)
{
	char *real = realpath(path, NULL);
	size_t n = strlen(rootreal);
	if (!real) die("%s: %s", path, strerror(errno));
	if (strcmp(rootreal, "/") && (strncmp(real, rootreal, n) || (real[n] && real[n] != '/')))
		die("%s resolves to %s, outside PKG_ROOT", path, real);
	free(real);
}

/* Create staged dirs, following existing symlinks to dirs; record what we own. */
static void install_dirs(const struct stage *st, const char *rootreal, struct strlist *owned)
{
	struct strlist known = { NULL, 0, 0 };
	known_dirs(&known);
	for (size_t i = 0; i < st->dirs.n; i++) {
		const char *rel = st->dirs.v[i];
		char *dst = root_path(rel), *src = xasprintf("%s/%s", st->dir, rel);
		struct stat s, d;
		int existed = stat(dst, &d) == 0;
		if (existed && !S_ISDIR(d.st_mode)) die("%s exists and is not a directory", dst);
		if (!existed && (lstat(src, &s) < 0 || mkdir_p(dst) < 0 ||
				 chmod(dst, s.st_mode & 07777) < 0))
			die("cannot create %s: %s", dst, strerror(errno));
		check_inside(rootreal, dst);
		if (!existed || sl_find(&known, rel)) sl_push(owned, rel);
		free(dst); free(src);
	}
	sl_free(&known);
}

static char *read_link(const char *path)
{
	for (size_t cap = 128;; cap *= 2) {
		char *buf = xmalloc(cap);
		ssize_t n = readlink(path, buf, cap);
		if (n < 0) die("readlink %s: %s", path, strerror(errno));
		if ((size_t)n < cap) {
			buf[n] = '\0';
			return buf;
		}
		free(buf);
	}
}

static void copy_file(const char *src, const char *dst, mode_t mode)
{
	char buf[65536];
	ssize_t n;
	int in = open(src, O_RDONLY), out;
	if (in < 0) die("%s: %s", src, strerror(errno));
	if ((out = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0600)) < 0)
		die("%s: %s", dst, strerror(errno));
	while ((n = read(in, buf, sizeof buf)) != 0) {
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 || write_all(out, buf, (size_t)n) < 0)
			die("cannot copy %s: %s", src, strerror(errno));
	}
	if (fchmod(out, mode & 07777) < 0 || close(out) < 0) die("%s: %s", dst, strerror(errno));
	close(in);
}

/* Write src as dst.pkg-new, then rename() it over dst atomically. */
static void place(const char *src, const char *dst, const struct stat *st)
{
	char *tmp = xasprintf("%s.pkg-new", dst);
	int err;
	if (unlink(tmp) < 0 && errno != ENOENT) die("%s: %s", tmp, strerror(errno));
	if (S_ISLNK(st->st_mode)) {
		char *target = read_link(src);
		if (symlink(target, tmp) < 0) die("symlink %s: %s", tmp, strerror(errno));
		free(target);
	} else {
		copy_file(src, tmp, st->st_mode);
	}
	if (rename(tmp, dst) < 0) {
		err = errno;
		unlink(tmp);
		die("cannot install %s: %s", dst, strerror(err));
	}
	free(tmp);
}

static int same_link(const char *a, const char *b)
{
	char *ta = read_link(a), *tb = read_link(b);
	int same = !strcmp(ta, tb);
	free(ta); free(tb);
	return same;
}

/* Install one staged file or symlink; returns whether the package owns it. */
static int install_entry(const char *stagedir, const char *rootreal, const char *rel,
			 const struct strlist *old)
{
	char *src = xasprintf("%s/%s", stagedir, rel), *dst = root_path(rel);
	char *parent = xstrdup(dst);
	struct stat s, d;
	int keep = 0;
	*strrchr(parent, '/') = '\0';
	check_inside(rootreal, *parent ? parent : "/");
	if (lstat(src, &s) < 0) die("%s: %s", src, strerror(errno));
	if (lstat(dst, &d) == 0 && S_ISLNK(d.st_mode) && stat(dst, &d) == 0 && S_ISDIR(d.st_mode)) {
		/* never replace a symlinked dir such as a merged-/usr lib -> usr/lib */
		if (!S_ISLNK(s.st_mode) || !same_link(src, dst))
			die("refusing to replace directory symlink %s", dst);
		keep = 1;
	}
	if (!keep) place(src, dst, &s);
	free(src); free(dst); free(parent);
	return !keep || sl_find(old, rel);
}

/* Unlink files not in keep (sorted, may be NULL); missing ones only warn. */
static void remove_files(const struct strlist *files, const struct strlist *keep)
{
	for (size_t i = 0; i < files->n; i++) {
		char *path;
		if (keep && sl_find(keep, files->v[i])) continue;
		path = root_path(files->v[i]);
		if (unlink(path) < 0) {
			if (errno == ENOENT) warn("%s is already gone, skipping", path);
			else warn("cannot remove %s: %s", path, strerror(errno));
		}
		free(path);
	}
}

/* rmdir dirs not in keep, deepest first, if empty and not a symlink. */
static void remove_dirs(const struct strlist *dirs, const struct strlist *keep)
{
	struct strlist todo = { NULL, 0, 0 };
	for (size_t i = 0; i < dirs->n; i++)
		if (!keep || !sl_find(keep, dirs->v[i])) sl_push(&todo, dirs->v[i]);
	sl_sort(&todo);
	for (size_t i = todo.n; i-- > 0;) {
		char *path = root_path(todo.v[i]);
		struct stat st;
		if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && rmdir(path) < 0 &&
		    errno != ENOTEMPTY && errno != EEXIST)
			warn("cannot remove %s: %s", path, strerror(errno));
		free(path);
	}
	sl_free(&todo);
}

static void commit(const struct recipe *r, const struct stage *st)
{
	struct strlist old_files = { NULL, 0, 0 }, old_dirs = { NULL, 0, 0 };
	struct strlist files = { NULL, 0, 0 }, dirs = { NULL, 0, 0 };
	char *rootreal = realpath(*cfg.root ? cfg.root : "/", NULL);
	int upgrade = db_installed(r->name);
	if (!rootreal) die("%s: %s", cfg.root, strerror(errno));
	if (upgrade) {
		db_read(r->name, "files", &old_files);
		db_read(r->name, "dirs", &old_dirs);
		sl_sort(&old_files);
	}
	install_dirs(st, rootreal, &dirs);
	for (size_t i = 0; i < st->files.n; i++)
		if (install_entry(st->dir, rootreal, st->files.v[i], &old_files))
			sl_push(&files, st->files.v[i]);
	if (upgrade) {
		remove_files(&old_files, &files);
		remove_dirs(&old_dirs, &dirs);
	}
	db_write(r->name, r->version, &files, &dirs, &r->depends);
	msg("Installed %s %s (%zu file%s)", r->name, r->version, files.n, PLURAL(files.n));
	free(rootreal); sl_free(&old_files); sl_free(&old_dirs); sl_free(&files);
	sl_free(&dirs);
}

static void build_package(const struct recipe *r)
{
	char *work = xasprintf("%s/work/%s", cfg.cache, r->name);
	char *srcdir = xasprintf("%s/src", work), *archive, *builddir;
	struct stage st = { NULL, { NULL, 0, 0 }, { NULL, 0, 0 } };
	msg("Installing %s %s", r->name, r->version);
	archive = fetch(r);
	st.dir = xasprintf("%s/dest", work);
	if (rm_rf(work) < 0 || mkdir_p(srcdir) < 0 || mkdir_p(st.dir) < 0)
		die("cannot prepare %s: %s", work, strerror(errno));
	builddir = extract(archive, srcdir);
	build(r, builddir, st.dir, work);
	collect(&st);
	check_conflicts(r->name, &st.files);
	commit(r, &st);
	if (rm_rf(work) < 0) warn("cannot clean up %s: %s", work, strerror(errno));
	free(work); free(srcdir); free(archive); free(builddir); free(st.dir);
	sl_free(&st.dirs); sl_free(&st.files);
}

/* Depth-first: missing dependencies first; chain holds the path for cycle reports. */
static void install_tree(const char *name, struct strlist *chain, int explicit)
{
	struct recipe r;
	for (size_t i = 0; i < chain->n; i++)
		if (!strcmp(chain->v[i], name)) {
			sl_push(chain, name);
			die("dependency cycle: %s", sl_join(chain, i, " -> "));
		}
	if (!explicit && db_installed(name)) return;
	recipe_load(name, &r);
	sl_push(chain, name);
	for (size_t i = 0; i < r.depends.n; i++) install_tree(r.depends.v[i], chain, 0);
	free(chain->v[--chain->n]);
	build_package(&r);
	recipe_free(&r);
}

void pkg_install(const char *name)
{
	struct strlist chain = { NULL, 0, 0 };
	if (mkdir_p(cfg.root) < 0) die("cannot create %s: %s", cfg.root, strerror(errno));
	install_tree(name, &chain, 1);
	sl_free(&chain);
}

void pkg_remove(const char *name)
{
	struct strlist pkgs = { NULL, 0, 0 }, users = { NULL, 0, 0 };
	struct strlist files = { NULL, 0, 0 }, dirs = { NULL, 0, 0 };
	char *version;
	if (!valid_name(name) || !db_installed(name)) die("%s is not installed", name);
	db_list(&pkgs);
	for (size_t i = 0; i < pkgs.n; i++) {
		struct strlist deps = { NULL, 0, 0 };
		db_read(pkgs.v[i], "depends", &deps);
		if (sl_has(&deps, name)) sl_push(&users, pkgs.v[i]);
		sl_free(&deps);
	}
	if (users.n) die("%s is needed by: %s", name, sl_join(&users, 0, " "));
	version = db_version(name);
	db_read(name, "files", &files);
	db_read(name, "dirs", &dirs);
	remove_files(&files, NULL);
	remove_dirs(&dirs, NULL);
	db_delete(name);
	msg("Removed %s %s (%zu file%s)", name, version, files.n, PLURAL(files.n));
	free(version); sl_free(&pkgs); sl_free(&files); sl_free(&dirs);
}
