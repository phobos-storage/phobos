#!/bin/bash -xe

## Import a GitHub pull request under review as a GitLab merge request.
## Manually started from a web pipeline created with GRAB_PR set to the
## pull request number: the pull request head is pushed to a pr-<N> branch
## and a merge request is opened with its title and description.

REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

require_env GRAB_PR
require_env GITLAB_MIRRORING_USER_TOKEN
require_env MR_CREATION_TOKEN

GITHUB_REPO="phobos-storage/phobos"
BRANCH="pr-$GRAB_PR"
WORK=$(mktemp -d)

## Top-level string field of a pretty-printed JSON document, with the
## JSON escapes kept as-is, so that values can be relayed verbatim into
## a JSON request body
json_str() { ## json_str <field> <file>
    sed -n "s/^ *\"$1\": *\"\(\(\\\\.\|[^\"\\\\]\)*\)\".*/\1/p" "$2" |
        head -n1
}

_msg "fetching pull request #$GRAB_PR from $GITHUB_REPO"

#export http_proxy=$HTTP_PROXY_ADDR
#export https_proxy=$HTTP_PROXY_ADDR

## The mirroring token may be a fine-grained one without the pull request
## read permission, in which case fall back to anonymous access, which the
## public mirror allows.
if ! wget -O "$WORK/pr.json" \
        --header "Authorization: Bearer $GITLAB_MIRRORING_USER_TOKEN" \
        "https://api.github.com/repos/$GITHUB_REPO/pulls/$GRAB_PR" ; then
    _warn "GitHub API access with the mirroring token failed," \
        "retrying anonymously"
    wget -O "$WORK/pr.json" \
        "https://api.github.com/repos/$GITHUB_REPO/pulls/$GRAB_PR"
fi

STATE=$(json_str state "$WORK/pr.json")
TITLE=$(json_str title "$WORK/pr.json")
BODY=$(json_str body "$WORK/pr.json")
## the author is the first 'login' of the response, and the target
## branch is the 'ref' of the 'base' object, which follows the 'head' one
AUTHOR=$(json_str login "$WORK/pr.json")
BASE=$(sed -n '/^ *"base": {/,/^ *}/ s/^ *"ref": *"\([^"]*\)".*/\1/p' \
    "$WORK/pr.json" | head -n1)
URL="https://github.com/$GITHUB_REPO/pull/$GRAB_PR"

if [ -z "$STATE" ] || [ -z "$TITLE" ] || [ -z "$BASE" ] ; then
    _err "could not parse the pull request data"
    _err_cat "$WORK/pr.json"
    exit 1
fi
if [ "$STATE" != "open" ] ; then
    _err "pull request #$GRAB_PR is not open (state: '$STATE')"
    exit 1
fi

_msg "importing '$TITLE' into branch $BRANCH"
## refs/pull/N/head exists for every pull request, including those opened
## from forks, and carries the exact history under review
git fetch "https://$GITLAB_MIRRORING_USER_TOKEN@github.com/$GITHUB_REPO" \
    "+refs/pull/$GRAB_PR/head:refs/heads/$BRANCH"

## The CI job token pushes the branch, but the forge rejects it for
## the API (header and basic auth alike), so the merge request calls
## use the project access token in MR_CREATION_TOKEN
PUSH_URL="https://gitlab-ci-token:${CI_JOB_TOKEN}@${CI_SERVER_HOST}/${CI_PROJECT_PATH}.git"
AUTH="PRIVATE-TOKEN: ${MR_CREATION_TOKEN}"
MR_API_URL="$CI_API_V4_URL/projects/$CI_PROJECT_ID/merge_requests"

git push --force "$PUSH_URL" "refs/heads/$BRANCH"

## Relay the pull request description verbatim (JSON escapes included),
## with a pointer to the original
FOOTER="Imported from GitHub pull request #$GRAB_PR by @$AUTHOR: $URL"
DESC="$BODY"'\n\n---\n\n'"$FOOTER"

_msg "opening merge request for $BRANCH into $BASE"
{
    printf '{"source_branch":"%s","target_branch":"%s","title":"%s",' \
        "$BRANCH" "$BASE" "$TITLE"
    printf '"description":"%s","remove_source_branch":true}' "$DESC"
} > "$WORK/request.json"

unset http_proxy
unset https_proxy

## wget exits non-zero on error responses, so the status code is read
## back from the server response it prints with -S
CODE=$(wget -S --content-on-error -O "$WORK/mr.json" \
    --header "$AUTH" --header "Content-Type: application/json" \
    --post-file="$WORK/request.json" \
    "$MR_API_URL" 2> "$WORK/headers" || true
    sed -n 's/^ *HTTP\/[0-9.]* \([0-9][0-9][0-9]\).*/\1/p' \
        "$WORK/headers" | tail -n1)

if [ "$CODE" = "409" ] ; then
    ## The pull request was already imported: the push above brought the
    ## new head, update the existing merge request to match
    _warn "an open merge request already exists for $BRANCH, updating it"
    IID=$(wget -O - --header "$AUTH" \
            "$MR_API_URL?source_branch=$BRANCH&state=opened" |
            sed -n 's/^ *"iid": *\([0-9]*\).*/\1/p' | head -n1)
    if [ -z "$IID" ] ; then
        _err "no open merge request found to update"
        exit 1
    fi
    printf '{"title":"%s","target_branch":"%s","description":"%s"}' \
        "$TITLE" "$BASE" "$DESC" > "$WORK/request.json"
    CODE=$(wget -S --content-on-error -O "$WORK/mr.json" \
        --header "$AUTH" --header "Content-Type: application/json" \
        --method=PUT --body-file="$WORK/request.json" \
        "$MR_API_URL/$IID" 2> "$WORK/headers" || true
        sed -n 's/^ *HTTP\/[0-9.]* \([0-9][0-9][0-9]\).*/\1/p' \
            "$WORK/headers" | tail -n1)
fi

if [ "$CODE" != "200" ] && [ "$CODE" != "201" ] ; then
    _err "opening the merge request failed (HTTP $CODE)"
    _err_cat "$WORK/mr.json"
    _err_cat "$WORK/headers"
    exit 1
fi

MR_URL=$(sed -n 's/^ *"web_url": *"\([^"]*\)".*/\1/p' "$WORK/mr.json" |
    head -n1)
echo "merge request: $MR_URL"
