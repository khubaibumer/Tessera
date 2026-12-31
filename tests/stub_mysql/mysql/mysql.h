// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial
// Test-only minimal mysql/mysql.h stub used to compile-verify and unit-test MysqlDriver
// when libmysqlclient-dev is not installed on the build host. Never installed or shipped.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using my_ulonglong = unsigned long long;

enum enum_field_types
{
    MYSQL_TYPE_DECIMAL = 0,
    MYSQL_TYPE_TINY = 1,
    MYSQL_TYPE_SHORT = 2,
    MYSQL_TYPE_LONG = 3,
    MYSQL_TYPE_FLOAT = 4,
    MYSQL_TYPE_DOUBLE = 5,
    MYSQL_TYPE_NULL = 6,
    MYSQL_TYPE_LONGLONG = 8,
    MYSQL_TYPE_INT24 = 9,
    MYSQL_TYPE_YEAR = 13,
    MYSQL_TYPE_NEWDECIMAL = 246,
    MYSQL_TYPE_TINY_BLOB = 249,
    MYSQL_TYPE_MEDIUM_BLOB = 250,
    MYSQL_TYPE_LONG_BLOB = 251,
    MYSQL_TYPE_BLOB = 252,
    MYSQL_TYPE_STRING = 254
};

enum mysql_option
{
    MYSQL_OPT_CONNECT_TIMEOUT = 0,
    MYSQL_SET_CHARSET_NAME = 7,
    MYSQL_OPT_READ_TIMEOUT = 11,
    MYSQL_OPT_WRITE_TIMEOUT = 12
};

#define SERVER_STATUS_IN_TRANS 1
#define MYSQL_NO_DATA 100
#define MYSQL_DATA_TRUNCATED 101

struct MYSQL_FIELD
{
    enum_field_types type = MYSQL_TYPE_STRING;
    unsigned long length = 0;
    unsigned int charsetnr = 33;
};

struct MYSQL_BIND
{
    unsigned long *length = nullptr;
    bool *is_null = nullptr;
    void *buffer = nullptr;
    bool *error = nullptr;
    unsigned long buffer_length = 0;
    enum_field_types buffer_type = MYSQL_TYPE_NULL;
    bool is_null_value = false;
};

struct MYSQL_RES
{
    std::vector<MYSQL_FIELD> fields;
};

struct MYSQL
{
    unsigned int errNo = 0;
    std::string sqlState = "00000";
    std::string errMsg;
    unsigned int server_status = 0;
    std::vector<std::string> executedSql;
    std::vector<std::string> preparedSql;
};

struct MYSQL_STMT
{
    MYSQL *conn = nullptr;
    unsigned int errNo = 0;
    std::string sqlState = "00000";
    std::string errMsg;
    std::string sql;
    MYSQL_BIND *resultBinds = nullptr;
    bool hasRow = false;
    bool fetched = false;
    int kind = 0; // 0=count, 1=wire_probe, 2=columns, 3=fks
    my_ulonglong lastInsertId = 0;
    my_ulonglong affectedRows = 1;
};

inline MYSQL *mysql_init(MYSQL *) { return new MYSQL(); }

inline int mysql_options(MYSQL *, mysql_option, const void *) { return 0; }

inline MYSQL *mysql_real_connect(MYSQL *conn,
                                 const char *host,
                                 const char *,
                                 const char *,
                                 const char *,
                                 unsigned int,
                                 const char *,
                                 unsigned long)
{
    if (!conn || !host || std::string(host) == "badhost")
    {
        if (conn)
        {
            conn->errNo = 2005;
            conn->sqlState = "08001";
            conn->errMsg = "Unknown MySQL server host";
        }
        return nullptr;
    }
    return conn;
}

inline void mysql_close(MYSQL *conn) { delete conn; }
inline unsigned int mysql_errno(MYSQL *conn) { return conn ? conn->errNo : 0; }
inline const char *mysql_sqlstate(MYSQL *conn) { return conn ? conn->sqlState.c_str() : ""; }
inline const char *mysql_error(MYSQL *conn) { return conn ? conn->errMsg.c_str() : ""; }

inline int mysql_real_query(MYSQL *conn, const char *q, unsigned long len)
{
    const std::string sql(q, len);
    conn->executedSql.push_back(sql);
    if (sql.find("START TRANSACTION") == 0)
    {
        conn->server_status |= SERVER_STATUS_IN_TRANS;
    }
    else if (sql.find("COMMIT") == 0 || sql == "ROLLBACK;")
    {
        conn->server_status &= ~static_cast<unsigned int>(SERVER_STATUS_IN_TRANS);
    }
    if (sql.find("FAIL_DUP") != std::string::npos)
    {
        conn->errNo = 1062;
        conn->sqlState = "23000";
        conn->errMsg = "Duplicate entry";
        return 1;
    }
    return 0;
}

inline MYSQL_RES *mysql_store_result(MYSQL *) { return nullptr; }
inline void mysql_free_result(MYSQL_RES *res) { delete res; }
inline unsigned int mysql_num_fields(MYSQL_RES *res) { return static_cast<unsigned int>(res->fields.size()); }
inline MYSQL_FIELD *mysql_fetch_fields(MYSQL_RES *res) { return res->fields.data(); }

inline MYSQL_STMT *mysql_stmt_init(MYSQL *conn)
{
    auto *s = new MYSQL_STMT();
    s->conn = conn;
    return s;
}

inline int mysql_stmt_prepare(MYSQL_STMT *stmt, const char *q, unsigned long len)
{
    stmt->sql.assign(q, len);
    stmt->conn->preparedSql.push_back(stmt->sql);
    return 0;
}

inline int mysql_stmt_bind_param(MYSQL_STMT *, MYSQL_BIND *) { return 0; }

inline int mysql_stmt_execute(MYSQL_STMT *stmt)
{
    stmt->fetched = false;
    stmt->hasRow = false;
    stmt->kind = 0;
    if (stmt->sql.rfind("INSERT INTO", 0) == 0)
    {
        stmt->lastInsertId = 88;
    }
    else if (stmt->sql.find("wire_probe") != std::string::npos)
    {
        stmt->hasRow = true;
        stmt->kind = 1;
    }
    else if (stmt->sql.find("information_schema.COLUMNS") != std::string::npos)
    {
        stmt->hasRow = true;
        stmt->kind = 2;
    }
    else if (stmt->sql.find("INFORMATION_SCHEMA.KEY_COLUMN_USAGE") != std::string::npos)
    {
        stmt->hasRow = true;
        stmt->kind = 3;
    }
    else if (stmt->sql.rfind("SELECT COUNT(*)", 0) == 0 ||
             stmt->sql.find("information_schema.TABLES") != std::string::npos ||
             stmt->sql.find("information_schema.STATISTICS") != std::string::npos)
    {
        stmt->hasRow = true;
        stmt->kind = 0;
    }
    return 0;
}

inline my_ulonglong mysql_stmt_insert_id(MYSQL_STMT *stmt) { return stmt->lastInsertId; }
inline my_ulonglong mysql_stmt_affected_rows(MYSQL_STMT *stmt) { return stmt->affectedRows; }

inline MYSQL_RES *mysql_stmt_result_metadata(MYSQL_STMT *stmt)
{
    if (!stmt->hasRow)
    {
        return nullptr;
    }
    auto *res = new MYSQL_RES();
    if (stmt->kind == 0)
    {
        MYSQL_FIELD f{};
        f.type = MYSQL_TYPE_LONGLONG;
        res->fields.push_back(f);
    }
    else if (stmt->kind == 1)
    {
        MYSQL_FIELD fBool{};   fBool.type = MYSQL_TYPE_TINY; fBool.length = 1;
        MYSQL_FIELD fInt{};    fInt.type = MYSQL_TYPE_LONGLONG;
        MYSQL_FIELD fDbl{};    fDbl.type = MYSQL_TYPE_DOUBLE;
        MYSQL_FIELD fTxt{};    fTxt.type = MYSQL_TYPE_STRING; fTxt.charsetnr = 33;
        MYSQL_FIELD fBlob{};   fBlob.type = MYSQL_TYPE_BLOB; fBlob.charsetnr = 63;
        MYSQL_FIELD fNull{};   fNull.type = MYSQL_TYPE_STRING;
        res->fields = {fBool, fInt, fDbl, fTxt, fBlob, fNull};
    }
    else if (stmt->kind == 2)
    {
        MYSQL_FIELD fStr{}; fStr.type = MYSQL_TYPE_STRING;
        MYSQL_FIELD fInt{}; fInt.type = MYSQL_TYPE_LONGLONG;
        res->fields = {fStr, fStr, fInt, fInt, fInt};
    }
    else if (stmt->kind == 3)
    {
        MYSQL_FIELD fStr{}; fStr.type = MYSQL_TYPE_STRING;
        res->fields = {fStr, fStr, fStr, fStr, fStr, fStr};
    }
    return res;
}

inline int mysql_stmt_bind_result(MYSQL_STMT *stmt, MYSQL_BIND *binds)
{
    stmt->resultBinds = binds;
    return 0;
}

inline int mysql_stmt_store_result(MYSQL_STMT *) { return 0; }

inline int mysql_stmt_fetch(MYSQL_STMT *stmt)
{
    if (!stmt->hasRow || stmt->fetched)
    {
        return MYSQL_NO_DATA;
    }
    stmt->fetched = true;
    auto writeInt = [&](size_t idx, int64_t val)
    {
        if (stmt->resultBinds && stmt->resultBinds[idx].buffer)
        {
            std::memcpy(stmt->resultBinds[idx].buffer, &val, sizeof(val));
            if (stmt->resultBinds[idx].is_null) { *stmt->resultBinds[idx].is_null = false; }
        }
    };
    auto writeDbl = [&](size_t idx, double val)
    {
        if (stmt->resultBinds && stmt->resultBinds[idx].buffer)
        {
            std::memcpy(stmt->resultBinds[idx].buffer, &val, sizeof(val));
            if (stmt->resultBinds[idx].is_null) { *stmt->resultBinds[idx].is_null = false; }
        }
    };
    auto writeStr = [&](size_t idx, const std::string &val)
    {
        if (stmt->resultBinds && stmt->resultBinds[idx].buffer)
        {
            const size_t n = std::min<size_t>(val.size(), stmt->resultBinds[idx].buffer_length);
            std::memcpy(stmt->resultBinds[idx].buffer, val.data(), n);
            if (stmt->resultBinds[idx].length) { *stmt->resultBinds[idx].length = static_cast<unsigned long>(val.size()); }
            if (stmt->resultBinds[idx].is_null) { *stmt->resultBinds[idx].is_null = false; }
        }
    };

    if (stmt->kind == 0)
    {
        writeInt(0, 88);
    }
    else if (stmt->kind == 1)
    {
        writeInt(0, 1);
        writeInt(1, 42);
        writeDbl(2, 3.5);
        writeStr(3, std::string(300, 'x')); // triggers MYSQL_DATA_TRUNCATED re-fetch path
        writeStr(4, std::string("\xAA\xBB", 2));
        if (stmt->resultBinds && stmt->resultBinds[5].is_null) { *stmt->resultBinds[5].is_null = true; }
        return MYSQL_DATA_TRUNCATED;
    }
    else if (stmt->kind == 2)
    {
        writeStr(0, "id");
        writeStr(1, "BIGINT(20)");
        writeInt(2, 1);
        writeInt(3, 1);
        writeInt(4, 1);
    }
    else if (stmt->kind == 3)
    {
        writeStr(0, "fk_1");
        writeStr(1, "parents");
        writeStr(2, "CASCADE");
        writeStr(3, "RESTRICT");
        writeStr(4, "parent_id");
        writeStr(5, "id");
    }
    return 0;
}

inline int mysql_stmt_fetch_column(MYSQL_STMT *, MYSQL_BIND *bind, unsigned int, unsigned long)
{
    if (bind && bind->buffer && bind->buffer_length >= 300)
    {
        std::memset(bind->buffer, 'x', 300);
    }
    return 0;
}
inline int mysql_stmt_free_result(MYSQL_STMT *) { return 0; }
inline int mysql_stmt_reset(MYSQL_STMT *stmt)
{
    stmt->fetched = false;
    return 0;
}
inline int mysql_stmt_close(MYSQL_STMT *stmt)
{
    delete stmt;
    return 0;
}
inline unsigned int mysql_stmt_errno(MYSQL_STMT *stmt) { return stmt ? stmt->errNo : 0; }
inline const char *mysql_stmt_sqlstate(MYSQL_STMT *stmt) { return stmt ? stmt->sqlState.c_str() : ""; }
inline const char *mysql_stmt_error(MYSQL_STMT *stmt) { return stmt ? stmt->errMsg.c_str() : ""; }
