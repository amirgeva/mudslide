#!/usr/bin/env bash
# Builds the Linux .deb in WSL and, only with --upload, pushes it to itch.io.
# Runs on Windows in Git Bash, like tools/release_windows.sh.
#
# tools/build_deb.sh does the work inside a WSL distro: it builds the package
# from this checkout, runs the tests and checks the .deb. This script runs it,
# collects the .deb in dist/ and, with --upload, pushes it to the itch.io
# "linux-deb" channel with butler (which runs on Windows).
#
# The default distro is Ubuntu-22.04, because the package's library
# dependencies come from the system that builds it: a 22.04 build installs on
# 22.04 and every newer release. The distro needs dpkg-dev, debhelper, cmake,
# g++ and libsdl2-dev; "tools/build_deb.sh --install-deps" run in it once adds
# them.
#
# Usage: tools/release_linux.sh                    build, test, package
#        tools/release_linux.sh --upload           ... and upload to tools/release/itch-target
#        tools/release_linux.sh --upload user/game ... and upload there
# Environment: WSL_DISTRO (default Ubuntu-22.04), BUTLER (path to butler.exe)
set -euo pipefail
cd "$(dirname "$0")/.."

DISTRO=${WSL_DISTRO:-Ubuntu-22.04}
CHANNEL=linux-deb

UPLOAD=0
TARGET=
if [[ ${1:-} == --upload ]]; then
  UPLOAD=1
  TARGET=${2:-}
  if [[ -z "$TARGET" && -f tools/release/itch-target ]]; then TARGET=$(tr -d ' \r\n' < tools/release/itch-target); fi
  if [[ -z "$TARGET" ]]; then
    echo "--upload needs user/game, or a tools/release/itch-target file" >&2
    exit 1
  fi
elif [[ -n ${1:-} ]]; then
  echo "usage: $0 [--upload [user/game]]" >&2
  exit 1
fi

# The package version, e.g. 1.0.0-1, from the top debian/changelog entry.
DEB_VERSION=$(head -n 1 debian/changelog | sed -n 's/^[^ ]* (\([^)]*\)).*/\1/p')
SOURCE=$(head -n 1 debian/changelog | cut -d' ' -f1)
DEB=dist/${SOURCE}_${DEB_VERSION#*:}_amd64.deb

echo "== Building $SOURCE $DEB_VERSION in WSL $DISTRO"
mkdir -p dist
rm -f "$DEB"
MSYS_NO_PATHCONV=1 wsl.exe -d "$DISTRO" --cd "$(cygpath -w "$PWD")" --exec bash tools/build_deb.sh --copy-to dist
[[ -f "$DEB" ]] || { echo "$DEB was not made" >&2; exit 1; }
ls -l "$DEB"

if [[ $UPLOAD == 1 ]]; then
  BUTLER=${BUTLER:-$(command -v butler || command -v butler.exe || true)}
  if [[ -z "$BUTLER" ]]; then
    echo "butler not found: put it on PATH or set BUTLER=/path/to/butler.exe" >&2
    exit 1
  fi
  echo "== Uploading to itch.io: $TARGET:$CHANNEL ($DEB_VERSION)"
  "$BUTLER" push "$DEB" "$TARGET:$CHANNEL" --userversion "$DEB_VERSION"
  "$BUTLER" status "$TARGET:$CHANNEL" || true
fi
