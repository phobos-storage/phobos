#!/bin/sh

# Load helper utilities
REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

# Ensure required environment variables are present
require_env AWS_ACCESS_KEY_ID
require_env AWS_SECRET_ACCESS_KEY
require_env S3_STORAGE_SERVER
require_env QUADSTOR_FILE

export http_proxy=$HTTP_PROXY_ADDR
export https_proxy=$HTTP_PROXY_ADDR

cmd dnf install -y kernel-devel-$(uname -r) kernel-headers-$(uname -r)
dnf install -y $(cat ./gitlab-ci/dependencies.txt)

cmd wget -vv https://github.com/minio/mc/releases/download/RELEASE.2025-08-13T08-35-41Z/mcli-20250813083541.0.0-1.x86_64.rpm
sudo dnf install -y mcli*.rpm

export_mc_variables

cmd mcli cp --quiet $MC_BUCKET_PATH/$QUADSTOR_FILE .

cmd dnf install -y $QUADSTOR_FILE
