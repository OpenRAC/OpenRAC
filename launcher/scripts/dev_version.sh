#!/usr/bin/env bash
# The version a build of a branch carries before its -dev.<run> (.github/workflows/launcher.yml):
# the newer of tauri.conf.json's and the latest launcher-v<version> tag (in REPOSITORY or in
# OpenRAC's own), or, when that version is already released, the next patch that is not. A stable
# release commits no version (stable-release.yml), so the tag is what says it. A build of a branch is then always
# newer than the release a launcher may be on, so the launcher can switch to Development and update
# (docs/RELEASING.md). A repository that cannot be asked (a private fork) counts as having no tag.
#
#   scripts/dev_version.sh CONF REPOSITORY      # scripts/dev_version.sh src-tauri/tauri.conf.json someone/OpenRAC
set -euo pipefail

version=$(node -p "require(require('path').resolve(process.argv[1])).version" "$1")

released() {
    local repo
    for repo in "$2" OpenRAC/OpenRAC; do
        git ls-remote --exit-code --tags "https://github.com/$repo" "refs/tags/launcher-v$1" > /dev/null 2>&1 && return 0
    done
    return 1
}

# The highest X.Y.Z of the launcher-v tags of both repositories.
latest=$(for repo in "$2" OpenRAC/OpenRAC; do
    git ls-remote --tags --refs "https://github.com/$repo" 'launcher-v*' 2> /dev/null || true
done | sed -n 's#.*refs/tags/launcher-v##p' | grep -E '^[0-9]+\.[0-9]+\.[0-9]+$' | sort -t. -k1,1n -k2,2n -k3,3n | tail -1 || true)
if [ -n "$latest" ] && [ "$(printf '%s\n' "$version" "$latest" | sort -t. -k1,1n -k2,2n -k3,3n | tail -1)" = "$latest" ]; then
    version=$latest
fi

while released "$version" "$2"; do
    IFS=. read -r major minor patch <<< "$version"
    version="$major.$minor.$((patch + 1))"
done
echo "$version"
