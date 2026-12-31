// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
// Test-only minimal libpq-fe.h stub used to compile-verify and unit-test PostgresDriver
// when libpq-dev is not installed on the build host. Never installed or shipped.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using Oid = unsigned int;

enum ConnStatusType
{
    CONNECTION_OK = 0,
    CONNECTION_BAD = 1
};

enum ExecStatusType
{
    PGRES_EMPTY_QUERY = 0,
    PGRES_COMMAND_OK = 1,
    PGRES_TUPLES_OK = 2,
    PGRES_FATAL_ERROR = 7
};

enum PGTransactionStatusType
{
    PQTRANS_IDLE = 0,
    PQTRANS_ACTIVE = 1,
    PQTRANS_INTRANS = 2,
    PQTRANS_INERROR = 3,
    PQTRANS_UNKNOWN = 4
};

#define PG_DIAG_SQLSTATE 'C'

struct pg_result
{
    ExecStatusType status = PGRES_COMMAND_OK;
    std::string sqlState;
    std::string errorMessage;
    std::string cmdTuples = "1";
    std::vector<Oid> colTypes;
    std::vector<int> colFormats;
    std::vector<std::vector<std::pair<bool, std::string>>> rows; // {isNull, data}
};
using PGresult = pg_result;

struct pg_conn
{
    ConnStatusType status = CONNECTION_OK;
    PGTransactionStatusType txStatus = PQTRANS_IDLE;
    std::string lastError;
    std::vector<std::string> executedSql;
    std::vector<std::string> preparedSql;
};
using PGconn = pg_conn;

inline PGconn *PQconnectdb(const char *conninfo)
{
    auto *c = new PGconn();
    if (!conninfo || std::string(conninfo).find("fail://") == 0)
    {
        c->status = CONNECTION_BAD;
        c->lastError = "simulated connection failure";
    }
    return c;
}

inline void PQfinish(PGconn *conn) { delete conn; }
inline ConnStatusType PQstatus(const PGconn *conn) { return conn ? conn->status : CONNECTION_BAD; }
inline PGTransactionStatusType PQtransactionStatus(const PGconn *conn)
{
    return conn ? conn->txStatus : PQTRANS_UNKNOWN;
}
inline char *PQerrorMessage(const PGconn *conn)
{
    return conn ? const_cast<char *>(conn->lastError.c_str()) : const_cast<char *>("");
}

inline PGresult *PQexec(PGconn *conn, const char *query)
{
    auto *r = new PGresult();
    if (!conn || conn->status != CONNECTION_OK)
    {
        r->status = PGRES_FATAL_ERROR;
        r->sqlState = "08006";
        r->errorMessage = "connection closed";
        return r;
    }
    const std::string q(query ? query : "");
    conn->executedSql.push_back(q);
    if (q.rfind("BEGIN", 0) == 0)
    {
        conn->txStatus = PQTRANS_INTRANS;
    }
    else if (q.rfind("COMMIT", 0) == 0 || q == "ROLLBACK;")
    {
        conn->txStatus = PQTRANS_IDLE;
    }
    if (q.find("FAIL_UNIQUE") != std::string::npos)
    {
        r->status = PGRES_FATAL_ERROR;
        r->sqlState = "23505";
        r->errorMessage = "duplicate key value violates unique constraint";
    }
    return r;
}

inline PGresult *PQprepare(PGconn *conn, const char *, const char *query, int, const Oid *)
{
    auto *r = new PGresult();
    if (!conn || conn->status != CONNECTION_OK)
    {
        r->status = PGRES_FATAL_ERROR;
        r->sqlState = "08006";
        r->errorMessage = "connection closed";
        return r;
    }
    conn->preparedSql.emplace_back(query ? query : "");
    return r;
}

inline PGresult *PQexecPrepared(PGconn *conn,
                                const char *,
                                int,
                                const char *const *,
                                const int *,
                                const int *,
                                int)
{
    auto *r = new PGresult();
    if (!conn || conn->status != CONNECTION_OK)
    {
        r->status = PGRES_FATAL_ERROR;
        r->sqlState = "08006";
        r->errorMessage = "connection closed";
        return r;
    }
    if (!conn->preparedSql.empty())
    {
        const std::string &sql = conn->preparedSql.back();
        if (sql.find("RETURNING") != std::string::npos ||
            sql.rfind("SELECT COUNT(*)", 0) == 0 ||
            sql.find("FROM pg_class c") != std::string::npos ||
            sql.find("FROM pg_index ix") != std::string::npos)
        {
            r->status = PGRES_TUPLES_OK;
            r->colTypes = {20};
            r->colFormats = {0};
            r->rows = {{{false, "77"}}};
        }
        else if (sql.find("wire_probe") != std::string::npos)
        {
            r->status = PGRES_TUPLES_OK;
            r->colTypes = {16, 20, 701, 25, 17, 25};
            r->colFormats = {0, 0, 0, 0, 0, 0};
            r->rows = {{{false, "t"}, {false, "42"}, {false, "3.5"}, {false, "hello"}, {false, "\\xaabb"}, {true, ""}}};
        }
        else if (sql.find("FROM pg_attribute a") != std::string::npos)
        {
            r->status = PGRES_TUPLES_OK;
            r->colTypes = {25, 25, 16, 20, 16};
            r->colFormats = {0, 0, 0, 0, 0};
            r->rows = {{{false, "id"}, {false, "BIGINT"}, {false, "t"}, {false, "1"}, {false, "t"}}};
        }
        else if (sql.find("FROM pg_constraint con") != std::string::npos)
        {
            r->status = PGRES_TUPLES_OK;
            r->colTypes = {25, 25, 25, 25, 25, 25};
            r->colFormats = {0, 0, 0, 0, 0, 0};
            r->rows = {{{false, "fk_1"}, {false, "parents"}, {false, "c"}, {false, "r"}, {false, "parent_id"}, {false, "id"}}};
        }
    }
    return r;
}

inline void PQclear(PGresult *res) { delete res; }
inline ExecStatusType PQresultStatus(const PGresult *res) { return res ? res->status : PGRES_FATAL_ERROR; }
inline char *PQresultErrorMessage(const PGresult *res)
{
    return res ? const_cast<char *>(res->errorMessage.c_str()) : const_cast<char *>("");
}
inline char *PQresultErrorField(const PGresult *res, int fieldcode)
{
    if (res && fieldcode == PG_DIAG_SQLSTATE && !res->sqlState.empty())
    {
        return const_cast<char *>(res->sqlState.c_str());
    }
    return nullptr;
}
inline char *PQcmdTuples(PGresult *res) { return res ? const_cast<char *>(res->cmdTuples.c_str()) : const_cast<char *>(""); }
inline int PQntuples(const PGresult *res) { return res ? static_cast<int>(res->rows.size()) : 0; }
inline int PQgetisnull(const PGresult *res, int row, int col)
{
    return (!res || res->rows.at(static_cast<size_t>(row)).at(static_cast<size_t>(col)).first) ? 1 : 0;
}
inline char *PQgetvalue(const PGresult *res, int row, int col)
{
    return const_cast<char *>(res->rows.at(static_cast<size_t>(row)).at(static_cast<size_t>(col)).second.c_str());
}
inline int PQgetlength(const PGresult *res, int row, int col)
{
    return static_cast<int>(res->rows.at(static_cast<size_t>(row)).at(static_cast<size_t>(col)).second.size());
}
inline Oid PQftype(const PGresult *res, int col)
{
    return res->colTypes.at(static_cast<size_t>(col));
}
inline int PQfformat(const PGresult *res, int col)
{
    return res->colFormats.at(static_cast<size_t>(col));
}
