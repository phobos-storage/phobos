#!/bin/bash -xe

## Load helper utilities and ci variables
REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

# Setup TAPE LIBRARY IF NEEDED
if [ "$WITH_QUADSTORVTL" = "true" ] &&
   [ $(test ! -L /dev/changer && echo "nop") ]; then
    sh ci/setup_quadstor.sh
fi

if [ "$1" = "--enable-rados" ] &&
   [ $(test ! -f /etc/ceph/ceph.conf && echo "nop") ]; then
    echo "Setup Ceph VMs"
    sh ci/setup_ceph.sh
fi

trap "rm -f /tmp/phobos_test.lock" EXIT

mkdir -p /var/run/postgresql
chown -R postgres: /var/run/postgresql
sudo -u postgres bash -c 'initdb -D /var/lib/pgsql/db'
/usr/bin/postgresql-setup --initdb
cp ./gitlab-ci/pg_hba.conf /var/lib/pgsql/data/pg_hba.conf
systemctl start postgresql
systemctl status postgresql

# Setup phobos RPM
if [ "$1" = "setup" ] || [ "$1" = "install" ]; then
    echo "Setup RPM"
    sh ci/install-ci.sh $2
# Tests
elif [ "$1" = "--check-valgrind" ]; then
    echo "Run valgrind tests"
    sh ci/run-ci.sh --check-valgrind $2
else
    echo "Run tests"
    sh ci/run-ci.sh $1
fi

# Will be used later for coredump retrieval
#if [ "$?" != "0" ]; then
#    set -x
#    pwd
#    sudo coredumpctl list
#    mkdir coredumps
#    sudo coredumpctl dump -o coredumps/dump
#fi
