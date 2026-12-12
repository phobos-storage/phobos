#!/bin/bash -xe
#
# Single-machine run of the production use-case suite, without pcocc.
# This is the "stanford" flow of phobos-hsm-local.sh: a tape-only
# phobos behind the lustre HSM stack, four tag-routed copytools behind
# the coordinatool, the scenarios of hsm-test/stanford_use_case/:
#
#  - lustre, the coordinatool, the copytool and redis are installed with dnf
#  - phobos is built and installed from an already-available repository
#  - WITH_QUADSTORVTL=true sets up the quadstor VTL when /dev/changer is
#    missing (this flow is tape-only)
#  - must run as root
#
# Usage: phobos-hsm-stanford.sh [phobos_repository]
#    (default: current directory)

HARNESS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
PHOBOS_DIR="${1:-$PWD}"

VERBOSE=${VERBOSE:-false}

STK_CONFIG=hsm-test/stanford_use_case/hsm_stanford.stk
PHOBOS_CONF=hsm-test/stanford_use_case/phobos.conf
COORDINATOOL_CONF=hsm-test/stanford_use_case/coordinatool.conf
TEST_SUITE=hsm-test/stanford_use_case/test.sh

if ! grep -q phobos "$PHOBOS_DIR/README.md"; then
    echo "error: '$PHOBOS_DIR' does not look like a phobos repository" >&2
    exit 1
fi

# Filesystem under test and role variables; the node names (vm0) are
# ignored, every component runs on the local machine.
source "$HARNESS_DIR/$STK_CONFIG"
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

## Tape library: this flow is tape-only, so provide a changer through
## the quadstor VTL when none is present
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
    "$HARNESS_DIR/$PHOBOS_CONF" > /etc/phobos.conf
sed 's/^host .*/host localhost/' \
    "$HARNESS_DIR/$COORDINATOOL_CONF" > /etc/coordinatool.conf
cp "$HARNESS_DIR/hsm-test/config/etc/security/limits.conf" \
   /etc/security/limits.conf

ld_preload='Environment=LD_PRELOAD="/usr/lib64/libcoordinatool_client.so"'
sed -i "/^EnvironmentFile.*lhsmtool_phobos.%i/a$ld_preload" \
    /usr/lib/systemd/system/lhsmtool_phobos@.service

# no fuid xattr rewrite here: this flow keeps the production name
# (trusted.hsm_fuid) on both the copytool and the coordinatool
systemctl daemon-reload

## Single-node lustre filesystem with HSM enabled, production-shaped:
## 4 MDTs (one HSM coordinator each) over 4 OSTs. MDSCOUNT and OSTCOUNT
## are exported: llmount.sh reads them and the suite's tree builder
## spreads the pools over the MDTs.
export MDSCOUNT=${STANFORD_MDSCOUNT:-4}
export OSTCOUNT=${STANFORD_OSTCOUNT:-4}
/usr/lib64/lustre/tests/llmount.sh
lctl set_param mdt.*.hsm_control=enabled
lctl set_param mdt.*.hsm.max_requests=3000
lctl set_param mdt.*.hsm.loop_period=1
# tape requests run for minutes; the default coordinator timeout
# drops still-active requests
lctl set_param mdt.*.hsm.active_request_timeout=86400

## Use-case suite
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

source "$HARNESS_DIR/$TEST_SUITE"

set +e
run_tests
rc=$?
set -e

# Collect the stack logs while it is still up: the suite teardown,
# hooked on exit by test.sh, stops the daemons afterwards.
STANFORD_DIR=${STANFORD_DIR:-/tmp/stanford-suite}
mkdir -p "$STANFORD_DIR"
journalctl -u phobosd --no-pager > "$STANFORD_DIR/phobosd.journal" \
    2>/dev/null || true
journalctl -u coordinatool-phobos@mnt-lustre --no-pager \
    > "$STANFORD_DIR/coordinatool.journal" 2>/dev/null || true
cp -r "$STANFORD_DIR" stanford-logs 2>/dev/null || true

exit $rc
