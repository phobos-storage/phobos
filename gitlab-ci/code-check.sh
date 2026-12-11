#!/bin/bash -e

## Load helper utilities and ci variables
REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

## Check code
cmd git fetch --quiet origin $CI_MERGE_REQUEST_SOURCE_BRANCH_NAME
cmd git fetch --quiet origin $CI_MERGE_REQUEST_TARGET_BRANCH_NAME

src="origin/$CI_MERGE_REQUEST_SOURCE_BRANCH_NAME"
tgt="origin/$CI_MERGE_REQUEST_TARGET_BRANCH_NAME"

if [ "$src" == "$tgt" ]; then
    cmd git --no-pager diff HEAD~1 HEAD |
        ./scripts/checkpatch.pl -q --no-commit-msg --no-signoff --no-tree -
else
    cmd git --no-pager diff $tgt $src |
        ./scripts/checkpatch.pl -q --no-commit-msg --no-signoff --no-tree -
fi
