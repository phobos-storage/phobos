#!/bin/bash

GREEN='\033[0;32m'
ORANGE='\033[38;2;255;165;0m'
RED='\033[0;31m'
NC='\033[0m'

is_set() {
    ! [[ -z "${!1+x}" ]];
}

_msg() {
    if is_set cmd_prefix ; then
        echo -e "${GREEN}${cmd_prefix} $@ ${NC}" >&2
    else
        echo -e "${GREEN}+ $@ ${NC}" >&2
    fi
}

cmd() {
    _msg "$@"
    eval "$@"
}

_warn() {
    echo -e "${ORANGE}$@${NC}"
}

_err() {
    echo -e "${RED}$@${NC}"
}

_err_cat() {
    echo -e "${RED}"
    cat $1
    echo -e "${NC}"
}

_cat_red() {
    _err_cat $1
}

_cat_green() {
    echo -e "${GREEN}"
    cat $1
    echo -e "${NC}"
}

require_env() {
    if ! is_set $1 ; then
        _err error: required environment variable is not set: $1
        exit 1
    fi
}

export_mc_variables()
{
    annex_push=$(echo "
import sys
from urllib.parse import urlparse

url = \"$S3_STORAGE_SERVER\"
urlp = urlparse(url)

print(f\"{urlp.scheme}:{urlp.netloc}:{urlp.path}\")
" | python3)

    echo "annex_push = '$annex_push'"
    scheme=$(echo $annex_push | cut -d: -f1)
    netloc=$(echo $annex_push | cut -d: -f2)
    prefix=$(echo $annex_push | cut -d: -f3)
    alias=annex
    mcpath=$alias$prefix

    export MC_BUCKET_PATH="$mcpath"
    export MC_HOST_$alias=$scheme://$AWS_ACCESS_KEY_ID:$AWS_SECRET_ACCESS_KEY:$AWS_SESSION_TOKEN@$netloc
}
