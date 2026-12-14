#!/bin/bash -e

## Load helper utilities and ci variables
REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

## Options
pylint_log=pylint.log

## Identify files to run through pylint
cmd git fetch --quiet origin $CI_MERGE_REQUEST_SOURCE_BRANCH_NAME
cmd git fetch --quiet origin $CI_MERGE_REQUEST_TARGET_BRANCH_NAME

src="origin/$CI_MERGE_REQUEST_SOURCE_BRANCH_NAME"
tgt="origin/$CI_MERGE_REQUEST_TARGET_BRANCH_NAME"

to_check=$(git --no-pager diff --name-only --diff-filter=d $src $tgt |
            grep "\.py$" | tr '\n' ' ')

if [[ -z "$to_check" ]] ; then
  _msg No files to check!
  exit 0
fi

cmd export PYTHONPATH=src/cli

set -o pipefail
set -x
pylint-3 \
 --msg-template="{path}:{line}: [{msg_id}, {symbol}, {obj}] {msg}" \
 --good-names=dss,cluster,i,j,k,ex,Run,_,rc,v,fd \
 --disable=duplicate-code,locally-disabled,fixme $to_check
