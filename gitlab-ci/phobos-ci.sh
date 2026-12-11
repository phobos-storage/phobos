#!/bin/bash -xe

## Load helper utilities and ci variables
REPO_ROOT=$(git rev-parse --show-toplevel)
. $REPO_ROOT/gitlab-ci/utilities.sh

# Setup TAPE LIBRARY IF NEEDED
if [ "$WITH_QUADSTORVTL" = "true" ] &&
   [ $(test ! -L /dev/changer && echo "nop") ]; then
    sh ci/setup_quadstor.sh
fi

for opt in "$@"; do
    case "$opt" in
        --enable-rados)
            if [ $(test ! -f /etc/ceph/ceph.conf && echo "nop") ]; then
                echo "Setup Ceph VMs"
                sh ci/setup_ceph.sh
            fi
            ;;
        --setup)
            echo "Setup RPM"
            sh ci/install-ci.sh $@
            exit 0
            ;;
        --install)
            echo "Setup RPM"
            sh ci/install-ci.sh $@
            exit 0
            ;;
    esac
done

trap "rm -f /tmp/phobos_test.lock" EXIT

mkdir -p /var/run/postgresql
chown -R postgres: /var/run/postgresql
sudo -u postgres bash -c 'initdb -D /var/lib/pgsql/db'
/usr/bin/postgresql-setup --initdb
cp ./gitlab-ci/pg_hba.conf /var/lib/pgsql/data/pg_hba.conf
systemctl start postgresql
systemctl status postgresql

echo "Run tests"
sh ci/run-ci.sh $@

# Will be used later for coredump retrieval
#if [ "$?" != "0" ]; then
#    set -x
#    pwd
#    sudo coredumpctl list
#    mkdir coredumps
#    sudo coredumpctl dump -o coredumps/dump
#fi
