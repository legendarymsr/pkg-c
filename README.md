# pkg

A small source-based package manager in C, in the spirit of building
Linux From Scratch and BLFS by hand. Each package has a short recipe; the
recipes live in the [recipes](recipes) folder of this repository and
`pkg sync` fetches them. pkg downloads the source, checks its sha256,
builds it into a staging directory, installs it into a root, records every
file it put there, and removes it cleanly later.

It is about 1200 lines of C99 with no dependencies beyond a POSIX libc.
At runtime it calls `curl`, `tar`, `sha256sum` and `sh`, and `git` for
`pkg sync`.

## Quick start

```sh
make
sudo make install
sudo pkg sync
sudo pkg install vim
```

`pkg sync` clones this repository into `/var/db/pkg-repo` the first time
and updates it with `git pull --ff-only` after that. With `PKG_PATH` unset,
pkg looks for recipes in `/var/db/pkg-local` first and then in
`/var/db/pkg-repo/recipes`, so every recipe in the [recipes](recipes)
folder can be installed by name, and your own recipes in
`/var/db/pkg-local` take priority. Run `sudo pkg sync` again to get new
and updated recipes.

Recipes included: curl, fastfetch, git, hello, libpng, vim, zlib and zsh.

## Build and install

```sh
make
make test
make install                  # PREFIX=/usr/local by default
make install PREFIX=/usr DESTDIR=/tmp/stage
```

`make test` compiles `tests/run.c` and runs its 71 checks against the built
`pkg`, in a throwaway root under `/tmp`.

To check memory errors, build with the sanitizers and run the tests:

```sh
make clean
make CFLAGS="-O1 -g -fsanitize=address,undefined" LDFLAGS="-fsanitize=address,undefined"
make test
```

## Recipes

One plain-text file per package. `PKG_PATH` is a colon-separated list of
directories, searched left to right like the shell `PATH`. In each
directory pkg looks for `<name>/recipe`, then `<name>.recipe`, and the
first file found wins. Directories that do not exist are skipped.
Dependencies are looked up the same way, so a recipe in one directory can
depend on a recipe in another.

When `PKG_PATH` is not set, it is
`$PKG_ROOT/var/db/pkg-local:$PKG_ROOT/var/db/pkg-repo/recipes`: your own
recipes first, then the ones `pkg sync` fetched. Every entry must be an
absolute path, and empty entries are rejected.

```
name = hello
version = 2.12.1
source = https://ftp.gnu.org/gnu/hello/hello-${version}.tar.gz
sha256 = 8d99142afd92576f30b0cd7cb42a8dc6809998bc5d607d88761f512e26c7db20
depends = libfoo libbar
build {
    ./configure --prefix=/usr
    make
    make DESTDIR="$DESTDIR" install
}
```

- Lines are `key = value`. Lines starting with `#` and blank lines are ignored.
- `name`, `version`, `source`, `sha256` and the `build` block are required;
  `depends` is optional and space-separated.
- Package names use `a-z 0-9 . _ + -` and cannot start with a dot.
- `${name}` and `${version}` are expanded in `source`.
- `build {` starts a raw shell block that ends at a line containing only `}`.
  It runs with `sh -e -c` inside the unpacked source (or its single top-level
  directory) with `DESTDIR`, `PKG_NAME` and `PKG_VERSION` set. Install into
  `$DESTDIR`, never into the live system.

Mistakes are reported with the file and line, for example
`zlib/recipe:4: sha256 must be 64 hex characters`.

See [recipes](recipes) for real examples, such as [libpng](recipes/libpng/recipe),
which depends on zlib.

## Adding a package

This walks through adding vim as an example. Any other package works the same way.

### 1. Find where recipes live

Recipes live in the [recipes](recipes) folder of this repository, one per
package, as `recipes/<name>/recipe` or `recipes/<name>.recipe`. A new
recipe added there, by a commit or a pull request, reaches everyone on
their next `pkg sync`.

To keep a recipe for yourself, without putting it on GitHub, put it in
`/var/db/pkg-local`. pkg searches that directory before the synced
recipes, so your recipe is used even if the synced ones have a package
with the same name, and `pkg sync` never touches it:

```sh
sudo mkdir -p /var/db/pkg-local/vim
```

To work on a recipe for the [recipes](recipes) folder instead, use a
checkout of this repository:

```sh
git clone https://github.com/legendarymsr/pkg-c ~/pkg-c
mkdir -p ~/pkg-c/recipes/vim
```

### 2. Get the sha256 of the source

Download the source tarball and hash it. The first column of the output is
the sha256:

```sh
curl -L https://github.com/vim/vim/archive/refs/tags/v9.2.1514.tar.gz | sha256sum
```

### 3. Write the recipe

Create `/var/db/pkg-local/vim/recipe`, or `~/pkg-c/recipes/vim/recipe` for a shared recipe, with this content:

```
name = vim
version = 9.2.1514
source = https://github.com/vim/vim/archive/refs/tags/v${version}.tar.gz
sha256 = 64e9ac6cd9e3901dd52580ea813cb6e3ff4ae4ecb8eec02a291425777fac0a6b
build {
    echo '#define SYS_VIMRC_FILE "/etc/vimrc"' >> src/feature.h
    ./configure --prefix=/usr
    make
    make DESTDIR="$DESTDIR" install
    ln -sv vim "$DESTDIR/usr/bin/vi"
}
```

`${version}` in `source` is replaced by the `version` value, so a new
release only needs a new `version` and `sha256`. The build block is plain
shell and must install into `$DESTDIR`.

### 4. Dependencies

vim needs none. If a package needs another one, list it in `depends`,
separated by spaces, and give each dependency its own recipe in
one of the searched directories. Libraries from the base LFS system, such as OpenSSL, do not need
to be listed. For example, [libpng](recipes/libpng/recipe) depends on zlib:

```
depends = zlib
```

pkg then builds and installs zlib first when you install libpng.

With a personal recipe, list only the dependencies it needs: anything in
`recipes/` is still found by the default search.

### 5. Test in a scratch root

Point `PKG_ROOT` at an empty directory so nothing on the real system is
touched. For a personal recipe, copy it into the scratch root's
`var/db/pkg-local` and leave `PKG_PATH` unset, which also finds the synced
recipes for dependencies:

```sh
mkdir -p /tmp/pkgroot/var/db/pkg-local/vim
cp /var/db/pkg-local/vim/recipe /tmp/pkgroot/var/db/pkg-local/vim/recipe
PKG_ROOT=/tmp/pkgroot ./pkg install vim
PKG_ROOT=/tmp/pkgroot ./pkg list
PKG_ROOT=/tmp/pkgroot ./pkg owner /usr/bin/vim
PKG_ROOT=/tmp/pkgroot ./pkg remove vim
```

`list` should show `vim 9.2.1514`, and `owner` should say
`/usr/bin/vim is owned by vim 9.2.1514`. If the build fails, the work
directory under `/tmp/pkgroot/var/cache/pkg/work/vim/` is kept so you can
look at it.

For a recipe in a checkout, point `PKG_PATH` at its recipes folder
instead:

```sh
PKG_ROOT=/tmp/pkgroot PKG_PATH=$HOME/pkg-c/recipes ./pkg install vim
```

### 6. Install for real

A personal recipe in `/var/db/pkg-local` needs nothing else. A recipe in a
checkout is installed by pointing `PKG_PATH` at its recipes folder:

```sh
sudo pkg install vim
```

```sh
sudo PKG_PATH=$HOME/pkg-c/recipes pkg install vim
pkg list
pkg owner /usr/bin/vim
```

To remove it again:

```sh
sudo pkg remove vim
```

### 7. Share it

Commit the recipe and open a pull request. Once it is merged, anyone can
get it with `sudo pkg sync` and `sudo pkg install <name>`.

## Commands

```
pkg install <name>...   build and install packages and missing dependencies
pkg remove <name>...    remove installed packages
pkg list                list installed packages and their versions
pkg files <name>        list the files a package owns
pkg owner <path>        show which package owns a file
pkg info <name>         show version, dependencies and install status
pkg sync                clone or update the recipe repository with git
pkg -h, --help          show help
pkg --version           show the pkg version
```

`install` always (re)builds the packages you name and builds any dependency
that is not installed yet, dependencies first. If a different version was
installed, files the new version no longer ships are removed. Dependency
cycles are reported with the chain, such as `a -> b -> a`.

`remove` refuses while other installed packages depend on the package, for
example `libfoo is needed by: app other`. Name them in dependency order,
`pkg remove app libfoo`, to remove both.

`sync` clones `PKG_REPO` into `$PKG_ROOT/var/db/pkg-repo` with
`git clone --depth 1`, or runs `git pull --ff-only` there if it is already a
checkout. It holds the same lock as install and remove. It always updates
that checkout, even when `PKG_PATH` points somewhere else.

Status lines go to stdout as `==> ...`, errors to stderr as `pkg: ...`, and
any error gives a non-zero exit status.

## Environment

| Variable    | Meaning                     | Default                    |
|-------------|-----------------------------|----------------------------|
| `PKG_ROOT`  | install root                | `/`                        |
| `PKG_PATH`  | recipe directories, `:`-separated | `$PKG_ROOT/var/db/pkg-local:$PKG_ROOT/var/db/pkg-repo/recipes`|
| `PKG_REPO`  | git URL used by `pkg sync`  | `https://github.com/legendarymsr/pkg-c.git`|
| `PKG_DB`    | installed-package database  | `$PKG_ROOT/var/lib/pkg`    |
| `PKG_CACHE` | downloads and build dirs    | `$PKG_ROOT/var/cache/pkg`  |

`PKG_ROOT`, `PKG_DB`, `PKG_CACHE` and every `PKG_PATH` entry must be absolute paths. Point `PKG_ROOT` at a scratch directory to
try things out safely:

```sh
mkdir -p /tmp/root
PKG_ROOT=/tmp/root PKG_PATH=$PWD/recipes pkg install hello
PKG_ROOT=/tmp/root pkg files hello
```

## How it installs

1. Fetch the source into `$PKG_CACHE/src/<name>/` with `curl -fL`, unless a
   cached copy already matches the sha256. On a mismatch the download is
   deleted and pkg stops, showing the expected and actual hashes.
2. Unpack it into a fresh `$PKG_CACHE/work/<name>/` and run the build block.
   If the build fails, the work directory is kept for debugging.
3. Walk the staging directory. Paths with `..` components, and anything that
   would resolve outside `PKG_ROOT`, are refused.
4. Refuse if any file is already owned by another installed package.
5. Create directories, following existing symlinks to directories, so a
   merged-/usr root (`lib -> usr/lib`) keeps its symlinks. Each file is
   copied to `<path>.pkg-new` with its mode and then renamed into place;
   symlinks are recreated as symlinks.
6. Write the database entry and delete the work directory.

Removing deletes the package's files and symlinks (missing ones only give a
warning), then its directories deepest first, only if they are empty and not
symlinks. Directories that already existed and belong to no package are
never recorded, so they are never removed.

## Database

```
$PKG_DB/.lock           global lock (fcntl), held by install and remove
$PKG_DB/<name>/version  installed version
$PKG_DB/<name>/files    files and symlinks, one path per line, relative to the root
$PKG_DB/<name>/dirs     directories the package owns
$PKG_DB/<name>/depends  dependencies, one per line
```

Every file is written to a temporary file, synced, and renamed into place.
`version` is written last, so a half-written entry never counts as installed.
If another pkg holds the lock, pkg prints `waiting for another pkg to finish`
and waits.

## What it does not do

- No binary packages: everything is built from source.
- No signatures: integrity is the sha256 in the recipe, nothing more.
- No binary or partial syncing: `pkg sync` is a plain `git clone` or
  `git pull` of this repository, so it needs `git` and network access.
- No automatic upgrades: after a sync, `pkg install <name>` rebuilds a
  package at the new recipe version, but nothing upgrades by itself.
- No version constraints: `depends` names packages, not versions.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
