/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char usage[] =
	"usage: pkg <command> [arguments]\n"
	"\n"
	"commands:\n"
	"  install <name>...   build and install packages and missing dependencies\n"
	"  remove <name>...    remove installed packages\n"
	"  list                list installed packages and their versions\n"
	"  files <name>        list the files a package owns\n"
	"  owner <path>        show which package owns a file\n"
	"  info <name>         show version, dependencies and install status\n"
	"  sync                clone or update the recipe repository with git\n"
	"  -h, --help          show this help\n"
	"  --version           show the pkg version\n"
	"\n"
	"environment:\n"
	"  PKG_ROOT    install root (default /)\n"
	"  PKG_PATH    recipe directories, colon-separated and searched in order\n"
	"              (default $PKG_ROOT/var/db/pkg-local:$PKG_ROOT/var/db/pkg-repo/recipes)\n"
	"  PKG_REPO    git URL for sync (default " PKG_REPO_URL ")\n"
	"  PKG_DB      package database (default $PKG_ROOT/var/lib/pkg)\n"
	"  PKG_CACHE   download and build cache (default $PKG_ROOT/var/cache/pkg)\n";

/* An absolute path from the environment, or the default under PKG_ROOT. */
static char *env_path(const char *var, const char *under_root)
{
	const char *v = getenv(var);
	if (!v || !*v) return under_root ? xasprintf("%s/%s", cfg.root, under_root) : xstrdup("/");
	if (*v != '/') die("%s must be an absolute path", var);
	return xstrdup(v);
}

static void init_config(void)
{
	size_t n;
	cfg.root = env_path("PKG_ROOT", NULL);
	n = strlen(cfg.root);
	while (n && cfg.root[n - 1] == '/') cfg.root[--n] = '\0';
	cfg.path = getenv("PKG_PATH") && *getenv("PKG_PATH") ? xstrdup(getenv("PKG_PATH")) :
		xasprintf("%s/var/db/pkg-local:%s/var/db/pkg-repo/recipes", cfg.root, cfg.root);
	for (char *p = cfg.path, *e;; p = e + 1) {
		e = strchr(p, ':');
		if (*p != '/') die("PKG_PATH entries must be absolute paths");
		if (!e) break;
	}
	cfg.db = env_path("PKG_DB", "var/lib/pkg");
	cfg.cache = env_path("PKG_CACHE", "var/cache/pkg");
}

static int cmd_list(void)
{
	struct strlist pkgs = { NULL, 0, 0 };
	db_list(&pkgs);
	for (size_t i = 0; i < pkgs.n; i++) {
		char *v = db_version(pkgs.v[i]);
		printf("%s %s\n", pkgs.v[i], v);
		free(v);
	}
	sl_free(&pkgs);
	return 0;
}

static int cmd_files(const char *name)
{
	struct strlist files = { NULL, 0, 0 };
	if (!valid_name(name) || !db_installed(name)) die("%s is not installed", name);
	db_read(name, "files", &files);
	for (size_t i = 0; i < files.n; i++) printf("/%s\n", files.v[i]);
	sl_free(&files);
	return 0;
}

/* Paths may be given with or without the PKG_ROOT prefix. */
static int cmd_owner(const char *path)
{
	struct strlist pkgs = { NULL, 0, 0 };
	size_t n = strlen(cfg.root);
	int found = 0;
	if (n && !strncmp(path, cfg.root, n) && path[n] == '/') path += n;
	while (*path == '/') path++;
	db_list(&pkgs);
	for (size_t i = 0; i < pkgs.n && !found; i++) {
		struct strlist files = { NULL, 0, 0 };
		db_read(pkgs.v[i], "files", &files);
		if ((found = sl_has(&files, path))) {
			char *v = db_version(pkgs.v[i]);
			printf("/%s is owned by %s %s\n", path, pkgs.v[i], v);
			free(v);
		}
		sl_free(&files);
	}
	sl_free(&pkgs);
	if (!found) die("no installed package owns /%s", path);
	return 0;
}

static int cmd_info(const char *name)
{
	struct strlist deps = { NULL, 0, 0 }, files = { NULL, 0, 0 };
	int installed = valid_name(name) && db_installed(name);
	char *version, *joined;
	if (installed) {
		version = db_version(name);
		db_read(name, "depends", &deps);
		db_read(name, "files", &files);
	} else {
		struct recipe r;
		recipe_load(name, &r);
		version = xstrdup(r.version);
		for (size_t i = 0; i < r.depends.n; i++) sl_push(&deps, r.depends.v[i]);
		recipe_free(&r);
	}
	joined = sl_join(&deps, 0, " ");
	printf("name:      %s\nversion:   %s\ndepends:   %s\n", name, version,
	       *joined ? joined : "(none)");
	if (installed) printf("files:     %zu\n", files.n);
	printf("installed: %s\n", installed ? "yes" : "no");
	free(joined); free(version); sl_free(&deps); sl_free(&files);
	return 0;
}

/* Clone the recipe repository into $PKG_ROOT/var/db/pkg-repo, or fast-forward it. */
static int cmd_sync(void)
{
	const char *url = getenv("PKG_REPO");
	char *dir = root_path("var/db/pkg-repo"), *git = xasprintf("%s/.git", dir);
	struct stat st;
	int rc;
	if (!url || !*url) url = PKG_REPO_URL;
	db_lock();
	if (stat(git, &st) == 0) {
		char *argv[] = { "git", "-C", dir, "pull", "--ff-only", "--quiet", NULL };
		msg("Updating %s", dir);
		rc = run(argv, NULL, NULL);
	} else {
		char *argv[] = { "git", "clone", "--quiet", "--depth", "1", "--", (char *)url, dir, NULL };
		msg("Cloning %s into %s", url, dir);
		rc = run(argv, NULL, NULL);
	}
	if (rc != 0) die("git failed with status %d", rc);
	msg("Recipes are up to date");
	free(dir); free(git);
	return 0;
}

/* Report failed writes to stdout, such as a full disk or a closed pipe. */
static int finish(int rc)
{
	if (fflush(stdout) == EOF || ferror(stdout)) die("cannot write to stdout");
	return rc;
}

int main(int argc, char **argv)
{
	const char *cmd = argc > 1 ? argv[1] : "";
	if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help")) {
		fputs(usage, stdout);
		return 0;
	}
	if (!strcmp(cmd, "--version")) {
		puts("pkg " PKG_RELEASE);
		return 0;
	}
	if (argc < 2) {
		fputs(usage, stderr);
		return 2;
	}
	init_config();
	if (!strcmp(cmd, "install") || !strcmp(cmd, "remove")) {
		if (argc < 3) die("usage: pkg %s <name>...", cmd);
		db_lock();
		for (int i = 2; i < argc; i++) {
			if (*cmd == 'i') pkg_install(argv[i]);
			else pkg_remove(argv[i]);
		}
		return 0;
	}
	if (!strcmp(cmd, "list") && argc == 2) return finish(cmd_list());
	if (!strcmp(cmd, "files") && argc == 3) return finish(cmd_files(argv[2]));
	if (!strcmp(cmd, "owner") && argc == 3) return finish(cmd_owner(argv[2]));
	if (!strcmp(cmd, "info") && argc == 3) return finish(cmd_info(argv[2]));
	if (!strcmp(cmd, "sync") && argc == 2) return finish(cmd_sync());
	die("bad command or arguments: '%s' (see pkg --help)", cmd);
}
