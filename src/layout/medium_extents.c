/* -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
 * vim:expandtab:shiftwidth=4:tabstop=4:
 */
/*
 *  All rights reserved (c) 2014-2026 CEA/DAM.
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
 * \brief  Medium extents and copy status helpers
 */

#include "pho_layout.h"

#include "pho_common.h"
#include "pho_dss.h"
#include "pho_dss_wrapper.h"
#include "pho_types.h"

#include <errno.h>

/*
 * These helpers are shared by the admin library ("delete --lost", media
 * import) and the daemon (forced format). They live in the layout layer,
 * not in the DSS wrappers: update_copy_availability() computes the copy
 * status through layout_get_availability(), which dispatches to the
 * layout modules.
 */
int update_copy_availability(struct dss_handle *dss, struct copy_info *copy)
{
    struct dss_filter filter;
    struct layout_info *lyt;
    int lyt_cnt;
    int rc = 0;

    rc = dss_filter_build(&filter,
                          "{\"$AND\": ["
                              "{\"DSS::LYT::object_uuid\": \"%s\"}, "
                              "{\"DSS::LYT::version\": \"%d\"},"
                              "{\"DSS::LYT::copy_name\": \"%s\"}"
                          "]}", copy->object_uuid, copy->version,
                          copy->copy_name);
    if (rc)
        return rc;

    rc = dss_full_layout_get(dss, &filter, NULL, &lyt, &lyt_cnt, NULL);
    dss_filter_free(&filter);
    if (rc)
        return rc;

    if (lyt_cnt > 1)
        LOG_GOTO(end, rc = -ETOOMANYREFS,
                 "UUID '%s', version '%d' and copy_name '%s' should uniquely "
                 "identify a layout, found '%d' layouts matching",
                 copy->object_uuid, copy->version, copy->copy_name,
                 lyt_cnt);

    if (lyt_cnt == 0) {
        copy->copy_status = PHO_COPY_STATUS_INCOMPLETE;
        goto end;
    }

    rc = layout_get_availability(lyt[0], copy);

end:
    dss_res_free(lyt, lyt_cnt);
    if (rc)
        return rc;

    rc = dss_copy_update(dss, copy, copy, 1, DSS_COPY_UPDATE_COPY_STATUS);
    if (!rc) {
        if (copy->copy_status == PHO_COPY_STATUS_COMPLETE)
            pho_info("Status of copy '%s' of object with uuid '%s' and "
                     "version '%d' is now : %s",
                     copy->copy_name, copy->object_uuid, copy->version,
                     copy_status2str(copy->copy_status));
        else
            pho_warn("Status of copy '%s' of object with uuid '%s' and "
                     "version '%d' is now : %s",
                     copy->copy_name, copy->object_uuid, copy->version,
                     copy_status2str(copy->copy_status));
    }

    return rc;
}

int delete_medium_extents(struct dss_handle *dss,
                          const struct pho_id *medium_id)
{
    struct extent *extents = NULL;
    int extent_count = 0;
    int rc2 = 0;
    int rc;
    int i;

    rc = get_extents_from_medium(dss, medium_id, &extents, &extent_count,
                                 false, NULL);
    if (rc)
        LOG_RETURN(rc, "Failed to get extents of medium "FMT_PHO_ID,
                   PHO_ID(*medium_id));

    /* dss_extent_delete() rejects an empty list with -EINVAL, but a medium
     * with no extent is routine here: a blank tape formatted with --force,
     * or a second forced format of an already cleaned medium.
     */
    if (extent_count == 0)
        goto free_extents;

    for (i = 0; i < extent_count; i++) {
        struct layout_info *layout = NULL;
        struct copy_info copy;
        int layout_count = 0;

        rc2 = get_layout_from_extent(dss, &extents[i], &layout,
                                     &layout_count);
        if (rc2) {
            pho_error(rc2,
                      "Failed to get layout associated with extent '%s'",
                      extents[i].uuid);
            goto free_layout;
        }

        /* If the extent is ORPHAN, there is no layout associated */
        if (layout_count == 0)
            goto free_layout;

        copy.object_uuid = layout->uuid;
        copy.version = layout->version;
        copy.copy_name = layout->copy_name;

        rc2 = dss_layout_delete(dss, layout, 1);
        if (rc2) {
            pho_error(rc2,
                      "Failed to delete layout associated with copy '%s' of "
                      "object '%s', version '%d'",
                      layout->copy_name, layout->oid, layout->version);
            goto free_layout;
        }

        rc2 = update_copy_availability(dss, &copy);
        if (rc2)
            pho_error(rc2, "Failed to update copy '%s' of object '%s'",
                      layout->copy_name, layout->oid);

free_layout:
        dss_res_free(layout, layout_count);
        if (rc2)
            goto free_extents;
    }

    rc2 = dss_extent_delete(dss, extents, extent_count);
    if (rc2)
        pho_error(rc2, "Failed to delete extents of medium "FMT_PHO_ID,
                  PHO_ID(*medium_id));

free_extents:
    dss_res_free(extents, extent_count);

    return rc ? : rc2;
}
