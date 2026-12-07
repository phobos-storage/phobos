#!/usr/bin/env bash

# -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
# vim:expandtab:shiftwidth=4:tabstop=4:

# This scripts configure/compile/run phobos tests.

# (c) 2014-2022 CEA/DAM
# Licensed under the terms of the GNU Lesser GPL License version 2.1

set -xe

function check_c_api()
{
    cd rpms/RPMS/x86_64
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
    cd -
}

#set phobos root as cwd from phobos/ci directory
cur_dir=$(dirname $(readlink -m $0))
cd "$cur_dir"/..

make_cmd="make"
test_dir="$PWD"
test_run="sudo -E make check"

while :
do
    case "$1" in
        --no-tests)
            make_cmd="make -j4"
            test_run="true"
            ;;
        --check-valgrind)
            test_run="sudo -E make check-valgrind"
            ;;
        --api)
            test_dir="tests/externs/api"
            ;;
        --cli)
            test_dir="tests/externs/cli"
            ;;
        --interns)
            test_dir="tests/interns"
            ;;
        --prod)
            test_dir="tests/prod"
            ;;
        --python)
            test_dir="src/cli/tests"
            test_run="sudo ./run_tests.sh"
            if [ "$configure_options" == "--enable-rados" ]; then
                test_run="sudo ./run_tests.sh rados"
            fi
            ;;
        --rpm)
            make_cmd="make && make rpm"
            test_run="check_c_api"
            ;;
        --enable-rados)
            configure_options="--enable-rados"
            if [ "$test_dir" == "src/cli/tests" ]; then
                test_run="sudo ./run_tests.sh rados"
            fi
            ;;
        *)
            if [ ! -z "$1" ]; then
                echo "invalid command '$1' given, exiting"
                exit 1
            fi
            break
            ;;
    esac

    shift
done

# export PKG_CONFIG_PATH=/usr/pgsql-9.4/lib/pkgconfig;
./autogen.sh
./configure $configure_options

eval $make_cmd

# FIXME: when cloning the repo, some scripts do not have o+rx
# permissions, it is however necessary to execute them as postgres,
# as well as when running valgrind tests
chmod    o+rx . ..
chmod -R o+rx src tests

phobos_conf=tests/phobos.conf
test_db="$(grep "dbname" "$phobos_conf" | awk -F 'dbname=' '{print $2}' | \
           cut -d ' ' -f1)"

sudo -u postgres ./scripts/phobos_db_local drop_db -d "$test_db" || true
sudo -u postgres ./scripts/phobos_db_local setup_db -d "$test_db" -p phobos
export VERBOSE=1

cd $test_dir
eval $test_run
