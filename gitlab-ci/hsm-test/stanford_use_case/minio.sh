# Emulated MinIO footprint of the deployment, without MinIO: the
# objects live in a per-(project, node) bucket directory, one xl.meta
# file per object instance plus one part.N per multipart part, each
# archived as a separate Phobos object. This script holds the pool
# naming shared by the object tags, the HSM request hints and the tape
# tags, and the tree builders that create the files and their manifest
# entries. Sourced by setup.sh.

# Echo the comma-separated tags of one pool: the risk level, the
# project and the node. The same tags go on the pool's tapes and on
# its archived objects, which is how phobos keeps them together.
# Args: $1 project, $2 node; stdout: the pool tags
function pool_tags()
{
    echo "$STANFORD_RISK,p-$1,$2"
}

# Echo the phobos grouping name of one pool, where its objects are
# serialized by fifo_max_write_per_grouping.
# Args: $1 project, $2 node; stdout: the grouping name
function pool_grouping()
{
    echo "${STANFORD_RISK}_p-${1}_${2}"
}

# Echo the HSM request data, the "hints", of one pool: its tags and
# its grouping, as the copytool and the coordinatool routing expect
# them.
# Args: $1 project, $2 node; stdout: the hints string
function pool_hints()
{
    echo "tag=$STANFORD_RISK,tag=p-$1,tag=$2," \
         "grouping=$(pool_grouping "$1" "$2")"
}

# Echo the tags of every pool, one per line: the universe of tape tags
# the placement check accepts.
# Args: none; stdout: one tags string per pool
function all_pool_tags()
{
    local project
    for project in "${STANFORD_POOLS_PROJECTS[@]}"; do
        local node
        for node in "${STANFORD_NODES[@]}"; do
            pool_tags "$project" "$node"
        done
    done
}

# Echo the pools as "project:node", one per line, in tape-allocation
# order: the fallback pool is served first so that it keeps a spare
# same-tag tape even on a small VTL.
# Args: none; stdout: one "project:node" per pool
function pool_order()
{
    local fallback=$STANFORD_FALLBACK_POOL

    echo "$fallback"
    local project
    for project in "${STANFORD_POOLS_PROJECTS[@]}"; do
        local node
        for node in "${STANFORD_NODES[@]}"; do
            if [[ "$project:$node" != "$fallback" ]]; then
                echo "$project:$node"
            fi
        done
    done
}

# Create the bucket directory of one pool on its own MDT, as the
# production tree is spread over its MDTs, and echo its path.
# Args: $1 project, $2 node; stdout: the directory path
function make_base()
{
    local project=$1 node=$2
    local base="stanford/$STANFORD_RISK/projects/$project" \
               "/minio/$node/disk0/bucket0"

    mkdir -p "$(dirname "$base")"
    # MDSCOUNT is exported by the lustre setup of the flow script
    local mdt_count=${MDSCOUNT:-1}
    if (( mdt_count > 1 )); then
        local idx=-1
        local i
        for i in "${!STANFORD_NODES[@]}"; do
            if [[ "${STANFORD_NODES[i]}" == "$node" ]]; then
                idx=$i
            fi
        done
        lfs mkdir -i $(( idx % mdt_count )) "$base"
    else
        mkdir -p "$base"
    fi
    echo "$base"
}

# Append one manifest entry: the file path, its archive id, its
# request hints and its md5, tab-separated. The request helpers replay
# the archive id and the hints, and the restore check compares the
# content against the md5.
# Args: $1 manifest, $2 file path, $3 archive id, $4 hints
function manifest_add()
{
    local md5=$(md5sum "$2" | cut -d' ' -f1)

    printf '%s\t%s\t%s\t%s\n' "$2" "$3" "$4" "$md5" >> "$1"
}

# Create one MinIO object instance: the xl.meta file plus one part.N
# per part under the upload's uuid, and add each file to the manifest.
# A part size range of zero means the object is small and inline in
# xl.meta.
# Args: $1 base directory, $2 instance name, $3 min part MB,
#       $4 max part MB, $5 manifest, $6 archive id, $7 hints
function add_instance()
{
    local base=$1 name=$2 pmin=$3 pmax=$4 manifest=$5 aid=$6 hints=$7
    local od="$base/$name"

    local uuid=$(uuidgen)
    mkdir -p "$od/$uuid"

    head -c $((1024 + RANDOM % 15360)) /dev/urandom > "$od/xl.meta"
    manifest_add "$manifest" "$od/xl.meta" "$aid" "$hints"

    if (( pmin > 0 )); then
        local nparts=$((1 + RANDOM % 4))
        local p
        for p in $(seq 1 "$nparts"); do
            local mb=$((pmin + RANDOM % (pmax - pmin + 1)))
            head -c $((mb * 1024 * 1024)) /dev/urandom > "$od/$uuid/part.$p"
            manifest_add "$manifest" "$od/$uuid/part.$p" "$aid" "$hints"
        done
    fi
}

# Create the emulated tree of one project: its objects on every node,
# optionally followed by a "busy by count" burst of small inline
# objects on one node, crossing the mover's archive-queue depth.
# Args: $1 project, $2 objects per node, $3 manifest,
#       $4 node of the small-object burst (optional),
#       $5 count of small objects (optional)
function minio_tree()
{
    local project=$1 nobj=$2 manifest=$3 small_node=${4:-} small_count=${5:-0}
    local aid=${STANFORD_ARCHIVE_ID[$project]}

    local i
    for i in "${!STANFORD_NODES[@]}"; do
        local node=${STANFORD_NODES[i]}
        local base=$(make_base "$project" "$node")
        local hints=$(pool_hints "$project" "$node")
        local idx
        for (( idx = 1; idx <= nobj; idx++ )); do
            add_instance "$base" "obj$idx" \
                "$STANFORD_PART_MIN_MB" "$STANFORD_PART_MAX_MB" \
                "$manifest" "$aid" "$hints"
        done
        if [[ "$node" == "$small_node" ]]; then
            for (( idx = 1; idx <= small_count; idx++ )); do
                add_instance "$base" "small$idx" 0 0 \
                    "$manifest" "$aid" "$hints"
            done
        fi
    done
}

# Create the tree of one pool only, with fixed-size parts: the shape
# the read-only fallback scenario needs to steer how much data lands
# on the active tape.
# Args: $1 project, $2 node, $3 objects, $4 part MB, $5 manifest
function node_tree()
{
    local project=$1 node=$2 nobj=$3 pmb=$4 manifest=$5
    local aid=${STANFORD_ARCHIVE_ID[$project]}

    local base=$(make_base "$project" "$node")
    local hints=$(pool_hints "$project" "$node")
    local idx
    for (( idx = 1; idx <= nobj; idx++ )); do
        add_instance "$base" "obj$idx" "$pmb" "$pmb" \
            "$manifest" "$aid" "$hints"
    done
}
