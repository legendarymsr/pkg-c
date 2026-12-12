/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pkg.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { K_NAME, K_VERSION, K_SOURCE, K_SHA256, K_DEPENDS, NKEYS };
static const char *const keys[NKEYS] = { "name", "version", "source", "sha256", "depends" };

static char *find_recipe(const char *name)
{
	char *list = xstrdup(cfg.path), *save, *p;
	if (!valid_name(name)) die("invalid package name '%s'", name);
	for (char *dir = strtok_r(list, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
		p = xasprintf("%s/%s/recipe", dir, name);
		if (access(p, F_OK) == 0) goto found;
		free(p);
		p = xasprintf("%s/%s.recipe", dir, name);
		if (access(p, F_OK) == 0) goto found;
		free(p);
	}
	free(list);
	die("no recipe for '%s' in %s", name, cfg.path);
found:
	free(list);
	return p;
}

static int valid_url(const char *s)
{
	size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+.-");
	return isalpha((unsigned char)*s) && !strncmp(s + n, "://", 3) && s[n + 3];
}

static void check_value(const char *file, size_t ln, int k, char *v, struct strlist *deps)
{
	if (k != K_DEPENDS && !*v) die("%s:%zu: empty value for '%s'", file, ln, keys[k]);
	switch (k) {
	case K_NAME:
		if (!valid_name(v))
			die("%s:%zu: invalid name '%s' (use a-z 0-9 . _ + -, no leading dot)",
			    file, ln, v);
		break;
	case K_VERSION:
		if (strcspn(v, " \t/") != strlen(v))
			die("%s:%zu: invalid version '%s'", file, ln, v);
		break;
	case K_SOURCE:
		if (!valid_url(v))
			die("%s:%zu: source must be a URL such as https://...", file, ln);
		break;
	case K_SHA256:
		if (strlen(v) != 64 || strspn(v, "0123456789abcdefABCDEF") != 64)
			die("%s:%zu: sha256 must be 64 hex characters", file, ln);
		for (char *p = v; *p; p++) *p = (char)tolower((unsigned char)*p);
		break;
	case K_DEPENDS:
		for (char *t = strtok(v, " \t"); t; t = strtok(NULL, " \t")) {
			if (!valid_name(t))
				die("%s:%zu: invalid dependency name '%s'", file, ln, t);
			if (!sl_has(deps, t)) sl_push(deps, t);
		}
		break;
	}
}

/* Expand ${name} and ${version}; anything else is copied as-is. */
static char *expand(const char *s, const struct recipe *r)
{
	char *out = xstrdup("");
	while (*s) {
		const char *d = strstr(s, "${"), *val = "";
		size_t lit = d ? (size_t)(d - s) : strlen(s), skip = 0;
		char *next;
		if (d && !strncmp(d, "${name}", 7)) val = r->name, skip = 7;
		else if (d && !strncmp(d, "${version}", 10)) val = r->version, skip = 10;
		else if (d) val = "${", skip = 2;
		next = xasprintf("%s%.*s%s", out, (int)lit, s, val);
		free(out);
		out = next;
		s += lit + skip;
	}
	return out;
}

static void parse(FILE *f, struct recipe *r, char *vals[NKEYS])
{
	char *line = NULL;
	size_t cap = 0, ln = 0, build_ln = 0;
	while (getline(&line, &cap, f) != -1) {
		char *t = trim(line), *eq, *key, *val, *next;
		int k;
		ln++;
		if (build_ln) {
			if (!strcmp(t, "}")) {
				build_ln = 0;
				continue;
			}
			next = xasprintf("%s%s\n", r->build, line);
			free(r->build);
			r->build = next;
			continue;
		}
		if (!*t || *t == '#') continue;
		if (!strncmp(t, "build", 5) && !strcmp(trim(t + 5), "{")) {
			if (r->build) die("%s:%zu: duplicate build block", r->file, ln);
			r->build = xstrdup("");
			build_ln = ln;
			continue;
		}
		if (!(eq = strchr(t, '=')))
			die("%s:%zu: expected 'key = value' or 'build {'", r->file, ln);
		*eq = '\0';
		key = trim(t);
		val = trim(eq + 1);
		for (k = 0; k < NKEYS && strcmp(key, keys[k]); k++) ;
		if (k == NKEYS) die("%s:%zu: unknown key '%s'", r->file, ln, key);
		if (vals[k]) die("%s:%zu: duplicate key '%s'", r->file, ln, key);
		vals[k] = xstrdup(val);
		check_value(r->file, ln, k, vals[k], &r->depends);
	}
	if (ferror(f)) die("%s: read error", r->file);
	if (build_ln) die("%s:%zu: build block is never closed with '}'", r->file, build_ln);
	free(line);
}

void recipe_load(const char *name, struct recipe *r)
{
	char *vals[NKEYS] = { NULL };
	FILE *f;
	memset(r, 0, sizeof *r);
	r->file = find_recipe(name);
	if (!(f = fopen(r->file, "r"))) die("%s: %s", r->file, strerror(errno));
	parse(f, r, vals);
	fclose(f);
	for (int k = K_NAME; k <= K_SHA256; k++)
		if (!vals[k]) die("%s: missing required key '%s'", r->file, keys[k]);
	if (!r->build) die("%s: missing required 'build { ... }' block", r->file);
	r->name = vals[K_NAME];
	r->version = vals[K_VERSION];
	r->sha256 = vals[K_SHA256];
	r->source = expand(vals[K_SOURCE], r);
	free(vals[K_SOURCE]); free(vals[K_DEPENDS]);
	if (strcmp(r->name, name)) die("%s: recipe is for '%s', not '%s'", r->file, r->name, name);
}

void recipe_free(struct recipe *r)
{
	free(r->file); free(r->name); free(r->version); free(r->source); free(r->sha256);
	free(r->build); sl_free(&r->depends);
}
