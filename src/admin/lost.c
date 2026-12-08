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
 * \brief  Phobos admin source file for removal of lost media
 */

#include "pho_types.h"

#include "pho_dss.h"
#include "pho_layout.h"

#include "lost.h"

int delete_media_and_extents(struct admin_handle *handle,
                             struct media_info *media_list,
                             int media_count)
{
    int rc = 0;
    int rc2;
    int i;

    for (i = 0; i < media_count; i++) {
        struct media_info *medium = &media_list[i];

        rc2 = delete_medium_extents(&handle->dss, &medium->rsc.id);
        if (rc2) {
            pho_error(rc2, "Cannot delete medium '"FMT_PHO_ID"', skipping it",
                      PHO_ID(medium->rsc.id));
            rc = rc ? : rc2;
            continue;
        }

        rc2 = dss_media_delete(&handle->dss, medium, 1);
        if (rc2) {
            pho_error(rc2, "Failed to delete medium "FMT_PHO_ID,
                      PHO_ID(medium->rsc.id));
            rc = rc ? : rc2;
        }
    }

    return rc;
}
