/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *db_path(const char *name, const char *file)
{
	return file ? xasprintf("%s/%s/%s", cfg.db, name, file) : xasprintf("%s/%s", cfg.db, name);
}

/* Take the global lock. The fd stays open, so it is held until exit. */
void db_lock(void)
{
	char *path;
	struct flock fl;
	int fd;
	if (mkdir_p(cfg.db) < 0) die("cannot create %s: %s", cfg.db, strerror(errno));
	path = xasprintf("%s/.lock", cfg.db);
	if ((fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644)) < 0)
		die("%s: %s", path, strerror(errno));
	memset(&fl, 0, sizeof fl);
	fl.l_type = F_WRLCK;
	fl.l_whence = SEEK_SET;
	if (fcntl(fd, F_SETLK, &fl) < 0) {
		if (errno != EACCES && errno != EAGAIN)
			die("cannot lock %s: %s", path, strerror(errno));
		msg("waiting for another pkg to finish");
		while (fcntl(fd, F_SETLKW, &fl) < 0)
			if (errno != EINTR) die("cannot lock %s: %s", path, strerror(errno));
	}
	free(path);
}

/* The version file is written last, so its presence marks a complete entry. */
int db_installed(const char *name)
{
	char *p = db_path(name, "version");
	int ok = access(p, F_OK) == 0;
	free(p);
	return ok;
}

int db_read(const char *name, const char *file, struct strlist *out)
{
	char *p = db_path(name, file);
	int rc = read_lines(p, out);
	free(p);
	return rc;
}

char *db_version(const char *name)
{
	struct strlist l = { NULL, 0, 0 };
	char *v;
	if (db_read(name, "version", &l) < 0 || l.n == 0)
		die("%s: no version recorded in %s", name, cfg.db);
	v = xstrdup(l.v[0]);
	sl_free(&l);
	return v;
}

void db_list(struct strlist *out)
{
	DIR *d = opendir(cfg.db);
	struct dirent *e;
	if (!d) {
		if (errno == ENOENT) return;
		die("%s: %s", cfg.db, strerror(errno));
	}
	while ((e = readdir(d)))
		if (e->d_name[0] != '.' && db_installed(e->d_name)) sl_push(out, e->d_name);
	closedir(d);
	sl_sort(out);
}

static void write_atomic(const char *dir, const char *file, const struct strlist *lines)
{
	char *path = xasprintf("%s/%s", dir, file);
	char *tmp = xasprintf("%s/.%s.tmp", dir, file);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) die("%s: %s", tmp, strerror(errno));
	for (size_t i = 0; i < lines->n; i++)
		if (write_all(fd, lines->v[i], strlen(lines->v[i])) < 0 || write_all(fd, "\n", 1) < 0)
			die("cannot write %s: %s", tmp, strerror(errno));
	if (fsync(fd) < 0 || close(fd) < 0) die("cannot write %s: %s", tmp, strerror(errno));
	if (rename(tmp, path) < 0) die("cannot rename %s: %s", tmp, strerror(errno));
	free(path); free(tmp);
}

void db_write(const char *name, const char *version, const struct strlist *files,
	      const struct strlist *dirs, const struct strlist *depends)
{
	char *dir = db_path(name, NULL);
	struct strlist ver = { NULL, 0, 0 };
	if (mkdir_p(dir) < 0) die("cannot create %s: %s", dir, strerror(errno));
	write_atomic(dir, "files", files);
	write_atomic(dir, "dirs", dirs);
	write_atomic(dir, "depends", depends);
	sl_push(&ver, version);
	write_atomic(dir, "version", &ver);
	sl_free(&ver); free(dir);
}

void db_delete(const char *name)
{
	char *ver = db_path(name, "version"), *dir = db_path(name, NULL);
	if ((unlink(ver) < 0 && errno != ENOENT) || rm_rf(dir) < 0)
		die("cannot delete %s: %s", dir, strerror(errno));
	free(ver); free(dir);
}
