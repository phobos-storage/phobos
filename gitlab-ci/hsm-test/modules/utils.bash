function error()
{
    echo "$@"
    exit 1
}

function debug()
{
    if $VERBOSE; then
        >&2 echo "$@"
    fi
}

function is_number()
{
    [[ $1 =~ ^[0-9]+$ ]]
}

function is_vm_name()
{
    [[ ! -z "$1" && $1 =~ ^vm[0-9]+$ ]]
}

function print_secs()
{
    local h=$((${1}/3600))
    local m=$(((${1}%3600)/60))
    local s=$((${1}%60))

    printf "%02d:%02d:%02d\n" $h $m $s
}

function fn_exists()
{
    LC_ALL=C type -t $1 | grep -q 'function'
}
