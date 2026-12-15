[dss] - Configuring how to connect to the database
==================================================

This section explains how Phobos' connect to the database. All database-related
parameters should be listed under the **[dss]** section.

*connect_string*
----------------

The **connect_string** parameter defines which database Phobos will connect to
and how it will do so. Phobos accepts any string, but this string will be passed
to PostgreSQL as a connection string. PostgreSQL expects the string to follow
the "keyword=value" format, with each setting separated by a space. Typically,
the value should include the following four parameters:

    * **dbname** :   The database name

    * **host** :     Name of host to connect to

    * **user** :     PostgreSQL user name to connect as

    * **password** : Password to be used

For more information on connection strings, refer to the official PostgreSQL
documentation (https://www.postgresql.org/docs/current/libpq-connect.html#LIBPQ-CONNSTRING)

If the **connect_string** is not specified, Phobos defaults to the following
**connect_string = dbname=phobos host=localhost**.

A connection attempt, including the one that re-establishes a lost connection,
is limited to 10 seconds, unless the string sets **connect_timeout** or the
**PGCONNECT_TIMEOUT** environment variable is set. Without a limit, an
unreachable database host holds each attempt for the system's TCP connect
timeout, about two minutes on Linux.

Example:

.. code:: ini

    [dss]
    connect_string = dbname=phobos host=localhost user=phobos password=phobos

*retry_max_seconds*
-------------------

The **retry_max_seconds** parameter defines the maximum total time in seconds
spent retrying failed DSS requests.

Retries use an exponential backoff (1s, 2s, 4s, 8s, ...).

The value 0 means no retry and is the default.

Example:

.. code:: ini

    [dss]
    retry_max_seconds = 128

*check_db_schema_version*
-------------------------

The **check_db_schema_version** parameter defines whether Phobos verifies, at
connection time, that the database schema version matches the one expected by
the Phobos components connecting to it (store client, admin CLI, phobosd and
phobos_tlc).

The value should be either "true" or "false". The default is "true".

Disabling this check allows connecting to a database whose schema version
differs from the expected one. This is strongly discouraged, as Phobos may then
fail or produce inconsistent data when accessing unexpected database
structures. It is mostly intended for development or recovery purposes.

Example:

.. code:: ini

    [dss]
    check_db_schema_version = false
