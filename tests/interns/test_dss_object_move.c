/* -*- mode: c; c-basic-offset: 4; indent-tabs-mode: nil; -*-
 * vim:expandtab:shiftwidth=4:tabstop=4:
 */
/*
 *  All rights reserved (c) 2014-2022 CEA/DAM.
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
 * \brief  Tests for the functions moving object versions between the object
 *         and deprecated_object tables
 */

/* phobos stuff */
#include "test_setup.h"
#include "pho_common.h"
#include "pho_dss.h"
#include "pho_dss_wrapper.h"
#include "pho_types.h"

/* standard stuff */
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

/* cmocka stuff */
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <cmocka.h>

/* dom_simple_ok */
static struct object_info OBJ = {
    .oid = "object_to_move",
    .user_md = "{}"
};

/* dom_simple_ok and dom_simple_already_exist shares the same setup */
static int dom_simple_setup(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    int rc;

    /* insert the object */
    rc = dss_object_insert(handle, &OBJ, 1, DSS_SET_INSERT);
    if (rc)
        return -1;

    return 0;
}

static void dom_simple_ok(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    struct object_info *obj_res;
    struct dss_filter filter;
    int obj_cnt;
    int rc;

    /* move to deprecated_object */
    rc = dss_move_object_to_deprecated(handle, &OBJ, 1);
    assert_return_code(rc, -rc);

    /* check the object was moved from object to deprecated table */
    rc = dss_filter_build(&filter, "{\"DSS::OBJ::oid\": \"%s\"}", OBJ.oid);
    assert_return_code(rc, -rc);
    /* check object is no more into object table */
    rc = dss_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 0);
    dss_res_free(obj_res, obj_cnt);
    /* check object is now into the object table */
    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 1);

    /* move back from deprecated_object to object */
    rc = dss_move_deprecated_to_object(handle, obj_res, 1);
    dss_res_free(obj_res, obj_cnt);
    assert_return_code(rc, -rc);

    /* check the object is no more into deprecated table */
    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 0);
    dss_res_free(obj_res, obj_cnt);
    /* check the object is back into the object table */
    rc = dss_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    dss_filter_free(&filter);
    dss_res_free(obj_res, obj_cnt);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 1);
}

static int dom_simple_ok_teardown(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    int rc;

    /* delete the object */
    rc = dss_object_delete(handle, &OBJ, 1);
    if (rc)
        return -1;

    return 0;
}

/* dom_3_ok */
static const char *OBJ_3_OID_REGEXP = "^object_[012]";
static struct object_info OBJ_3[] = {
    { .oid = "object_0", .user_md = "{}" },
    { .oid = "object_1", .user_md = "{}" },
    { .oid = "object_2", .user_md = "{}" }
};

static int dom_3_ok_setup(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    int rc;

    /* insert the objects */
    rc = dss_object_insert(handle, OBJ_3, 3, DSS_SET_INSERT);
    if (rc)
        return -1;

    return 0;
}

static void dom_3_ok(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    struct object_info *obj_res;
    struct dss_filter filter;
    int obj_cnt;
    int rc;

    /* move to deprecated_object */
    rc = dss_move_object_to_deprecated(handle, OBJ_3, 3);
    assert_return_code(rc, -rc);

    /* check objects are moved from object to deprecated table */
    rc = dss_filter_build(&filter,
                          "{\"$REGEXP\": {\"DSS::OBJ::oid\": \"%s\"}}",
                          OBJ_3_OID_REGEXP);
    assert_return_code(rc, -rc);
    /* check objects are no more into the object table */
    rc = dss_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 0);
    dss_res_free(obj_res, obj_cnt);
    /* check objects are now into the deprectad_object table */
    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 3);

    /* move back from deprecated_object to object */
    rc = dss_move_deprecated_to_object(handle, obj_res, 3);
    dss_res_free(obj_res, obj_cnt);
    assert_return_code(rc, -rc);

    /* check objects are no more into the deprecated_object table */
    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 0);
    dss_res_free(obj_res, obj_cnt);
    /* check the objects are back */
    rc = dss_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    dss_filter_free(&filter);
    dss_res_free(obj_res, obj_cnt);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 3);
}

static int dom_3_ok_teardown(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    int rc;

    /* delete the objects */
    rc = dss_object_delete(handle, OBJ_3, 3);
    if (rc)
        return -1;

    return 0;
}

/* dom_simple_already_exist */

/* setup is mutualized with dom_simple_ok as dom_simple_setup */

static void dom_simple_already_exist(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    struct object_info *obj_res;
    struct dss_filter filter;
    int obj_cnt;
    int rc;

    /* move to deprecated_object */
    rc = dss_move_object_to_deprecated(handle, &OBJ, 1);
    assert_return_code(rc, -rc);

    /* check the deprecated_object */
    rc = dss_filter_build(&filter, "{\"DSS::OBJ::oid\": \"%s\"}", OBJ.oid);
    assert_return_code(rc, -rc);
    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    dss_filter_free(&filter);
    assert_return_code(rc, -rc);
    assert_int_equal(obj_cnt, 1);

    /* insert again object before moving back */
    rc = dss_object_insert(handle, &OBJ, 1, DSS_SET_INSERT);
    assert_return_code(rc, -rc);

    /* trying to move back from deprecated_object to object */
    rc = dss_move_deprecated_to_object(handle, obj_res, 1);
    dss_res_free(obj_res, obj_cnt);
    assert_int_equal(rc, -EEXIST);
}

static int dom_simple_already_exist_teardown(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    struct object_info *obj_res;
    struct dss_filter filter;
    int obj_cnt;
    int rc;

    /* delete the object */
    rc = dss_object_delete(handle, &OBJ, 1);
    if (rc)
        return -1;

    /* delete the deprecated object */
    rc = dss_filter_build(&filter,
                          "{\"DSS::OBJ::oid\": \"%s\"}", OBJ.oid);
    if (rc)
        return -1;

    rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    dss_filter_free(&filter);
    if (rc)
        return -1;

    rc = dss_deprecated_object_delete(handle, obj_res, obj_cnt);
    dss_res_free(obj_res, obj_cnt);
    if (rc)
        return -1;

    return 0;
}

/* dom_create_overwrite_rollback and dom_overwrite_atomic */

/* the number of versions \p version of \p oid, live or deprecated */
static int count_versions(struct dss_handle *handle, const char *oid,
                          int version, bool deprecated)
{
    struct object_info *obj_res;
    struct dss_filter filter;
    int obj_cnt;
    int rc;

    rc = dss_filter_build(&filter,
                          "{\"$AND\": ["
                          "  {\"DSS::OBJ::oid\": \"%s\"},"
                          "  {\"DSS::OBJ::version\": %d}"
                          "]}", oid, version);
    assert_return_code(rc, -rc);

    if (deprecated)
        rc = dss_deprecated_object_get(handle, &filter, &obj_res, &obj_cnt,
                                       NULL);
    else
        rc = dss_object_get(handle, &filter, &obj_res, &obj_cnt, NULL);
    dss_filter_free(&filter);
    assert_return_code(rc, -rc);
    dss_res_free(obj_res, obj_cnt);

    return obj_cnt;
}

/* the number of copies of version \p version of \p uuid */
static int count_copies(struct dss_handle *handle, const char *uuid,
                        int version)
{
    struct copy_info *copy_res;
    struct dss_filter filter;
    int copy_cnt;
    int rc;

    rc = dss_filter_build(&filter,
                          "{\"$AND\": ["
                          "  {\"DSS::COPY::object_uuid\": \"%s\"},"
                          "  {\"DSS::COPY::version\": \"%d\"}"
                          "]}", uuid, version);
    assert_return_code(rc, -rc);

    rc = dss_copy_get(handle, &filter, &copy_res, &copy_cnt, NULL);
    dss_filter_free(&filter);
    assert_return_code(rc, -rc);
    dss_res_free(copy_res, copy_cnt);

    return copy_cnt;
}

static void fill_version(struct object_info *obj, struct copy_info *copy,
                         const char *oid, char *uuid, int version)
{
    memset(obj, 0, sizeof(*obj));
    obj->oid = oid;
    obj->uuid = uuid;
    obj->version = version;
    obj->user_md = "{}";
    gettimeofday(&obj->creation_time, NULL);

    memset(copy, 0, sizeof(*copy));
    copy->object_uuid = uuid;
    copy->version = version;
    copy->copy_name = "source";
    copy->copy_status = PHO_COPY_STATUS_INCOMPLETE;
    copy->creation_time = obj->creation_time;
}

static void dom_create_overwrite_rollback(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    const char *oid = "object_lifecycle";
    char *uuid = generate_uuid();
    struct object_info v1, v2;
    struct copy_info c1, c2;
    int rc;

    fill_version(&v1, &c1, oid, uuid, 1);
    fill_version(&v2, &c2, oid, uuid, 2);

    /* create: the first version and its copy */
    rc = dss_object_create(handle, &v1, &c1);
    assert_return_code(rc, -rc);
    assert_int_equal(count_versions(handle, oid, 1, false), 1);
    assert_int_equal(count_copies(handle, uuid, 1), 1);

    /* a second create of the oid fails and changes nothing */
    rc = dss_object_create(handle, &v1, &c1);
    assert_int_equal(rc, -EEXIST);
    assert_int_equal(count_copies(handle, uuid, 1), 1);

    /* overwrite: the first version is deprecated, the second is live */
    rc = dss_object_overwrite(handle, &v2, &c2);
    assert_return_code(rc, -rc);
    assert_int_equal(count_versions(handle, oid, 1, false), 0);
    assert_int_equal(count_versions(handle, oid, 1, true), 1);
    assert_int_equal(count_versions(handle, oid, 2, false), 1);
    assert_int_equal(count_copies(handle, uuid, 2), 1);

    /* rollback of the overwrite: the first version is live again */
    rc = dss_object_rollback(handle, &v2, &c2, &v1);
    assert_return_code(rc, -rc);
    assert_int_equal(count_versions(handle, oid, 2, false), 0);
    assert_int_equal(count_copies(handle, uuid, 2), 0);
    assert_int_equal(count_versions(handle, oid, 1, true), 0);
    assert_int_equal(count_versions(handle, oid, 1, false), 1);
    assert_int_equal(count_copies(handle, uuid, 1), 1);

    /* rollback of the creation: nothing is left */
    rc = dss_object_rollback(handle, &v1, &c1, NULL);
    assert_return_code(rc, -rc);
    assert_int_equal(count_versions(handle, oid, 1, false), 0);
    assert_int_equal(count_copies(handle, uuid, 1), 0);

    free(uuid);
}

static void dom_overwrite_atomic(void **state)
{
    struct dss_handle *handle = (struct dss_handle *)*state;
    const char *oid = "object_atomic";
    char *uuid = generate_uuid();
    struct object_info v1, v2;
    struct copy_info c1, c2;
    int rc;

    fill_version(&v1, &c1, oid, uuid, 1);
    fill_version(&v2, &c2, oid, uuid, 2);

    rc = dss_object_create(handle, &v1, &c1);
    assert_return_code(rc, -rc);

    /* the copy of the second version already exists, so the overwrite
     * fails and the first version stays live
     */
    rc = dss_copy_insert(handle, &c2, 1, DSS_SET_FULL_INSERT);
    assert_return_code(rc, -rc);

    rc = dss_object_overwrite(handle, &v2, &c2);
    assert_int_equal(rc, -EEXIST);
    assert_int_equal(count_versions(handle, oid, 1, false), 1);
    assert_int_equal(count_versions(handle, oid, 1, true), 0);
    assert_int_equal(count_versions(handle, oid, 2, false), 0);

    rc = dss_copy_delete(handle, &c2, 1);
    assert_return_code(rc, -rc);
    rc = dss_object_rollback(handle, &v1, &c1, NULL);
    assert_return_code(rc, -rc);

    free(uuid);
}

int main(void)
{
    const struct CMUnitTest dss_object_move_cases[] = {
        cmocka_unit_test_setup_teardown(dom_simple_ok, dom_simple_setup,
                                        dom_simple_ok_teardown),
        cmocka_unit_test_setup_teardown(dom_3_ok, dom_3_ok_setup,
                                        dom_3_ok_teardown),
        cmocka_unit_test_setup_teardown(dom_simple_already_exist,
                                        dom_simple_setup,
                                        dom_simple_already_exist_teardown),
        cmocka_unit_test(dom_create_overwrite_rollback),
        cmocka_unit_test(dom_overwrite_atomic),
    };

    pho_context_init();
    atexit(pho_context_fini);

    return cmocka_run_group_tests(dss_object_move_cases,
                                  global_setup_dss_with_dbinit,
                                  global_teardown_dss_with_dbdrop);
}
