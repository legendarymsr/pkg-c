/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PKG_H
#define PKG_H

#define _XOPEN_SOURCE 700
#include <stddef.h>

#define PKG_RELEASE "0.1.0"
#define PKG_REPO_URL "https://github.com/legendarymsr/pkg-c.git"
#define PLURAL(n) ((n) == 1 ? "" : "s")

#if defined(__GNUC__)
#define NORETURN __attribute__((noreturn))
#define PRINTF(i, j) __attribute__((format(printf, i, j), nonnull(i)))
#else
#define NORETURN
#define PRINTF(i, j)
#endif

/* A growable list of owned strings. */
struct strlist {
	char **v;
	size_t n, cap;
};

/* Paths from the environment, all absolute. root is "" when it is "/". */
struct config {
	char *root, *path, *db, *cache;
};
extern struct config cfg;

struct recipe {
	char *file;
	char *name, *version, *source, *sha256, *build;
	struct strlist depends;
};

/* util.c */
NORETURN PRINTF(1, 2) void die(const char *fmt, ...);
PRINTF(1, 2) void warn(const char *fmt, ...);
PRINTF(1, 2) void msg(const char *fmt, ...);
void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
PRINTF(1, 2) char *xasprintf(const char *fmt, ...);
char *trim(char *s);
int valid_name(const char *s);
char *root_path(const char *rel);
void sl_push(struct strlist *l, const char *s);
void sl_sort(struct strlist *l);
int sl_has(const struct strlist *l, const char *s);
int sl_find(const struct strlist *l, const char *s);
char *sl_join(const struct strlist *l, size_t from, const char *sep);
void sl_free(struct strlist *l);
int read_lines(const char *path, struct strlist *out);
int write_all(int fd, const void *buf, size_t n);
int run(char *const argv[], char *const env[], const char *dir);
int run_capture(char *const argv[], char *const env[], char **out);
int mkdir_p(const char *path);
int rm_rf(const char *path);
/* recipe.c */
void recipe_load(const char *name, struct recipe *r);
void recipe_free(struct recipe *r);
/* db.c */
void db_lock(void);
int db_installed(const char *name);
char *db_version(const char *name);
int db_read(const char *name, const char *file, struct strlist *out);
void db_list(struct strlist *out);
void db_write(const char *name, const char *version, const struct strlist *files,
	      const struct strlist *dirs, const struct strlist *depends);
void db_delete(const char *name);
/* install.c */
void pkg_install(const char *name);
void pkg_remove(const char *name);

#endif
