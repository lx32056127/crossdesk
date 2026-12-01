#!/usr/bin/env bash
set -euo pipefail

# All release publishers use the publish-release-metadata concurrency group.
release_tag=${1:?source release tag required}
assets=${2:?release asset directory required}
repo=${GITHUB_REPOSITORY:?}
if [[ ! "$release_tag" =~ ^((ios|android)-)?v[0-9]+(\.[0-9]+){1,3}(-[0-9]+)*(-g[0-9a-f]{8,40})?$ ]]; then
    echo "Unsupported release tag" >&2
    exit 1
fi
gh release view "$release_tag" --repo "$repo" --json tagName,name,body,publishedAt,isDraft,isPrerelease > release.json
jq -e '.isDraft == false and .isPrerelease == false' release.json >/dev/null
url="https://github.com/$repo/releases/download/update-channel/version.json"
status=$(curl --location --silent --show-error --retry 3 --max-time 40 -w '%{http_code}' -o current-version.json "$url")
case "$status" in
    200) ;;
    404) echo '{"downloads":{}}' > current-version.json ;;
    *) echo "Cannot read update manifest (HTTP $status)" >&2; exit 1 ;;
esac
python3 .github/scripts/update_version_manifest.py --current current-version.json --output version.json \
    --artifacts "$assets" --release-json release.json
if ! gh release view update-channel --repo "$repo" >/dev/null 2>&1; then
    gh release create update-channel --repo "$repo" --target "$GITHUB_SHA" --prerelease --latest=false \
        --title 'CrossDesk update channel' --notes 'Version manifest for CrossDesk clients.' version.json
else
    gh release upload update-channel version.json --clobber --repo "$repo"
fi
