# Coordinatool side of the stack. The coordinatool routes the HSM
# requests to the movers per the archive_on_hosts hints of
# coordinatool.conf (tag=n<node> -> mover); redis is its request
# backend, started here so that the suite is self-contained. Sourced
# by setup.sh and teardown.sh.

# Start redis and the coordinatool service of the mounted filesystem.
# Args: none
function start_coordinatool()
{
    systemctl start redis
    systemctl start coordinatool-phobos@mnt-lustre
}

# Stop the coordinatool service, best effort, for teardown.
# Args: none
function stop_coordinatool()
{
    systemctl stop coordinatool-phobos@mnt-lustre || true
}
