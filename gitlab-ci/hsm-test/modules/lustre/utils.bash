function is_mgs()
{
    [[ ! -z "$1" && $1 =~ ^mgs$ ]]
}

function is_mdt()
{
    [[ ! -z "$1" && $1 =~ ^mdt[0-9]+$ ]]
}

function is_ost()
{
    [[ ! -z "$1" && $1 =~ ^ost[0-9]+$ ]]
}

function name2facet()
{
    if is_mdt $1; then
        echo mds$(( ${1#mdt} + 1))
    elif is_ost $1; then
        echo ost$(( ${1#ost} + 1))
    elif is_mgs $1; then
        echo mgs
    fi
}

function name2vdev()
{
    if is_mdt $1; then
        echo mdt$(( ${1#mdt} + 1))
    elif is_ost $1; then
        echo ost$(( ${1#ost} + 1))
    elif is_mgs $1; then
        echo mgs
    fi
}

function name2service()
{
    if is_mdt $1; then
        echo mds
    elif is_ost $1; then
        echo oss
    elif is_mgs $1; then
        echo mgs
    fi
}

function all_servers()
{
    for key in ${!SERVERS[@]}
    do
        eval "local -A value=${SERVERS[$key]}"
        printf "%s " ${value[host]}
    done | nodeset -f | nodeset -e # remove duplicates
}

function all_clients()
{
    nodeset -e $CLIENTS
}

function all_vms()
{
    { all_servers; nodeset -e $CLIENTS; echo ${EXTRA_VMS[@]}; } |
        nodeset -f | nodeset -e
}

function all_mdts()
{
    for server in ${!SERVERS[@]}; do
        if is_mdt "$server"; then
            echo "$server"
        fi
    done
}

function mgs()
{
    local -A params=${SERVERS[mgs]}

    echo ${params[host]}
}

function all_mdt_nodes()
{
    for server in ${!SERVERS[@]}; do
        if is_mdt "$server"; then
            eval "local -A params=${SERVERS[$server]}"
            echo ${params[host]}
        fi
    done
}

function all_osts()
{
    for server in ${!SERVERS[@]}; do
        if is_ost "$server"; then
            echo "$server"
        fi
    done
}

function all_ost_nodes()
{
    for server in ${!SERVERS[@]}; do
        if is_ost "$server"; then
            eval "local -A params=${SERVERS[$server]}"
            echo ${params[host]}
        fi
    done
}

function umount_list()
{
    # Unmount mdt0 last
    echo $(all_osts | xargs) $(all_mdts | grep -v mdt0 | xargs) mdt0
}

function mount_list()
{
    echo mdt0 $(all_mdts | grep -v mdt0 | xargs) $(all_osts | xargs)
}
