#!/bin/bash -xe
#
# Local variant of phobos-hsm.sh: runs the same phobos + lustre HSM
# acceptance tests on a single machine, without pcocc.
#
#  - lustre, the coordinatool, the copytool and redis are installed with dnf
#  - phobos is built and installed from an already-available repository
#  - WITH_QUADSTORVTL=true sets up the quadstor VTL when /dev/changer is
#    missing (the phobos.conf used by the flow defaults to the tape family)
#  - must run as root
#
# Usage: phobos-hsm-local.sh [phobos_repository]    (default: current directory)

HARNESS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
PHOBOS_DIR="${1:-$PWD}"

VERBOSE=${VERBOSE:-false}

if ! grep -q phobos "$PHOBOS_DIR/README.md"; then
    echo "error: '$PHOBOS_DIR' does not look like a phobos repository" >&2
    exit 1
fi

# Filesystem under test and role variables; the node names (vm0) are
# ignored, every component runs on the local machine.
source "$HARNESS_DIR/hsm-test/config/etc/stk/hsm_phobos.stk"
export MOUNT

## phobos build dependencies
dnf install -y $(cat "$HARNESS_DIR/dependencies.txt")

## Build and install phobos from the local repository, before the dnf
## packages below so that nothing pulls a distro phobos in its place.
pushd "$PHOBOS_DIR" >/dev/null
./autogen.sh
./configure --prefix /usr
make rpm
pushd rpms/RPMS/x86_64 >/dev/null
rpm -U phobos-[1-9]* phobos-devel*
popd >/dev/null
popd >/dev/null

## Lustre, coordinatool, copytool and redis
dnf install -y lustre lustre-tests lustre-client \
               coordinatool-phobos coordinatool-lib lhsmtool_phobos redis

## Tape library: phobos.conf handles the tape family (and defaults to it),
## so provide a changer through the quadstor VTL when none is present
if [ "$WITH_QUADSTORVTL" = "true" ] && [ ! -L /dev/changer ]; then
    sh "$PHOBOS_DIR/ci/setup_quadstor.sh"
fi

## PostgreSQL hosting the phobos database
if [[ ! -f /var/lib/pgsql/data/PG_VERSION ]]; then
    postgresql-setup --initdb
fi
cp "$HARNESS_DIR/pg_hba.conf" /var/lib/pgsql/data/pg_hba.conf
systemctl restart postgresql

## Configuration: replace the pcocc VM hostnames with localhost
sed -E 's/^(connect_string *=.*)host=[^ ]*/\1host=localhost/' \
    "$HARNESS_DIR/hsm-test/config/etc/coordinatool-phobos.conf" \
    > /etc/phobos.conf
sed 's/^host .*/host localhost/' \
    "$HARNESS_DIR/hsm-test/config/etc/coordinatool.conf" \
    > /etc/coordinatool.conf
cp "$HARNESS_DIR/hsm-test/config/etc/security/limits.conf" \
   /etc/security/limits.conf

ld_preload='Environment=LD_PRELOAD="/usr/lib64/libcoordinatool_client.so"'
sed -i "/^EnvironmentFile.*lhsmtool_phobos.%i/a$ld_preload" \
    /usr/lib/systemd/system/lhsmtool_phobos@.service

# Align the copytool's fuid xattr name with the coordinatool's
# (trusted.blob). The file carrying this setting moved between
# lhsmtool_phobos package versions, so patch whichever one the package
# ships and continue if it ships none.
for f in /usr/lib/systemd/system/lhsmtool_phobos.sysconfig \
         /etc/sysconfig/lhsmtool_phobos /etc/sysconfig/lhsmtool_phobos.*; do
    if [[ -f "$f" ]]; then
        sed -i 's/trusted\.hsm_fuid/trusted\.blob/' "$f"
    fi
done
systemctl daemon-reload

systemctl start redis

## Single-node lustre filesystem with HSM enabled
/usr/lib64/lustre/tests/llmount.sh
lctl set_param mdt.*.hsm_control=enabled
lctl set_param mdt.*.hsm.max_requests=3000
lctl set_param mdt.*.hsm.loop_period=1

## Acceptance tests
source "$HARNESS_DIR/hsm-test/modules/utils.bash"
source "$HARNESS_DIR/hsm-test/modules/lustre/utils.bash"
source "$HARNESS_DIR/hsm-test/modules/test-framework.bash"

# do_node() in test-framework.bash runs its command over ssh on the given
# node; every node is this machine here, so execute it in place instead.
do_node()
{
    shift
    eval "${@@Q}"
}

source "$HARNESS_DIR/hsm-test/modules/tests/acceptance_phobos.sh"

set +e
run_tests
rc=$?
set -e

exit $rc
