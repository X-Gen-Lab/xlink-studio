#include "studio/services/transaction.hpp"
#include <array>
#include <map>
#include <sqlite3.h>
namespace studio {
// Big-endian blobs compare lexicographically over the full unsigned generation range.
void claim_generations(const Path& path, const std::map<std::string, uint64_t>& claims) {
    if (claims.empty())
        return;
    if (path.empty() || path == ":memory:")
        throw std::invalid_argument("persistent generation store required");
    if (!path.parent_path().empty())
        std::filesystem::create_directories(path.parent_path());
    sqlite3* raw{};
    auto name = path.u8string();
    auto rc = sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()), &raw,
                              SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    auto check = [&](bool ok) {
        if (!ok)
            throw std::runtime_error(raw ? sqlite3_errmsg(raw) : "cannot open generation store");
    };
    check(rc == SQLITE_OK);
    sqlite3_busy_timeout(raw, 3000);
    auto sql = [&](const char* s) {
        check(sqlite3_exec(raw, s, nullptr, nullptr, nullptr) == SQLITE_OK);
    };
    sql("PRAGMA synchronous=FULL");
    sql("BEGIN IMMEDIATE");
    sql("CREATE TABLE IF NOT EXISTS generations(namespace TEXT PRIMARY KEY,g BLOB NOT NULL)");
    sqlite3_stmt* statement{};
    check(sqlite3_prepare_v2(
              raw,
              "INSERT INTO generations VALUES(?,?) ON CONFLICT(namespace) DO UPDATE SET "
              "g=excluded.g WHERE length(g)=8 AND typeof(g)='blob' AND g<excluded.g",
              -1, &statement, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> owner(statement, sqlite3_finalize);
    for (auto& [key, generation] : claims) {
        std::array<unsigned char, 8> bytes{};
        for (unsigned i = 0; i < 8; ++i)
            bytes[7 - i] = uint8_t(generation >> (8 * i));
        check(sqlite3_bind_text(statement, 1, key.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
              sqlite3_bind_blob(statement, 2, bytes.data(), 8, SQLITE_TRANSIENT) == SQLITE_OK &&
              sqlite3_step(statement) == SQLITE_DONE);
        if (sqlite3_changes(raw) != 1)
            throw std::runtime_error("node or channel mapping generation already used or stale");
        check(sqlite3_reset(statement) == SQLITE_OK);
    }
    sql("COMMIT");
}
} // namespace studio
