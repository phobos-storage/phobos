#!/bin/bash -xe
#
# Test the phobos RPMs built by the RPM Build job and downloaded as
# artifacts:
#  - check the C API of the phobos-devel package (ci/check_c_api.sh)
#  - run the prod acceptance test (tests/prod/acceptance.sh) on the
#    installed phobos: daemons started through systemd, tapes and drives
#    provided by the quadstor VTL
#
#  - must run as root

# Tape library: setup the quadstor VTL when no changer is present
if [ "$WITH_QUADSTORVTL" = "true" ] &&
   [ $(test ! -L /dev/changer && echo "nop") ]; then
    sh ci/setup_quadstor.sh
fi

# PostgreSQL hosting the phobos database
mkdir -p /var/run/postgresql
chown -R postgres: /var/run/postgresql
if [ ! -f /var/lib/pgsql/data/PG_VERSION ]; then
    /usr/bin/postgresql-setup --initdb
fi
cp ./gitlab-ci/pg_hba.conf /var/lib/pgsql/data/pg_hba.conf
systemctl restart postgresql

# Check the C API of the phobos-devel package (this installs and removes
# the phobos and phobos-devel RPMs itself)
sh ci/check_c_api.sh

# Install the phobos RPM for the acceptance test
dnf --cacheonly -y install rpms/RPMS/x86_64/phobos-[1-9]*

# Setup the phobos database user and database; the acceptance test creates
# the tables itself
sudo -u postgres phobos_db setup_db -p phobos

# Test tapes and drives for the acceptance test, from the VTL
. tests/tape_drive.sh
lto5_tapes=$(get_tapes L5 2 | nodeset -e)
lto6_tapes=$(get_tapes L6 2 | nodeset -e)
lto5_drives=$(get_lto_drives 5 4)
lto6_drives=$(get_lto_drives 6 4)
export TEST_TAPES="( [\"L5\"]=\"$lto5_tapes\" [\"L6\"]=\"$lto6_tapes\" )"
export TEST_DRIVES="( [\"5\"]=\"$lto5_drives\" [\"6\"]=\"$lto6_drives\" )"

# Prod acceptance test on the installed phobos
bash tests/prod/acceptance.sh
