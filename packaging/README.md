# Packaging turbomost

`turbomost` is the package name.  It installs `/usr/bin/turbomost` and
`/usr/bin/turbomost-kitty`, the skins and the icon of the kitty window in
`/usr/share/turbomost`, two desktop entries, the icons in the hicolor theme and
a manual page.  libcurl is loaded at run time, so every recipe names it as a
dependency of its own.

## Nothing to edit for a release

No recipe here names a version.  The version comes from the release tag, which
is named `turbomost-X.Y.Z` and has to agree with the version in `meson.build`,
and `packaging/prepare.sh` writes the files that have to name one:

| Generated | From |
| --- | --- |
| `debian/changelog` | the `turbomost-*` tags and `CHANGELOG.md` |
| `packaging/rpm/turbomost.spec` | `turbomost.spec.in`, the tags and `CHANGELOG.md` |
| `packaging/arch/PKGBUILD` | `PKGBUILD.in` |
| `packaging/gentoo/turbomost-<version>.ebuild` | `turbomost.ebuild.in` |
| `packaging/alpine/APKBUILD` | `APKBUILD.in` |
| `packaging/nix/package.nix` | `package.nix.in` |

All of them are in `.gitignore`.  Making a release is therefore: set the
version in `meson.build`, write its section of `CHANGELOG.md`, tag, and let the
`release` workflow build:

```sh
git tag -a turbomost-X.Y.Z -m "turbomost X.Y.Z"
git push origin turbomost-X.Y.Z
```

The changelogs take their entries from the section of `CHANGELOG.md` for the
version, and from the annotated tag message when there is no such section;
their dates come from the tag.  A version with no tag of its own is a test
build, and its Debian entry is marked `UNRELEASED`.  Only release versions are
accepted, `1.0.1` and the like.

## Release source

`packaging/release-source.sh` creates the archive that every recipe consumes,
and that is uploaded as the release asset `turbomost-<version>.tar.gz`:

```sh
packaging/release-source.sh X.Y.Z turbomost-X.Y.Z
```

It is the tree of the tag as `git archive` gives it, with `.tarball-version`
added.  The same tag always gives the same bytes.  `debian/`, `packaging/` and
`flake.nix` carry `export-ignore` in `.gitattributes` and are absent from it.

## What the workflows build

The `release` workflow, on a tag, makes a draft release with the archive and
attaches the packages:

| Packages | Built in | Checked |
| --- | --- | --- |
| `.deb` | Debian 13 and Ubuntu 26.04, amd64 and arm64 | lintian; installed with apt in a plain image |
| `.rpm` | Fedora, x86_64 and aarch64 | rpmlint; installed with dnf in a plain image |
| `.pkg.tar.zst` | Arch Linux, x86_64 | installed with pacman in a plain image |

The `ci-packaging` workflow runs the linters of the distributions on every
push that touches `debian/`, `packaging/` or a `meson.build`: lintian in Debian
unstable, failing on warnings; pkgcheck on the ebuild; apkbuild-lint and a
build in Alpine edge; nixfmt, nixpkgs-vet and a build in Nix, and the flake.

The Alpine, Gentoo and Nix recipes are for those distributions' own
repositories, where their reviewers change them; bring a change made there
back here.

## Building by hand

Debian and Ubuntu, from the release archive with `debian/` copied into it:

```sh
packaging/release-source.sh X.Y.Z turbomost-X.Y.Z
packaging/prepare.sh X.Y.Z dist/turbomost-X.Y.Z.tar.gz
tar -xf dist/turbomost-X.Y.Z.tar.gz -C /tmp
cp dist/turbomost-X.Y.Z.tar.gz /tmp/turbomost_X.Y.Z.orig.tar.gz
cp -r debian /tmp/turbomost-X.Y.Z/
cd /tmp/turbomost-X.Y.Z && dpkg-buildpackage -us -uc
```

`sudo apt install ../turbomost_*.deb` installs the result.

For a PPA, see below.

RPM:

```sh
packaging/prepare.sh X.Y.Z dist/turbomost-X.Y.Z.tar.gz
cp dist/turbomost-X.Y.Z.tar.gz ~/rpmbuild/SOURCES/
rpmbuild -ba packaging/rpm/turbomost.spec
```

Arch, where `makepkg` finds the archive next to the `PKGBUILD`:

```sh
packaging/prepare.sh X.Y.Z dist/turbomost-X.Y.Z.tar.gz
cp dist/turbomost-X.Y.Z.tar.gz packaging/arch/
cd packaging/arch && makepkg -si
```

Nix, from this tree:

```sh
nix run github:blue-panels/turbomost
```

## Launchpad PPA

`ppa:bluepanels/turbomost` builds the binaries itself.  What it takes is a
signed **source** package for each Ubuntu series, and `packaging/ppa-source.sh`
makes them:

```sh
packaging/release-source.sh X.Y.Z turbomost-X.Y.Z
NOSIGN=yes packaging/ppa-source.sh X.Y.Z dist/turbomost-X.Y.Z.tar.gz resolute:26.04
UPLOAD=yes PPA=ppa:OWNER/NAME packaging/ppa-source.sh X.Y.Z dist/turbomost-X.Y.Z.tar.gz resolute:26.04
```

`NOSIGN=yes` is a dry run, and `SIGN_KEY` picks the key.

The `release` workflow uploads on a tag push.  It takes from the settings of
the repository the variables `PPA_TARGET` (`ppa:OWNER/NAME`) and `PPA_SERIES`
(`resolute:26.04`, several with a space between them; the job is off without it) and the secret
`PPA_GPG_KEY`, a key known to Launchpad.  Started by hand, it only builds and
signs, unless `upload_to_ppa` is set:

```sh
gh workflow run release.yml -f tag=turbomost-X.Y.Z -f upload_to_ppa=true
```

A PPA keeps every version it has ever accepted and never takes one twice.  An
upload that was rejected or turned out broken comes back with a higher
`ppa_revision` (`PPA_REVISION` of the script): `~ubuntu26.04.2`.

26.04 is the oldest series to upload to.  The libcurl of 24.04 has no WebSocket,
which turbomost receives new messages over: it would build there, and show none
as they come.

All series of a release share one `turbomost_X.Y.Z.orig.tar.gz`: use the
published archive for each of them.  The architectures are set in the settings
of the PPA on Launchpad.
