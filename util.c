/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkg.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct config cfg;

static PRINTF(3, 0) void report(FILE *f, const char *prefix, const char *fmt, va_list ap)
{
	fflush(stdout);
	fputs(prefix, f);
	vfprintf(f, fmt, ap);
	fputc('\n', f);
	fflush(f);
}

#define REPORT(f, prefix) do { \
	va_list ap; \
	va_start(ap, fmt); \
	report(f, prefix, fmt, ap); \
	va_end(ap); \
} while (0)

void die(const char *fmt, ...)
{
	REPORT(stderr, "pkg: ");
	exit(1);
}

void warn(const char *fmt, ...)
{
	REPORT(stderr, "pkg: warning: ");
}

void msg(const char *fmt, ...)
{
	REPORT(stdout, "==> ");
}

void *xmalloc(size_t n)
{
	return xrealloc(NULL, n);
}

void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p) die("out of memory");
	return p;
}

char *xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	return memcpy(xmalloc(n), s, n);
}

char *xasprintf(const char *fmt, ...)
{
	va_list ap, ap2;
	int n;
	char *s;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0) die("vsnprintf: %s", strerror(errno));
	s = xmalloc((size_t)n + 1);
	if (vsnprintf(s, (size_t)n + 1, fmt, ap2) != n) die("vsnprintf failed");
	va_end(ap2);
	return s;
}

/* Strip surrounding blanks in place; returns the first non-blank char. */
char *trim(char *s)
{
	size_t n;
	while (*s == ' ' || *s == '\t') s++;
	n = strlen(s);
	while (n && strchr(" \t\r\n", s[n - 1])) s[--n] = '\0';
	return s;
}

int valid_name(const char *s)
{
	if (!*s || *s == '.') return 0;
	for (; *s; s++)
		if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789._+-", *s)) return 0;
	return 1;
}

char *root_path(const char *rel)
{
	return xasprintf("%s/%s", cfg.root, rel);
}

void sl_push(struct strlist *l, const char *s)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 16;
		l->v = xrealloc(l->v, l->cap * sizeof *l->v);
	}
	l->v[l->n++] = xstrdup(s);
}

static int cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

void sl_sort(struct strlist *l)
{
	if (l->n) qsort(l->v, l->n, sizeof *l->v, cmp);
}

int sl_has(const struct strlist *l, const char *s)
{
	for (size_t i = 0; i < l->n; i++)
		if (!strcmp(l->v[i], s)) return 1;
	return 0;
}

/* Binary search; the list must be sorted. */
int sl_find(const struct strlist *l, const char *s)
{
	return l->n && bsearch(&s, l->v, l->n, sizeof *l->v, cmp);
}

char *sl_join(const struct strlist *l, size_t from, const char *sep)
{
	char *s = xstrdup(""), *next;
	for (size_t i = from; i < l->n; i++) {
		next = xasprintf("%s%s%s", s, i > from ? sep : "", l->v[i]);
		free(s);
		s = next;
	}
	return s;
}

void sl_free(struct strlist *l)
{
	for (size_t i = 0; i < l->n; i++) free(l->v[i]);
	free(l->v);
	l->v = NULL;
	l->n = l->cap = 0;
}

/* Append the non-empty lines of a file; returns -1 if it does not exist. */
int read_lines(const char *path, struct strlist *out)
{
	FILE *f = fopen(path, "r");
	char *line = NULL;
	size_t cap = 0;
	ssize_t len;
	int err;
	if (!f) {
		if (errno == ENOENT) return -1;
		die("%s: %s", path, strerror(errno));
	}
	while ((len = getline(&line, &cap, f)) != -1) {
		if (len && line[len - 1] == '\n') line[--len] = '\0';
		if (len) sl_push(out, line);
	}
	err = ferror(f);
	free(line);
	fclose(f);
	if (err) die("cannot read %s", path);
	return 0;
}

int write_all(int fd, const void *buf, size_t n)
{
	const char *p = buf;
	while (n) {
		ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

/* Fork and exec argv with extra "KEY=value" env entries, in dir if given. */
static pid_t spawn(char *const argv[], char *const env[], const char *dir, int outfd)
{
	pid_t pid;
	fflush(stdout);
	fflush(stderr);
	pid = fork();
	if (pid < 0) die("fork: %s", strerror(errno));
	if (pid > 0) return pid;
	if (dir && chdir(dir) < 0) {
		fprintf(stderr, "pkg: %s: %s\n", dir, strerror(errno));
		_exit(127);
	}
	for (; env && *env; env++)
		if (putenv(*env) != 0) _exit(127);
	if (outfd >= 0 && dup2(outfd, STDOUT_FILENO) < 0) _exit(127);
	execvp(argv[0], argv);
	fprintf(stderr, "pkg: %s: %s\n", argv[0], strerror(errno));
	_exit(127);
}

static int wait_for(pid_t pid)
{
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR) die("waitpid: %s", strerror(errno));
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int run(char *const argv[], char *const env[], const char *dir)
{
	return wait_for(spawn(argv, env, dir, -1));
}

/* Like run(), but collect stdout into *out (always NUL-terminated). */
int run_capture(char *const argv[], char *const env[], char **out)
{
	int fd[2];
	size_t len = 0, cap = 4096;
	char *buf = xmalloc(cap);
	pid_t pid;
	if (pipe(fd) < 0 || fcntl(fd[0], F_SETFD, FD_CLOEXEC) < 0) die("pipe: %s", strerror(errno));
	pid = spawn(argv, env, NULL, fd[1]);
	close(fd[1]);
	for (;;) {
		ssize_t n;
		if (cap - len < 2) buf = xrealloc(buf, cap *= 2);
		n = read(fd[0], buf + len, cap - len - 1);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) die("read: %s", strerror(errno));
		if (n == 0) break;
		len += (size_t)n;
	}
	close(fd[0]);
	buf[len] = '\0';
	*out = buf;
	return wait_for(pid);
}

/* Create path and its parents; existing dirs, or symlinks to dirs, are fine. */
int mkdir_p(const char *path)
{
	char *p = xstrdup(path);
	struct stat st;
	int ok;
	for (char *s = p + 1; *p; s++) {
		char c = *s;
		if (c != '/' && c != '\0') continue;
		*s = '\0';
		if (mkdir(p, 0755) < 0 && errno != EEXIST) {
			free(p);
			return -1;
		}
		*s = c;
		if (!c) break;
	}
	free(p);
	ok = !*path || (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
	if (!ok && errno != ENOENT) errno = ENOTDIR;
	return ok ? 0 : -1;
}

static int rm_entry(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st;
	(void)type;
	(void)ftw;
	return remove(path);
}

int rm_rf(const char *path)
{
	struct stat st;
	if (lstat(path, &st) < 0) return errno == ENOENT ? 0 : -1;
	return nftw(path, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}
