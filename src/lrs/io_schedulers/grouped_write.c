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
    GList *rb_requests;

    /** Sum of the sizes of all the requests in \p rb_requests. */
    size_t rb_size;

    /** Reference to the reqset this batch is from */
    struct gw_reqset *rb_reqset;

    /** Name of the grouping in the requests. Can be NULL. */
    char *rb_grouping;
};

struct gw_iostream {
    /** Reference to the batch from which is I/O stream is from */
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

    /** Maximum size in bytes that can be written for a single I/O stream on a
     * tape before we consider swaping for a new I/O stream of the same reqset.
     */
    size_t max_size_before_swap;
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

static struct gw_request *gw_request_new(struct req_container *reqc)
{
    struct gw_request *req = xmalloc(sizeof(*req));

    req->gr_reqc = reqc;
    req->gr_iostream = NULL;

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

__attribute__((unused))
static void gw_reqset_free(struct gw_reqset *reqset)
{
    g_hash_table_destroy(reqset->gr_batches);
    free(reqset->gr_tagset);
    free(reqset);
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

    batch->rb_grouping = xstrdup(req->gr_reqc->req->walloc->grouping);
    batch->rb_reqset = reqset;
    batch->rb_requests = NULL;
    batch->rb_size = 0;

    inserted = g_hash_table_insert(reqset->gr_batches, batch->rb_grouping,
                                   batch);
    assert(inserted);
    return batch;
}

static void gw_reqbatch_push(struct gw_reqbatch *batch,
                             struct gw_request *req)
{
    // Insert at the begining to avoid traversing the list to insert elements
    batch->rb_requests = g_list_prepend(batch->rb_requests, req);

    // Assume the size is the same for all media.
    // We don't care about the total size of the request. We only care about how
    // much is written per media.
    batch->rb_size += req->gr_reqc->req->walloc->media[0]->size;
}

static void gw_reqbatch_requeue(struct gw_reqbatch *batch,
                                struct gw_request *req)
{
    // TODO use a GQueue
    batch->rb_requests = g_list_prepend(batch->rb_requests, req);
}

__attribute__((unused))
static void gw_reqbatch_free(struct gw_reqbatch *batch)
{
    g_list_free(batch->rb_requests);
    free(batch->rb_grouping);
    free(batch);
}

static struct gw_reqbatch *gw_reqbatch_find(struct gw_reqset *reqset,
                                            struct gw_request *req)
{
    return g_hash_table_lookup(reqset->gr_batches,
                               req->gr_reqc->req->walloc->grouping);
}

__attribute__((unused))
static struct gw_request *gw_iostream_schedule_next(
    struct gw_iostream *iostream)
{
    GList *requests = iostream->ios_batch->rb_requests;
    GList *next = g_list_first(requests);

    if (!next)
        return NULL;

    iostream->ios_batch->rb_requests = g_list_remove_link(requests, next);
    iostream->ios_scheduled = next->data;
    g_list_free(next);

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
    gwsched->gws_config.max_size_before_swap = 10ull * 1024 * 1024 * 1024;
    gwsched->gws_config.min_size_before_split = 10ull * 1024 * 1024 * 1024;
    return 0;
}

static void gw_fini(struct io_scheduler *io_sched)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    g_list_free(gwsched->gws_io_streams);
    g_hash_table_destroy(gwsched->gws_reqsets);
    free(gwsched);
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

static struct gw_iostream *gw_find_iostream_by_reqc(
    GList *iostreams,
    struct req_container *reqc)
{
    struct gw_iostream *iostream;

    glist_foreach(iter, iostreams) {
        iostream = iter->data;
        if (!iostream->ios_scheduled)
            continue;

        if (iostream->ios_scheduled->gr_reqc == reqc)
            break;

        iostream = NULL;
    }

    return iostream;
}

static int gw_remove_request(struct io_scheduler *io_sched,
                             struct req_container *reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_iostream *iostream;

    iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams, reqc);
    if (!iostream) {
        pho_error(-EINVAL, "cannot find I/O stream associated with request %p",
                  reqc);
        return -EINVAL;
    }

    iostream->ios_scheduled->gr_rm_epoch = io_sched->io_sched_hdl->epoch;
    gwsched->gws_delayed_remove = g_list_prepend(gwsched->gws_delayed_remove,
                                                 iostream->ios_scheduled);
    iostream->ios_scheduled = NULL;

    return 0;
}

static int gw_requeue(struct io_scheduler *io_sched,
                      struct req_container *reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;
    struct gw_iostream *iostream;

    iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams, reqc);
    if (!iostream) {
        pho_error(-EINVAL, "cannot find I/O stream associated with request %p",
                  reqc);
        return -EINVAL;
    }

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
    return 0;
}

static void gw_sched_manage_removed(struct gw_scheduler *gwsched,
                                    size_t epoch)
{
    GList *delayed_rm = gwsched->gws_delayed_remove;

    glist_foreach_safe(iter, delayed_rm) {
        struct gw_request *req = iter->data;
        struct gw_iostream *iostream;

        /* This does not support wrap around but assuming we have a CPU
         * frequency of 5GHz, it would take >100 years before epoch reaches
         * SIZE_MAX assuming one loop per CPU cycle.
         */
        if (req->gr_rm_epoch >= epoch)
            continue;

        delayed_rm = g_list_delete_link(delayed_rm, iter);
        iostream = gw_find_iostream_by_reqc(gwsched->gws_io_streams,
                                            req->gr_reqc);
        iostream->ios_batch->rb_size -=
            req->gr_reqc->req->walloc->media[0]->size;
        iostream->ios_scheduled = NULL;
        gw_request_free(req);
    }

    gwsched->gws_delayed_remove = delayed_rm;
}

static int gw_peek_request(struct io_scheduler *io_sched,
                           struct req_container **reqc)
{
    struct gw_scheduler *gwsched = io_sched->private_data;

    gw_sched_manage_removed(gwsched, io_sched->io_sched_hdl->epoch);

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

    // Remove device from iostream. .peek_request() will fix missing devices
    // or abort request on the next scheduling iteration.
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

static int gw_claim_device(struct io_scheduler *io_sched,
                           enum io_sched_claim_device_type type,
                           union io_sched_claim_device_args *args)
{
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
