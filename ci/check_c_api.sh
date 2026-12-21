#!/usr/bin/env bash

# -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
# vim:expandtab:shiftwidth=4:tabstop=4:

# This script installs the phobos and phobos-devel RPMs and checks the
# C API of the devel package: it compiles and links a test program against
# the installed headers and libraries, through the pkg-config file shipped
# by phobos-devel.

# (c) 2014-2026 CEA/DAM
# Licensed under the terms of the GNU Lesser GPL License version 2.1

set -xe

# directory holding the RPMs to check, relative to the phobos root
rpm_dir="${1:-rpms/RPMS/x86_64}"

cd "$rpm_dir"

cat <<EOF > test_c_api.c
#include <phobos_store.h>
#include <phobos_admin.h>

int main(void)
{
    // We call phobos_init to prevent the linker from optimizing away the link
    phobos_init();
    return 0;
}
EOF

sudo dnf --cacheonly -y install phobos-[1-9]* phobos-devel*
# Compile and link to verify the pkg-config file and the devel package
# integrity
gcc -o test_c_api test_c_api.c `pkg-config --cflags --libs phobos`
rm -f test_c_api test_c_api.c
sudo dnf --cacheonly -y remove phobos phobos-devel
