#!/usr/bin/env bash
# Builds the Debian/Ubuntu package (.deb) of the game and checks it.
# Runs on Debian or Ubuntu, natively or in WSL. From Windows, use
# tools/release_linux.sh, which runs this in WSL and can upload the result.
#
# Usage: tools/build_deb.sh [options]
#   --install-deps   Install missing build dependencies with apt (uses sudo)
#   --source         Also build the source package (.dsc, .debian.tar.xz)
#   --no-check       Skip the tests (sets DEB_BUILD_OPTIONS=nocheck)
#   --out DIR        Where to build (default: build/deb, or ~/build/<repo>-deb
#                    when the repo is on a Windows drive under /mnt)
#   --copy-to DIR    Copy the finished .deb to DIR
#   -h, --help       Show this help
#
# The package's library dependencies come from the system it is built on, so
# build on the oldest release it should install on: a .deb built on Ubuntu
# 22.04 installs on 22.04 and every newer release.
#
# The upstream tarball (<source>_<version>.orig.tar.gz) holds the files git
# tracks or would track, except debian/, with LF line endings and the file
# modes git records, so a Windows checkout gives the same tarball as a Linux
# one. It is unpacked in the build folder, debian/ is added and
# dpkg-buildpackage runs there. The .deb is then checked: its version, no
# missing libraries, and the game must render a frame off-screen.
set -euo pipefail

# ---- CONFIG -------------------------------------------------------------
EXE_NAME=mudslide                      # installed as /usr/games/$EXE_NAME
SMOKE_ARGS=(--screenshot @DIR@/smoke.bmp --scene menu)   # must write @DIR@/smoke.bmp
# -------------------------------------------------------------------------

die() { echo "build_deb: error: $*" >&2; exit 1; }
info() { echo "build_deb: $*"; }
usage() { sed -n '6,/^#   -h/s/^# \{0,1\}//p' "$0"; }

install_deps=0 source_pkg=0 no_check=0 out= copy_to=
while [[ $# -gt 0 ]]; do
    case "$1" in
        --install-deps) install_deps=1 ;;
        --source)       source_pkg=1 ;;
        --no-check)     no_check=1 ;;
        --out)          [[ $# -ge 2 ]] || die "--out needs a directory"; out=$2; shift ;;
        --copy-to)      [[ $# -ge 2 ]] || die "--copy-to needs a directory"; copy_to=$2; shift ;;
        -h|--help)      usage; exit 0 ;;
        *)              usage >&2; die "unknown option: $1" ;;
    esac
    shift
done

top=$(cd "$(dirname "$0")/.." && pwd)
cd "$top"
[[ -f debian/control ]] || die "debian/control not found in $top"
for tool in dpkg-buildpackage dpkg-parsechangelog dpkg-checkbuilddeps dpkg-deb git tar gzip; do
    command -v "$tool" >/dev/null 2>&1 || die "$tool not found (sudo apt install dpkg-dev debhelper git)"
done

# dpkg-deb refuses the permissions of Windows drives, so build in Linux.
if [[ -z "$out" ]]; then
    case "$top" in
        /mnt/[a-z]/*) out=$HOME/build/$(basename "$top")-deb ;;
        *)            out=$top/build/deb ;;
    esac
fi
mkdir -p "$out"
out=$(cd "$out" && pwd)
case "$out" in /mnt/[a-z]/*) die "--out must be a Linux folder, not a Windows drive: $out" ;; esac

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# A copy of debian/ with LF line endings (a Windows checkout may have CRLF).
mkdir -p "$work/debian"
(cd debian && find . -type f) | while IFS= read -r f; do
    mkdir -p "$work/debian/$(dirname "$f")"
    sed 's/\r$//' "debian/$f" > "$work/debian/$f"
    chmod 644 "$work/debian/$f"
done
chmod 755 "$work/debian/rules"

# --- Build dependencies -----------------------------------------------------
if ! missing=$(dpkg-checkbuilddeps "$work/debian/control" 2>&1); then
    if [[ $install_deps == 1 ]]; then
        info "installing build dependencies"
        sudo apt-get update
        sudo apt-get install -y --no-install-recommends dpkg-dev
        sudo apt-get build-dep -y "$work"
    else
        echo "$missing" >&2
        die "missing build dependencies; rerun with --install-deps"
    fi
fi

# --- Version ----------------------------------------------------------------
changelog=$work/debian/changelog
source=$(dpkg-parsechangelog -l "$changelog" -S Source)
version=$(dpkg-parsechangelog -l "$changelog" -S Version)
upstream=${version#*:}         # drop epoch
upstream=${upstream%-*}        # drop Debian revision
timestamp=$(dpkg-parsechangelog -l "$changelog" -S Timestamp)
cmake_version=$(sed -n 's/^project([A-Za-z0-9_]* VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt | tr -d '\r')
[[ "$cmake_version" == "$upstream" ]] ||
    die "debian/changelog says $upstream but CMakeLists.txt says ${cmake_version:-nothing}; add a changelog entry (dch -v $cmake_version-1)"
info "packaging $source $version"

# --- Upstream tarball -------------------------------------------------------
git rev-parse --is-inside-work-tree >/dev/null 2>&1 || die "$top is not a git checkout"
# autocrlf=true: CRLF files in a Windows checkout are not changes. No optional
# locks: do not write this system's file stats into a Windows checkout's index.
if [[ -n "$(git -c core.autocrlf=true --no-optional-locks status --porcelain -- . ':!debian')" ]]; then
    info "warning: the working tree has uncommitted changes; they are included"
fi

name=$source-$upstream
stage=$work/stage/$name
mkdir -p "$stage"
declare -A executable=()
while IFS= read -r -d '' entry; do
    if [[ ${entry%% *} == 100755 ]]; then executable[${entry#*$'\t'}]=1; fi
done < <(git ls-files -s -z)

count=0
while IFS= read -r -d '' entry; do
    path=${entry#*$'\t'}
    if [[ $path == debian/* || ! -f $path ]]; then continue; fi   # packaging, deleted files
    eol=$(echo "${entry%%$'\t'*}" | awk '{print $2}')      # w/lf, w/crlf, w/-text, ...
    mkdir -p "$stage/$(dirname "$path")"
    case "$eol" in
        w/crlf|w/mixed) sed 's/\r$//' "$path" > "$stage/$path" ;;
        *)              cp "$path" "$stage/$path" ;;
    esac
    chmod "$([[ -n ${executable[$path]:-} ]] && echo 755 || echo 644)" "$stage/$path"
    count=$((count + 1))
done < <(git ls-files -z --eol --cached --others --exclude-standard)
[[ $count -gt 0 ]] || die "no source files found"

# Reproducible: fixed order, owner and mtime (the changelog's date).
orig=$out/${source}_${upstream}.orig.tar.gz
tar --create --format=gnu --sort=name -C "$work/stage" \
    --owner=0 --group=0 --numeric-owner --mtime="@$timestamp" "$name" | gzip -9n > "$orig.tmp"
mv "$orig.tmp" "$orig"
info "wrote $orig ($count files)"

# --- Build in a clean tree --------------------------------------------------
srcdir=$out/$name
rm -rf "$srcdir"
tar -xzf "$orig" -C "$out"
cp -a "$work/debian" "$srcdir/debian"

args=(-us -uc)
if [[ $source_pkg == 1 ]]; then args+=(-sa); else args+=(-b); fi
if [[ $no_check == 1 ]]; then
    export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:+$DEB_BUILD_OPTIONS }nocheck"
fi
info "running dpkg-buildpackage ${args[*]} in $srcdir"
(cd "$srcdir" && dpkg-buildpackage "${args[@]}")

# --- Check the .deb ---------------------------------------------------------
arch=$(dpkg-architecture -qDEB_HOST_ARCH)
deb=$out/${source}_${version#*:}_${arch}.deb
[[ -f "$deb" ]] || die "$deb was not built"
info "checking $deb"
dpkg-deb -f "$deb" Package Version Architecture Installed-Size Depends | sed 's/^/  /'

check=$work/check
dpkg-deb -x "$deb" "$check"
exe=$check/usr/games/$EXE_NAME
[[ -x "$exe" ]] || die "the package has no /usr/games/$EXE_NAME"
for f in "usr/share/applications/$EXE_NAME.desktop" "usr/share/man/man6/$EXE_NAME.6.gz" \
         "usr/share/icons/hicolor/256x256/apps/$EXE_NAME.png" usr/share/metainfo; do
    [[ -e "$check/$f" ]] || die "the package has no /$f"
done
if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$check/usr/share/applications/$EXE_NAME.desktop"
fi
if ldd "$exe" | grep "not found"; then die "$EXE_NAME needs libraries this system lacks"; fi

smoke=("${SMOKE_ARGS[@]//@DIR@/$check}")
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$exe" "${smoke[@]}" ||
    die "$EXE_NAME ${smoke[*]} failed"
[[ -s "$check/smoke.bmp" ]] || die "$EXE_NAME did not render a frame"
info "the game starts and renders off-screen"

if [[ -n "$copy_to" ]]; then
    mkdir -p "$copy_to"
    cp "$deb" "$copy_to/"
    info "copied to $copy_to/$(basename "$deb")"
fi
info "done: $deb"
