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
 * \brief Tests for DSS utilities
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "dss_utils.h"

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>

#include <cmocka.h>

/* PQconnectdb to a nonexistent socket fails immediately with CONNECTION_BAD,
 * with no server or timeout involved.
 */
static PGconn *connect_bad(void)
{
    const char *connect_string = "host=/nonexistent dbname=phobos_test";
    PGconn *conn = PQconnectdb(connect_string);

    assert_non_null(conn);
    assert_int_equal(PQstatus(conn), CONNECTION_BAD);

    return conn;
}

static void psql_state2errno_null_result_bad_conn(void **state)
{
    PGconn *conn;

    (void)state;

    conn = connect_bad();
    assert_int_equal(psql_state2errno(conn, NULL), -ECOMM);

    PQfinish(conn);
}

/* Error results with no SQLSTATE are built client-side by libpq, e.g. when
 * the connection dies mid-request. PQmakeEmptyPGresult builds such results:
 * no error field is attached, SQLSTATE included.
 */
static void psql_state2errno_error_result_no_sqlstate_bad_conn(void **state)
{
    PGconn *conn;
    PGresult *res;

    (void)state;

    conn = connect_bad();

    res = PQmakeEmptyPGresult(conn, PGRES_FATAL_ERROR);
    assert_non_null(res);
    assert_null(PQresultErrorField(res, PG_DIAG_SQLSTATE));
    assert_int_equal(psql_state2errno(conn, res), -ECOMM);
    PQclear(res);

    res = PQmakeEmptyPGresult(conn, PGRES_BAD_RESPONSE);
    assert_non_null(res);
    assert_null(PQresultErrorField(res, PG_DIAG_SQLSTATE));
    assert_int_equal(psql_state2errno(conn, res), -ECOMM);
    PQclear(res);

    PQfinish(conn);
}

/* Results with no SQLSTATE and no error status keep the historical 0. */
static void psql_state2errno_non_error_result_no_sqlstate(void **state)
{
    PGconn *conn;
    PGresult *res;

    (void)state;

    conn = connect_bad();

    res = PQmakeEmptyPGresult(conn, PGRES_EMPTY_QUERY);
    assert_non_null(res);
    assert_null(PQresultErrorField(res, PG_DIAG_SQLSTATE));
    assert_int_equal(psql_state2errno(conn, res), 0);
    PQclear(res);

    res = PQmakeEmptyPGresult(conn, PGRES_TUPLES_OK);
    assert_non_null(res);
    assert_null(PQresultErrorField(res, PG_DIAG_SQLSTATE));
    assert_int_equal(psql_state2errno(conn, res), 0);
    PQclear(res);

    PQfinish(conn);
}

int main(void)
{
    const struct CMUnitTest psql_state2errno_test_cases[] = {
        cmocka_unit_test(psql_state2errno_null_result_bad_conn),
        cmocka_unit_test(psql_state2errno_error_result_no_sqlstate_bad_conn),
        cmocka_unit_test(psql_state2errno_non_error_result_no_sqlstate),
    };

    return cmocka_run_group_tests(psql_state2errno_test_cases, NULL, NULL);
}
