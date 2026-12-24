#include "taskforge/migrate.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace taskforge {
namespace {

// Arbitrary, but must stay the same in every version of TaskForge.
constexpr std::int64_t migration_lock_id = 7'305'829'114'002;

std::string label(int version, const std::string& name) {
    return "migration " + std::to_string(version) + " (" + name + ")";
}

void check_numbering(std::span<const Migration> migrations) {
    for (std::size_t i = 0; i < migrations.size(); ++i) {
        if (migrations[i].version != static_cast<int>(i) + 1) {
            throw MigrationError("migrations must be numbered 1, 2, 3 and so on");
        }
    }
}

// Compares the database's history with ours and returns how many are applied.
std::size_t check_history(pqxx::work& tx, std::span<const Migration> migrations) {
    const auto rows = tx.exec("SELECT version, name, checksum FROM schema_migrations ORDER BY version");
    std::size_t applied = 0;
    for (const auto& row : rows) {
        const auto version = row[0].as<int>();
        const auto name = row[1].as<std::string>();
        if (applied >= migrations.size()) {
            throw MigrationError("the database has " + label(version, name) +
                                 ", which this version of TaskForge does not know");
        }
        const Migration& expected = migrations[applied];
        const auto checksum =
            tx.exec("SELECT md5($1)", pqxx::params{expected.sql}).one_field().as<std::string>();
        if (version != expected.version || row[2].as<std::string>() != checksum) {
            throw MigrationError(label(version, name) +
                                 " was changed after it was applied; add a new migration instead");
        }
        ++applied;
    }
    return applied;
}

// Applies the next missing migration, or returns nothing if there is none.
std::optional<Migration> apply_next(pqxx::connection& connection,
                                    std::span<const Migration> migrations) {
    pqxx::work tx(connection);

    // Held until this transaction ends. A second process waits here, then sees
    // the first one's committed work, because each statement under READ
    // COMMITTED takes a new snapshot.
    tx.exec("SELECT pg_advisory_xact_lock($1)", pqxx::params{migration_lock_id});

    if (tx.exec("SELECT to_regclass('schema_migrations') IS NULL").one_field().as<bool>()) {
        tx.exec(R"(
            CREATE TABLE schema_migrations (
                version    INTEGER     PRIMARY KEY,
                name       TEXT        NOT NULL,
                checksum   TEXT        NOT NULL,
                applied_at TIMESTAMPTZ NOT NULL DEFAULT now()
            )
        )");
    }

    const std::size_t applied = check_history(tx, migrations);
    if (applied == migrations.size()) {
        tx.commit();
        return std::nullopt;
    }

    const Migration& next = migrations[applied];
    try {
        tx.exec(next.sql);
    } catch (const pqxx::sql_error& error) {
        throw MigrationError(label(next.version, next.name) +
                             " failed and was rolled back: " + error.what());
    }
    tx.exec("INSERT INTO schema_migrations (version, name, checksum) VALUES ($1, $2, md5($3))",
            pqxx::params{next.version, next.name, next.sql});
    tx.commit();
    return next;
}

}  // namespace

std::vector<Migration> migrate(pqxx::connection& connection,
                               std::span<const Migration> migrations) {
    check_numbering(migrations);

    std::vector<Migration> applied;
    while (auto migration = apply_next(connection, migrations)) {
        applied.push_back(std::move(*migration));
    }
    return applied;
}

}  // namespace taskforge
