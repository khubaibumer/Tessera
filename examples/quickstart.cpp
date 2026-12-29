// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

/// @file quickstart.cpp
/// @brief End-to-end Tessera quickstart: schema mapping, codecs, CRUD, joins, aggregates, and savepoints.

#include "tessera/tessera.hpp"

#include <iostream>
#include <optional>
#include <string>
#include <vector>

enum class Tier
{
    Free,
    Pro,
    Enterprise
};

TESSERA_ENUM_MAP(Tier,
                 {Tier::Free, "Free"},
                 {Tier::Pro, "Pro"},
                 {Tier::Enterprise, "Enterprise"})

struct Account
{
    int64_t id{};
    std::string email;
    std::string name;
    Tier tier{Tier::Free};
    std::optional<std::string> company;
};

struct Invoice
{
    int64_t id{};
    int64_t accountId{};
    double totalUsd{};
};

struct AccountInvoiceDTO
{
    std::string name;
    Tier tier{Tier::Free};
    std::optional<double> totalUsd;
};

TESSERA_TABLE(Account, "accounts",
              TESSERA_FIELD(&Account::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&Account::email, tessera::NOT_NULL, tessera::UNIQUE),
              TESSERA_FIELD(&Account::name, tessera::NOT_NULL),
              TESSERA_FIELD(&Account::tier, tessera::NOT_NULL, tessera::EnumTextCodec{}),
              TESSERA_FIELD(&Account::company))

TESSERA_TABLE(Invoice, "invoices",
              TESSERA_FIELD(&Invoice::id, tessera::PRIMARY_KEY, tessera::AUTOINCREMENT),
              TESSERA_FIELD(&Invoice::accountId, "account_id", tessera::NOT_NULL, tessera::INDEXED),
              TESSERA_FIELD(&Invoice::totalUsd, "total_usd", tessera::NOT_NULL))

TESSERA_CONSTRAINTS(Invoice,
                    TESSERA_FOREIGN_KEY(&Invoice::accountId, &Account::id, tessera::ReferentialAction::Cascade))

TESSERA_TABLE(AccountInvoiceDTO, "account_invoice_dto",
              TESSERA_FIELD(&AccountInvoiceDTO::name),
              TESSERA_FIELD(&AccountInvoiceDTO::tier),
              TESSERA_FIELD(&AccountInvoiceDTO::totalUsd))

int main()
{
    // Defaults to SqliteDriver — zero boilerplate!
    tessera::Database db(":memory:");
    db.Initialize<Account>();
    db.Initialize<Invoice>();

    auto accounts = db.Table<Account>();
    auto invoices = db.Table<Invoice>();

    Account alice{0, "alice@example.com", "Alice", Tier::Enterprise, "Acme Corp"};
    Account bob{0, "bob@example.com", "Bob", Tier::Pro, std::nullopt};

    // Transactional batch with nested savepoint rollback
    db.MakeTransaction([&]
    {
        accounts.Stage(alice);
        accounts.Stage(bob);

        auto sp = db.ThisTransaction();
        accounts.Stage(Account{0, "temp@example.com", "Temporary", Tier::Free, std::nullopt});
        sp.Rollback(); // rolls back only the inner savepoint
    });

    invoices.Write(Invoice{0, alice.id, 499.0});
    invoices.Write(Invoice{0, alice.id, 250.0});

    // LEFT JOIN + WHERE + ORDER BY + DTO projection preserving EnumTextCodec
    const auto report = db.LeftJoin(&Account::id, &Invoice::accountId)
                            .OrderBy(&Account::name)
                            .Select(&Account::name, &Account::tier, &Invoice::totalUsd)
                            .As<AccountInvoiceDTO>();

    for (const auto &row : report)
    {
        std::cout << row.name << " | total="
                  << (row.totalUsd ? std::to_string(*row.totalUsd) : "none") << "\n";
    }

    const auto revenue = invoices.Sum(&Invoice::totalUsd).value_or(0.0);
    std::cout << "Total invoiced: $" << revenue << "\n";
    return 0;
}
