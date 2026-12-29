#!/usr/bin/env bash
# docs_only.sh [checkout]: prints docs_only=true when a pull request changes nothing but documents.
# HEAD must be the merge commit that GitHub makes for the pull request, with its parents.
set -euo pipefail
if [ "$GITHUB_EVENT_NAME" = pull_request ]; then
    files=$(git -C "${1:-.}" diff --name-only --no-renames HEAD^1 HEAD)
    if ! grep -qvE '\.md$|^docs/' <<< "$files"; then
        echo "docs_only=true"
        exit
    fi
fi
echo "docs_only=false"
