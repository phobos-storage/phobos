/* -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
 * vim:expandtab:shiftwidth=4:tabstop=4:
 */
/*
 *  All rights reserved (c) 2014-2025 CEA/DAM.
 *
 *  This file is part of Phobos.
 *
 *  Phobos is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU Lesser General Public License as published by
 *  the Free Software Foundation, either version 2.1 of the License, or
 *  (at your option) any later version.
 *
 *  Phobos is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public License
 *  along with Phobos. If not, see <http://www.gnu.org/licenses/>.
 */
/**
 * \brief  LRS Grouped Write I/O Scheduler: group write request per tag and/or groupings.
 */
#include "lrs_sched.h"
#include "lrs_utils.h"
#include "io_sched.h"
#include "pho_cfg.h"
#include "pho_common.h"
#include "pho_types.h"
#include "schedulers.h"

/* Data structure hierarchy:
 *
 * - gw_scheduler owns a list of gw_iostream and an index of (tagset, lytparams)
 *   to gw_reqset
 * - gw_reqset owns a list of gw_reqbatch: one list per grouping with the same
 *   tagset and lytparams
 * - gw_reqbatch owns a list of gw_request which share the same grouping, tagset
 *   and lytparams
 * - a single gw_reqbatch generates at least one gw_iostream
 *   - requests are associated to devices through gw_iostream
 *
 * Principle of the algorithm:
 */

struct gw_iostream;
struct gw_reqset;

struct gw_request {
    struct req_container *gr_reqc;
    struct gw_iostream   *gr_iostream;
    /** epoch of scheduler when the request was removed */
    size_t                gr_rm_epoch;
};

struct gw_reqbatch {
    /** List of struct gw_request. All the requests of this list share the same
     * tagset, grouping and layout parameters.
     */
    GQueue *rb_requests;

    /** Sum of the sizes of all the requests in \p rb_requests. */
    size_t rb_size;

    /** Reference to the reqset this batch is from */
    struct gw_reqset *rb_reqset;

    /** Name of the grouping in the requests. Can be NULL. */
    char *rb_grouping;

    /** List of struct gw_iostream. I/O streams currently running for this
     * batch.
     */
    GList *rb_iostreams;
};

struct gw_iostream {
    /** Reference to the batch from which this I/O stream is from */
    struct gw_reqbatch *ios_batch;
    /** List of devices used for this I/O stream */
    struct lrs_dev    **ios_devices;
    /** Next scheduled request */
    struct gw_request  *ios_scheduled;
};

/* \p n_media, \p layout_type and \p tagset are used for the key in the hash
 * function of gws_reqsets
 */
struct gw_reqset {
    /** Type of layout. Currently not used but can be useful to differentiate
     * between RAID1 repl_count=3 and RAID4 for instance.
     */
    ssize_t gr_layout_type;
    /** Number of media per request in this reqset */
    ssize_t gr_n_media;
    /** comma seperated list of tags */
    char  *gr_tagset;

    /** key: grouping, value: gw_reqbatch
     * Index of grouping to gw_reqbatch batches of requests. Each batch has a
     * different grouping here. All requests of the same batch share the same
     * grouping.
     */
    GHashTable *gr_batches;
};

struct gw_config {
    /**
     * Maximum number of concurrent I/O requests that can be scheduled in
     * parallel for a single grouping.
     */
    size_t max_io_per_grouping;

    /**
     * Minimum amount of data that needs to be waiting for I/O before we
     * consider creating a new I/O stream for a batch.
     */
    size_t min_size_before_split;

    /**
     * Maximum size in bytes that can be written for a single I/O stream on a
     * tape before we consider swaping for a new I/O stream of the same reqset.
     */
    size_t max_size_before_swap;

    /**
     * Whether removes are delayed. Not delaying removes is only useful for
     * unit tests. It cannot therefore be set through config or env.
     */
    bool delayed_remove;
};

struct gw_scheduler {
    /**
     * key: (tagset, layout params), value: struct gw_reqset
     */
    GHashTable       *gws_reqsets;

    /**
     * List of currently running I/O streams.
     */
    GList            *gws_io_streams;

    /** see struct gw_config */
    struct gw_config gws_config;

    /** Requests removed after a successful scheduling */
    GList           *gws_delayed_remove;
};


void gw_delayed_remove_set(struct io_scheduler *io_sched, bool value)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    gwsched->gws_config.delayed_remove = value;
}

static struct gw_request *gw_request_new(struct req_container *reqc)
{
    struct gw_request *req = xmalloc(sizeof(*req));

    req->gr_reqc = reqc;
    req->gr_iostream = NULL;

    /* This is just to prevent uninitialized values but in practice req is
     * put in the gws_delayed_remove list after epoch is set. This value is
     * never read before the actual initialization in practice.
     */
    req->gr_rm_epoch = SIZE_MAX;

    return req;
}

static void gw_request_free(struct gw_request *req)
{
    free(req);
}

static gint glib_strcmp(gconstpointer a, gconstpointer b)
{
    return strcmp((const char *)a, (const char *)b);
}

static GList *sorted_tags(char **tags, size_t n_tags)
{
    GList *res = NULL;
    size_t i;

    for (i = 0; i < n_tags; i++)
        res = g_list_append(res, tags[i]);

    return g_list_sort(res, glib_strcmp);
}

static char *tag2csv(pho_req_write_t *walloc)
{
    GList *tags = NULL;
    char *tag_list;
    size_t len = 0;
    char *iter;

    assert(walloc->n_media > 0);

    /* sort tags so that tags "foo,bar" and "bar,foo" are the same */
    tags = sorted_tags(walloc->media[0]->tags,
                       walloc->media[0]->n_tags);

    glist_foreach(tag, tags)
        len += strlen(tag->data) + 1; // + 1 for the ','

    if (g_list_length(tags) > 0)
        len--; // remove last +1 for ','

    tag_list = xmalloc(len + 1);
    iter = tag_list;

    glist_foreach(tag, tags) {
        size_t len = strlen(tag->data);

        memcpy(iter, tag->data, len);
        iter += len;
        *iter++ = ',';
    }
    if (g_list_length(tags) > 0)
        iter--; // move iter back to overwrite last ','
    *iter = '\0';

    pho_debug("build tag_list '%s' for '%p'", tag_list, walloc);

    g_list_free(tags);
    return tag_list;
}

static struct gw_reqset *gw_reqset_new(struct gw_scheduler *gwsched,
                                       struct gw_request *req)
{
    struct gw_reqset *reqset = xmalloc(sizeof(*reqset));
    bool inserted;

    reqset->gr_batches = g_hash_table_new(pho_glib_nullable_str_hash,
                                          pho_glib_nullable_str_equal);
    reqset->gr_layout_type = 0;
    reqset->gr_n_media = req->gr_reqc->req->walloc->n_media;
    reqset->gr_tagset = tag2csv(req->gr_reqc->req->walloc);

    inserted = g_hash_table_insert(gwsched->gws_reqsets, reqset, reqset);
    assert(inserted);

    return reqset;
}

static void gw_reqset_free(struct gw_reqset *reqset)
{
    assert(g_hash_table_size(reqset->gr_batches) == 0);

    g_hash_table_destroy(reqset->gr_batches);
    free(reqset->gr_tagset);
    free(reqset);
}

static void gw_reqset_remove(struct gw_scheduler *gwsched,
                             struct gw_reqset *reqset)
{
    g_hash_table_remove(gwsched->gws_reqsets, reqset);
    gw_reqset_free(reqset);
}

static struct gw_reqset *gw_reqset_find(struct gw_scheduler *gwsched,
                                        struct gw_request *req)
{
    struct gw_reqset tmp = {
        .gr_tagset      = tag2csv(req->gr_reqc->req->walloc),
        .gr_layout_type = 0,
        .gr_n_media     = req->gr_reqc->req->walloc->n_media,
    };
    struct gw_reqset *reqset;

    reqset = g_hash_table_lookup(gwsched->gws_reqsets, &tmp);
    free(tmp.gr_tagset);

    return reqset;
}

static struct gw_reqbatch *gw_reqbatch_new(struct gw_reqset *reqset,
                                           struct gw_request *req)
{
    struct gw_reqbatch *batch = xmalloc(sizeof(*batch));
    bool inserted;

    batch->rb_grouping = xstrdup_safe(req->gr_reqc->req->walloc->grouping);
    batch->rb_reqset = reqset;
    batch->rb_requests = g_queue_new();
    batch->rb_size = 0;
    batch->rb_iostreams = NULL;

    inserted = g_hash_table_insert(reqset->gr_batches, batch->rb_grouping,
                                   batch);
    assert(inserted);
    return batch;
}

/* It is assumed that the batch has been removed from the reqset when this
 * is called.
 */
static void gw_reqbatch_free(struct gw_reqbatch *batch)
{
    g_list_free(batch->rb_iostreams);
    g_queue_free(batch->rb_requests);
    free(batch->rb_grouping);
    free(batch);
}

static void gw_reqbatch_remove(struct gw_scheduler *gwsched,
                               struct gw_reqbatch *batch)
{
    g_hash_table_remove(batch->rb_reqset->gr_batches, batch->rb_grouping);
    if (g_hash_table_size(batch->rb_reqset->gr_batches) == 0)
        gw_reqset_remove(gwsched, batch->rb_reqset);

    gw_reqbatch_free(batch);
}

static void gw_reqbatch_push(struct gw_reqbatch *batch,
                             struct gw_request *req)
{
    /* Insert at the begining to avoid traversing the list to insert elements */
    g_queue_push_tail(batch->rb_requests, req);

    /* Assume the size is the same for all media.
     * We don't care about the total size of the request. We only care about how
     * much is written per media.
     */
    batch->rb_size += req->gr_reqc->req->walloc->media[0]->size;
}

/* Requests are removed from rb_requests and put to ios_scheduled by
 * peek_request but the size is not modified. On requeue, we only need to put
 * the request back in the list. No need to update the size (cf.
 * gw_iostream_schedule_next).
 */
static void gw_reqbatch_requeue(struct gw_reqbatch *batch,
                                struct gw_request *req)
{
    g_queue_push_head(batch->rb_requests, req);
    req->gr_iostream = NULL;
}

static struct gw_reqbatch *gw_reqbatch_find(struct gw_reqset *reqset,
                                            struct gw_request *req)
{
    return g_hash_table_lookup(reqset->gr_batches,
                               req->gr_reqc->req->walloc->grouping);
}

static struct gw_iostream *gw_iostream_new(struct gw_reqbatch *batch)
{
    struct gw_iostream *iostream = xmalloc(sizeof(*iostream));

    iostream->ios_devices = xcalloc(batch->rb_reqset->gr_n_media,
                                    sizeof(*iostream->ios_devices));
    iostream->ios_scheduled = NULL;
    iostream->ios_batch = batch;
    batch->rb_iostreams = g_list_prepend(batch->rb_iostreams, iostream);

    return iostream;
}

static void gw_iostream_free(struct gw_iostream *iostream)
{
    // This is O(N) but we should not have too many iostreams in parallel per
    // batch.
    iostream->ios_batch->rb_iostreams = g_list_remove(
        iostream->ios_batch->rb_iostreams,
        iostream
    );
    assert(!iostream->ios_scheduled);
    free(iostream->ios_devices);
    free(iostream);
}

static struct gw_request *gw_iostream_next_req(struct gw_iostream *iostream)
{
    GList *next = g_queue_peek_head(iostream->ios_batch->rb_requests);

    return next ? next->data : NULL;
}

static bool gw_reqbatch_has_any_scheduled_req(struct gw_reqbatch *batch)
{
    glist_foreach(iter, batch->rb_iostreams) {
        struct gw_iostream *iostream = iter->data;

        if (iostream->ios_scheduled)
            return true;
    }

    return false;
}

/* It is important to take already scheduled requests into consideration when
 * wondering whether a batch is finished. A batch and its iostreams are free'd
 * as soon as the batch is empty.
 */
static bool gw_iostream_has_pending_reqs(struct gw_iostream *iostream)
{
    return (g_queue_get_length(iostream->ios_batch->rb_requests) > 0) ||
        gw_reqbatch_has_any_scheduled_req(iostream->ios_batch);
}

/* Remove the request from the batch's list of requests (rb_requests).
 * Since one batch can share multiple iostreams and we can schedule requests
 * in parallel between iostreams in a single call to peek_requests, we need to
 * remove them as soon as they are scheduled. Otherwise, all the iostreams will
 * try to schedule the same request. The scheduled request is therefore kept
 * in the I/O stream where it is scheduled.
 *
 * Since multiple iostreams are scheduled on a single call to peek_request, any
 * iostream can already have a scheduled request when peek_request is called.
 */
static struct gw_request *gw_iostream_schedule_next(
    struct gw_iostream *iostream)
{
    GQueue *requests = iostream->ios_batch->rb_requests;
    struct gw_request *next = g_queue_pop_head(requests);

    if (!next)
        return NULL;

    iostream->ios_scheduled = next;
    iostream->ios_scheduled->gr_iostream = iostream;

    return iostream->ios_scheduled;
}

static guint glib_reqset_hash(gconstpointer v)
{
    const struct gw_reqset *reqset = v;

    return g_str_hash(reqset->gr_tagset) ^
        g_int64_hash(&reqset->gr_n_media) ^
        g_int64_hash(&reqset->gr_layout_type);
}

static gboolean glib_reqset_equal(gconstpointer _lhs, gconstpointer _rhs)
{
    const struct gw_reqset *lhs = _lhs;
    const struct gw_reqset *rhs = _rhs;

    return (lhs->gr_layout_type == rhs->gr_layout_type) &&
        (lhs->gr_n_media == rhs->gr_n_media) &&
        !strcmp(lhs->gr_tagset, rhs->gr_tagset);
}

static int gw_init(struct io_scheduler *io_sched)
{
    struct gw_scheduler *gwsched;

    gwsched = xcalloc(1, sizeof(*gwsched));

    gwsched->gws_reqsets = g_hash_table_new(glib_reqset_hash,
                                            glib_reqset_equal);
    gwsched->gws_config.max_io_per_grouping = 1;
    gwsched->gws_config.delayed_remove = true;
    gwsched->gws_config.max_size_before_swap = 10ull * 1024 * 1024 * 1024;
    gwsched->gws_config.min_size_before_split = 10ull * 1024 * 1024 * 1024;

    io_sched->private_data = gwsched;
    return 0;
}

static void gw_sched_manage_removed_reqs(struct gw_scheduler *gwsched,
                                         size_t epoch);
static void gw_sched_manage_empty_iostreams(struct gw_scheduler *gwsched);

static void gw_fini(struct io_scheduler *io_sched)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    gw_sched_manage_removed_reqs(gwsched, SIZE_MAX);
    // FIXME iostreams should be removed with requests not at the end here.
    gw_sched_manage_empty_iostreams(gwsched);
    assert(g_list_length(gwsched->gws_io_streams) == 0);
    assert(g_list_length(gwsched->gws_delayed_remove) == 0);

    g_list_free(gwsched->gws_io_streams);
    g_hash_table_destroy(gwsched->gws_reqsets);
    free(gwsched);
    io_sched->private_data = NULL;
}

static int gw_push_request(struct io_scheduler *io_sched,
                           struct req_container *reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_reqbatch *batch;
    struct gw_reqset *reqset;
    struct gw_request *req;

    assert(pho_request_is_write(reqc->req));

    req = gw_request_new(reqc);
    reqset = gw_reqset_find(gwsched, req);
    if (!reqset)
        reqset = gw_reqset_new(gwsched, req);

    assert(reqset);
    batch = gw_reqbatch_find(reqset, req);
    if (!batch)
        batch = gw_reqbatch_new(reqset, req);

    assert(batch);
    gw_reqbatch_push(batch, req);

    return 0;
}

static struct gw_iostream *gw_find_iostream_by_reqc(GList *iostreams,
                                                    struct req_container *reqc)
{
    struct gw_iostream *iostream = NULL;

    glist_foreach(iter, iostreams) {
        iostream = iter->data;
        if (!iostream->ios_scheduled)
            continue;

        if (iostream->ios_scheduled->gr_reqc == reqc)
            break;

        iostream = NULL;
    }

    if (iostream)
        assert(iostream->ios_scheduled->gr_iostream == iostream);

    return iostream;
}

static int gw_remove_req_from_batch(struct gw_scheduler *gwsched,
                                    struct req_container *reqc)
{
    struct gw_request *tmp = gw_request_new(reqc);
    struct gw_reqbatch *batch;
    struct gw_reqset *reqset;
    struct gw_request *req;
    int rc = -ENOENT;

    reqset = gw_reqset_find(gwsched, tmp);
    if (!reqset)
        goto not_found;

    batch = gw_reqbatch_find(reqset, tmp);
    if (!batch)
        goto not_found;

    req = g_queue_peek_head(batch->rb_requests);
    if (!req)
        goto not_found;

    rc = -EINVAL;
    if (req->gr_reqc != reqc)
        goto not_found;

    req = g_queue_pop_head(batch->rb_requests);
    gw_request_free(req);
    rc = 0;

not_found:
    gw_request_free(tmp);

    return rc;
}

static int gw_remove_request(struct io_scheduler *io_sched,
                             struct req_container *reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_iostream *iostream;

    iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams, reqc);
    if (!iostream) {
        /* The request was never actually scheduled (never returned by
         * peek_request). This probably happens only in unit tests.
         */
        return gw_remove_req_from_batch(gwsched, reqc);
    }

    iostream->ios_batch->rb_size -=
        iostream->ios_scheduled->gr_reqc->req->walloc->media[0]->size;

    if (!gwsched->gws_config.delayed_remove) {
        gw_request_free(iostream->ios_scheduled);
        iostream->ios_scheduled = NULL;
        return 0;
    }

    iostream->ios_scheduled->gr_rm_epoch = io_sched->io_sched_hdl->epoch;
    gwsched->gws_delayed_remove = g_list_prepend(
        gwsched->gws_delayed_remove,
        iostream->ios_scheduled
    );
    iostream->ios_scheduled = NULL;
    return 0;
}

static int gw_requeue(struct io_scheduler *io_sched,
                      struct req_container *reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_iostream *iostream;

    iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams, reqc);
    if (!iostream)
        LOG_RETURN(-EINVAL, "cannot find I/O stream associated with request %p",
                   reqc);

    gw_reqbatch_requeue(iostream->ios_batch, iostream->ios_scheduled);
    iostream->ios_scheduled = NULL;

    return 0;
}

static int gw_get_device_medium_pair(struct io_scheduler *io_sched,
                                     struct req_container *reqc,
                                     struct lrs_dev **dev,
                                     size_t *index)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_iostream *iostream;

    *dev = NULL;
    iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams, reqc);
    if (!iostream) {
        pho_error(-EINVAL, "cannot find I/O stream associated with request %p",
                  reqc);
        return -EINVAL;
    }

    if (reqc->params.rwalloc.respc->devices[*index]) {
        pho_debug("grouped_write scheduler does not support retries, "
                  "reschedule this request instead.");
        return -EAGAIN;
    }

    if (!iostream->ios_devices[*index]) {
        pho_debug("missing device in I/O stream %p at index %lu. "
                  "Rescheduling request.",
                  iostream, *index);
        return -EAGAIN;
    }

    *dev = iostream->ios_devices[*index];

    return 0;
}

static int gw_retry(struct io_scheduler *io_sched,
                    struct sub_request *sreq,
                    struct lrs_dev **dev)
{
    *dev = NULL;
    // TODO
    // - remove device from iostream
    // - how to detect io_streams which cannot be scheduled anymore due to
    //   insufficient number of devices?

    return -ENOTSUP;
}

static void gw_sched_manage_removed_reqs(struct gw_scheduler *gwsched,
                                         size_t epoch)
{
    GList *delayed_rm = gwsched->gws_delayed_remove;

    glist_foreach_safe(iter, delayed_rm) {
        struct gw_request *req = iter->data;

        /* This does not support wrap around but assuming we have a CPU
         * frequency of 5GHz, it would take >100 years before epoch reaches
         * SIZE_MAX assuming one loop per CPU cycle.
         */
        if (req->gr_rm_epoch >= epoch)
            continue;

        delayed_rm = g_list_delete_link(delayed_rm, iter);

        gw_request_free(req);
    }

    gwsched->gws_delayed_remove = delayed_rm;
}

static GHashTable *gw_build_dev2iostream_index(struct io_scheduler *io_sched)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    GHashTable *dev2iostream;

    dev2iostream = g_hash_table_new(g_direct_hash, g_direct_equal);

    glist_foreach(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;
        ssize_t i;

        for (i = 0; i < iostream->ios_batch->rb_reqset->gr_n_media; i++) {
            struct lrs_dev *dev = iostream->ios_devices[i];
            GList *iostreams;

            if (!dev)
                continue;

            // A device can be used for multiple I/O.
            iostreams = g_hash_table_lookup(dev2iostream, dev);

            // If iostreams is not in the table, it is NULL. NULL is considered
            // an empty GList by g_list_prepend.
            iostreams = g_list_prepend(iostreams, iostream);
            g_hash_table_insert(dev2iostream, dev, iostreams);
        }
    }

    return dev2iostream;
}

static GPtrArray *gw_build_free_device_list(struct io_scheduler *io_sched,
                                            GHashTable *dev2iostream)
{
    GPtrArray *free_devices = g_ptr_array_new();
    guint i;

    for (i = 0; i < io_sched->devices->len; i++) {
        struct lrs_dev *dev = io_sched->devices->pdata[i];
        GList *iostreams;

        iostreams = g_hash_table_lookup(dev2iostream, dev);
        if (iostreams)
            continue;

        g_ptr_array_add(free_devices, dev);
    }

    return free_devices;
}

static int gw_remove_device(struct io_scheduler *io_sched,
                            struct lrs_dev *device);

static void gw_sched_remove_unusable_devices(struct io_scheduler *io_sched)
{
    GList *todo = NULL;
    guint i;

    for (i = 0; i < io_sched->devices->len; i++) {
        struct lrs_dev *dev = io_sched->devices->pdata[i];

        if (!dev_is_failed(dev))
            continue;

        todo = g_list_prepend(todo, dev);
    }

    glist_foreach(iter, todo)
        gw_remove_device(io_sched, iter->data);

    g_list_free(todo);
}

static void gw_sched_manage_retries(struct gw_scheduler *gwsched)
{

}

static struct string_array tags_from_request(struct gw_request *req)
{
    return (struct string_array) {
        .strings = req->gr_reqc->req->walloc->media[0]->tags,
        .count = req->gr_reqc->req->walloc->media[0]->n_tags,
    };
}

static bool medium_is_ready(struct gw_scheduler *gwsched,
                            struct gw_iostream *iostream,
                            size_t index)
{
    struct media_info *medium;
    struct string_array tags;
    struct gw_request *req;
    bool compatible;

    assert(iostream->ios_devices[index]);

    medium = atomic_dev_medium_get(iostream->ios_devices[index]);
    if (!medium)
        return false;

    req = iostream->ios_scheduled ? : gw_iostream_next_req(iostream);
    /* This is called after removing the empty batches from the current streams.
     * We should never get an empty stream here.
     */
    assert(req);

    tags = tags_from_request(req);

    compatible = medium_is_write_compatible(medium, NULL, &tags,
                                            req->gr_reqc->req->walloc,
                                            false);
    lrs_medium_release(medium);
    return compatible;
}

static void gw_sched_manage_empty_iostreams(struct gw_scheduler *gwsched)
{
    GHashTable *empty_batches = g_hash_table_new(g_direct_hash, g_direct_equal);

    glist_foreach_safe(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;

        /* Since an I/O stream polls requests directly from the batch, an empty
         * I/O stream means an empty batch.
         */
        if (gw_iostream_has_pending_reqs(iostream))
            continue;

        /* An empty batch with multiple I/O streams will appear multiple times
         * in this loop. Use an hashtable for deduplication.
         */
        g_hash_table_insert(empty_batches, iostream->ios_batch,
                            iostream->ios_batch);
        gwsched->gws_io_streams = g_list_delete_link(gwsched->gws_io_streams,
                                                     iter);
        gw_iostream_free(iostream);
    }

    ghashtable_foreach(key, batch, empty_batches)
        gw_reqbatch_remove(gwsched, batch);

    g_hash_table_destroy(empty_batches);
}

static void gw_sched_remove_superfluous_iostreams(struct gw_scheduler *gwsched)
{
    GList *todo = NULL;

    glist_foreach(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;
        size_t n_iostreams;
        size_t n_reqs;

        if (!gw_iostream_has_pending_reqs(iostream))
            /* Ignore empty batches as this is handled in
             * gw_sched_manage_empty_iostreams
             */
            continue;

        n_reqs = g_queue_get_length(iostream->ios_batch->rb_requests);
        n_iostreams = g_list_length(iostream->ios_batch->rb_iostreams);

        glist_foreach(iter2, iostream->ios_batch->rb_iostreams) {
            struct gw_iostream *ios = iter2->data;

            if (n_reqs >= n_iostreams)
                break;

            /* Do not remove an I/O stream with a scheduled request */
            if (ios->ios_scheduled)
                continue;

            todo = g_list_prepend(todo, ios);
            n_iostreams--;
        }
    }

    glist_foreach(iter, todo) {
        gwsched->gws_io_streams = g_list_remove(
            gwsched->gws_io_streams,
            iter->data
        );
        gw_iostream_free(iter->data);
    }
    g_list_free(todo);
}

static void gw_sched_alloc_devices_for_iostreams(struct io_scheduler *io_sched,
                                                 GPtrArray *free_devices)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    glist_foreach(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;
        guint n_media = iostream->ios_batch->rb_reqset->gr_n_media;
        guint i;

        /* We need to know which request to schedule in order to select devices.
         * Schedule the next one if the iostream has no request yet.
         */
        if (!iostream->ios_scheduled) {
            /* Since we could schedule several requests from the same batch
             * through various I/O streams, we might end up with an empty I/O
             * batch after several iterations. The empty batches will be
             * removed on the next call to .peek_request so we only need to skip
             * them here.
             */
            if (gw_iostream_schedule_next(iostream) == NULL)
                continue;
        }

        /* we need to know which request to schedule before we can choose a
         * device.
         */
        assert(iostream->ios_scheduled);

        for (i = 0; i < n_media; i++) {
            struct lrs_dev *dev;
            int rc;

            if (iostream->ios_devices[i]) {
                if (medium_is_ready(gwsched, iostream, i))
                    continue;

                /* Put this device back in the free device list to reschedule
                 * I/O on it. The media may have been set to failed or put
                 * access removed between 2 I/O. The device is still useful so
                 * put it back on the free device list to let it be used by
                 * find_write_device.
                 */
                g_ptr_array_add(free_devices, iostream->ios_devices[i]);
                iostream->ios_devices[i] = NULL;

                // continue to find a new device for this index.
            }

            /* This may allocate a new medium */
            rc = find_write_device(io_sched, free_devices,
                                   iostream->ios_scheduled->gr_reqc,
                                   &dev, i);
            if (rc || !dev)
                /* We won't be able to schedule this I/O stream on this
                 * iteration. No need to try and schedule the other devices.
                 */
                break;

            iostream->ios_devices[i] = dev;
            g_ptr_array_remove(free_devices, dev);
        }
    }
}

/* This function does not take into consideration the order in which reqsets
 * and batches are created which means that the order in which requests arrive
 * is not reflected here. If this becomes a requirement in the futur, we need to
 * keep a seperate ordered list.
 */
static struct gw_iostream *gw_schedule_new_iostream(
    struct io_scheduler *io_sched,
    size_t n_free_devices)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_reqbatch *to_split = NULL;
    struct gw_reqbatch *best = NULL;

    ghashtable_foreach(key, value, gwsched->gws_reqsets) {
        struct gw_reqset *reqset = value;

        // XXX this does not handle cases where we can't schedule the request.
        // For instance, we may want a media with specific tags that can't be
        // loaded in the available drives. This is a difficult problem, sweep
        // it under the carpet for now...
        if (reqset->gr_n_media > n_free_devices)
            continue;

        ghashtable_foreach(key, value, reqset->gr_batches) {
            struct gw_reqbatch *batch = value;
            size_t n_iostreams;

            n_iostreams = g_list_length(batch->rb_iostreams);
            if (n_iostreams == 0) {
                /* We prefer new I/O streams over splits to favor sharing
                 * resources over various groupings for instance.
                 */
                best = batch;
                break;
            }

            if (n_iostreams >= gwsched->gws_config.max_io_per_grouping)
                continue;

            if (batch->rb_size <= gwsched->gws_config.min_size_before_split)
                continue;

            to_split = batch;
        }
        if (best)
            break;
    }
    if (!best && !to_split)
        return NULL;

    return gw_iostream_new(best ? best : to_split);
}

static void gw_schedule_new_iostreams(struct io_scheduler *io_sched,
                                      GPtrArray *free_devices)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    size_t n_free_devices = free_devices->len;
    struct gw_iostream *iostream;

    do {
        iostream = gw_schedule_new_iostream(io_sched, n_free_devices);
        if (!iostream)
            break;

        n_free_devices -= iostream->ios_batch->rb_reqset->gr_n_media;
        gwsched->gws_io_streams = g_list_prepend(gwsched->gws_io_streams,
                                                 iostream);
    } while (n_free_devices > 0);
}

static struct gw_request *gw_schedule_next_req(struct gw_scheduler *gwsched,
                                               GList *ready_iostreams)
{
    // We don't really care which iostream we pick from first. As long as some
    // iostreams are ready, peek_request will be called. Once we cannot
    // schedule more requests on a stream, it won't be in the ready_iostreams
    // list and we will go to the next one.
    GList *first = g_list_first(ready_iostreams);
    struct gw_iostream *iostream;

    if (!first)
        /* Nothing to do for now */
        return NULL;

    iostream = first->data;

    return iostream->ios_scheduled;
}

static struct gw_request *
gw_iostreams_schedule_next(struct gw_scheduler *gwsched)
{
    GList *ready_iostreams = NULL;
    struct gw_request *req;

    glist_foreach(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;
        bool stream_ready = true;
        ssize_t i;

        for (i = 0; i < iostream->ios_batch->rb_reqset->gr_n_media; i++)
            stream_ready &= (
                (iostream->ios_devices[i] != NULL) &&
                dev_is_sched_ready(iostream->ios_devices[i])
            );

        /* Some I/O stream may not be ready yet depending on pending I/O
         * and the possibility to schedule new requests right now.
         */
        if (!stream_ready)
            continue;

        if (!iostream->ios_scheduled)
            req = gw_iostream_schedule_next(iostream);

        /* At this point, we expect any iostream still in the list to have
         * requests to schedule. This is not true when ios_scheduled is set and
         * was the last request of the batch. This case is handled above so
         * here this should not be the case (ios_scheduled == NULL &&
         * rb_requests.len == 0 is not possible at this point).
         */
        assert(iostream->ios_scheduled || req);

        ready_iostreams = g_list_prepend(ready_iostreams, iostream);
    }

    req = gw_schedule_next_req(gwsched, ready_iostreams);
    g_list_free(ready_iostreams);

    return req;
}

static int gw_peek_request(struct io_scheduler *io_sched,
                           struct req_container **reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    GHashTable *dev2iostream;
    GPtrArray *free_devices;
    struct gw_request *next;

    *reqc = NULL;

    gw_sched_manage_removed_reqs(gwsched, io_sched->io_sched_hdl->epoch);
    gw_sched_remove_superfluous_iostreams(gwsched);
    gw_sched_remove_unusable_devices(io_sched);
    gw_sched_manage_retries(gwsched);
    gw_sched_manage_empty_iostreams(gwsched);

    dev2iostream = gw_build_dev2iostream_index(io_sched);
    free_devices = gw_build_free_device_list(io_sched, dev2iostream);
    g_hash_table_destroy(dev2iostream);

    /* First pass. Schedule devices on the currently allocated I/O streams.
     * This allocates new devices when the device's or medium's state changes:
     * failed, locked, put access removed...
     */
    gw_sched_alloc_devices_for_iostreams(io_sched, free_devices);
    /* If we still have devices available, allocate new I/O streams */
    gw_schedule_new_iostreams(io_sched, free_devices);
    /* Second pass. Allocate devices to the possibly newly created I/O streams.
     */
    gw_sched_alloc_devices_for_iostreams(io_sched, free_devices);

    g_ptr_array_free(free_devices, TRUE);

    next = gw_iostreams_schedule_next(gwsched);
    if (next)
        *reqc = next->gr_reqc;

    return 0;
}

static void gw_add_device(struct io_scheduler *io_sched,
                          struct lrs_dev *new_device)
{
    int i;

    for (i = 0; i < io_sched->devices->len; i++) {
        struct lrs_dev *dev;

        dev = g_ptr_array_index(io_sched->devices, i);
        if (new_device == dev)
            return;
    }

    g_ptr_array_add(io_sched->devices, new_device);
}

static struct lrs_dev **gw_get_device(struct io_scheduler *io_sched,
                                      size_t i)
{
    return (struct lrs_dev **)&io_sched->devices->pdata[i];
}

static int gw_remove_device(struct io_scheduler *io_sched,
                            struct lrs_dev *device)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    /* Remove device from iostream. .peek_request() will fix missing devices
     * or abort request on the next scheduling iteration. No need to check
     * whether this device is currently used.
     */
    glist_foreach(iter, gwsched->gws_io_streams) {
        struct gw_iostream *iostream = iter->data;
        struct gw_reqset *reqset = iostream->ios_batch->rb_reqset;
        size_t i;

        for (i = 0; i < reqset->gr_n_media; i++) {
            struct lrs_dev *dev = iostream->ios_devices[i];

            if (dev == device)
                iostream->ios_devices[i] = NULL;
        }
    }

    g_ptr_array_remove(io_sched->devices, device);

    return 0;
}

/* For now, always accept the exchange. The current conditions for exchange
 * are not ideal, so any optimization here will not yield significant results.
 */
static int gw_exchange_device(struct io_scheduler *io_sched,
                              union io_sched_claim_device_args *args)
{
    struct lrs_dev *to_remove = args->exchange.desired_device;
    struct lrs_dev *to_add = args->exchange.unused_device;

    to_remove->ld_io_request_type &= ~io_sched->type;
    to_add->ld_io_request_type = io_sched->type;

    gw_add_device(io_sched, to_add);
    gw_remove_device(io_sched, to_remove);

    return 0;
}

static int gw_give_device(struct io_scheduler *io_sched,
                          union io_sched_claim_device_args *args)
{
    size_t min_iostreams = SIZE_MAX;
    struct lrs_dev *best = NULL;
    GHashTable *dev2iostream;
    GPtrArray *free_devices;
    int i;

    dev2iostream = gw_build_dev2iostream_index(io_sched);
    free_devices = gw_build_free_device_list(io_sched, dev2iostream);

    /* gw_build_dev2iostream_index does not consider devices not in I/O streams.
     * Adding them to the hash table simplifies the handling of both cases.
     */
    for (i = 0; i < free_devices->len; i++)
        g_hash_table_insert(dev2iostream, free_devices->pdata[i], NULL);

    g_ptr_array_free(free_devices, TRUE);

    ghashtable_foreach(key, value, dev2iostream) {
        struct lrs_dev *dev = key;
        GList *iostreams = value;
        size_t n_iostreams;

        if (!iostreams) {
            /* Favor idle devices */
            best = dev;
            break;
        }

        /* Remove the device with the lest amount of iostreams. This may not be
         * the best heuristic in practice but will do the job for now.
         *
         * We might consider removing the device with the least amount of pending
         * requests. Removing a device servicing gw_reqset::gr_n_media == 1 is also
         * probably better if that's possible. We might also consider the amount of
         * parallel I/O on a given grouping. If other devices are already servicing
         * a given grouping, putting back one I/O stream in the queue might not
         * be that harmful.
         */
        n_iostreams = g_list_length(iostreams);
        if (n_iostreams < min_iostreams) {
            best = dev;
            min_iostreams = n_iostreams;
        }
    }

    g_hash_table_destroy(dev2iostream);

    args->take.device = best;
    if (best)
        gw_remove_device(io_sched, best);

    return args->take.device != NULL ? 0 : -ENODEV ;
}

static int gw_claim_device(struct io_scheduler *io_sched,
                           enum io_sched_claim_device_type type,
                           union io_sched_claim_device_args *args)
{
    switch (type) {
    case IO_SCHED_EXCHANGE:
        return gw_exchange_device(io_sched, args);
    case IO_SCHED_BORROW:
        return -ENOTSUP;
    case IO_SCHED_TAKE:
        return gw_give_device(io_sched, args);
    default:
        return -EINVAL;
    }
    return 0;
}

struct io_scheduler_ops IO_SCHED_GROUPED_WRITE_OPS = {
    .init                   = gw_init,
    .fini                   = gw_fini,
    .push_request           = gw_push_request,
    .remove_request         = gw_remove_request,
    .requeue                = gw_requeue,
    .peek_request           = gw_peek_request,
    .get_device_medium_pair = gw_get_device_medium_pair,
    .retry                  = gw_retry,
    .add_device             = gw_add_device,
    .get_device             = gw_get_device,
    .remove_device          = gw_remove_device,
    .claim_device           = gw_claim_device,
};
