#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "sqlite3.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace {
// TS3 3.6.x: connected here, switched here (appears/stays), moved here (appears/stays).
constexpr std::array<unsigned,5> events{16658, 16913, 16914, 17169, 17170};

struct Statement {
    sqlite3_stmt* value = nullptr;
    Statement(sqlite3* db, const char* sql) {
        if (sqlite3_prepare_v2(db, sql, -1, &value, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db));
    }
    Statement(const Statement&) = delete;
    ~Statement() { sqlite3_finalize(value); }
    void bind(int index, const std::string& text) {
        if (sqlite3_bind_text(value, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT) != SQLITE_OK)
            throw std::runtime_error("SQL parameter error");
    }
    bool next() {
        int rc = sqlite3_step(value);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(value)));
        return rc == SQLITE_ROW;
    }
    std::string text(int column) {
        auto p = reinterpret_cast<const char*>(sqlite3_column_text(value, column));
        return p ? std::string(p, sqlite3_column_bytes(value, column)) : "";
    }
};

void exec(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}
std::string setting(sqlite3* db, const std::string& key) {
    Statement read(db, "SELECT value FROM Notifications WHERE key=?");
    read.bind(1,key);
    return read.next() ? read.text(0) : "";
}
void writeSetting(sqlite3* db, const std::string& key, const std::string& text) {
    Statement write(db,"INSERT OR REPLACE INTO Notifications(timestamp,key,value) VALUES(strftime('%s','now'),?,?)");
    write.bind(1,key); write.bind(2,text); write.next();
}

std::vector<std::string> tokens(const std::string& text) {
    std::vector<std::string> result;
    if (!text.empty()) {
        size_t start = 0, end;
        do {
            end = text.find(',', start);
            result.push_back(text.substr(start, end == std::string::npos ? end : end-start));
            start = end + 1;
        } while (end != std::string::npos);
    }
    return result;
}
bool isEvent(const std::string& token, unsigned id) {
    auto a = token.find_first_not_of(" \t");
    if (a == std::string::npos) return false;
    const char* stop = token.data() + token.find_last_not_of(" \t") + 1;
    unsigned number = 0;
    auto parsed = std::from_chars(token.data()+a, stop, number);
    return parsed.ec == std::errc{} && parsed.ptr == stop && number == id;
}
bool contains(const std::vector<std::string>& list, unsigned id) {
    return std::any_of(list.begin(),list.end(),[id](const auto& t) { return isEvent(t,id); });
}
std::string join(const std::vector<std::string>& list) {
    std::string text;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i) text += ',';
        text += list[i];
    }
    return text;
}

void update(const fs::path& profile) {
    sqlite3* raw = nullptr;
    int rc = sqlite3_open_v2((profile/"settings.db").u8string().c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> connection(raw,sqlite3_close);
    if (rc != SQLITE_OK) throw std::runtime_error("TS3 settings.db could not be opened.");
    sqlite3_busy_timeout(raw,5000);
    exec(raw,"BEGIN IMMEDIATE");
    // Validate the client schema before adding anything to a new TS3 profile.
    exec(raw,"SELECT key,value FROM Application LIMIT 0");
    exec(raw,"CREATE TABLE IF NOT EXISTS Notifications(timestamp INTEGER UNSIGNED NOT NULL,key VARCHAR NOT NULL UNIQUE,value VARCHAR)");
    exec(raw,"CREATE TABLE IF NOT EXISTS kanalansage_sound_state(pack TEXT PRIMARY KEY NOT NULL,added TEXT NOT NULL)");

    wchar_t preference[512]{};
    GetPrivateProfileStringW(L"Meldungen",L"Paket",L"*",preference,512,(profile/L"kanalansage-namen.ini").c_str());
    std::wstring mode(preference);
    std::string pack;
    if (mode == L"*") {
        pack = setting(raw,"SoundPack");
        if (pack.empty()) pack = "default";
    } else if (mode.rfind(L"pack/",0)==0 && mode.size()>5) {
        pack = fs::path(mode.substr(5)).u8string();
    } else if (mode != L"!") throw std::runtime_error("Unknown sound pack selection.");
    if (pack.find_first_of("/\\") != std::string::npos) throw std::runtime_error("Invalid sound pack key.");

    std::vector<std::pair<std::string,std::string>> previous;
    Statement read(raw,"SELECT pack,added FROM kanalansage_sound_state");
    while (read.next()) previous.emplace_back(read.text(0),read.text(1));
    std::vector<std::string> owned;
    for (const auto& entry : previous) {
        const auto added = tokens(entry.second);
        if (entry.first == pack) { owned = added; continue; }
        auto key = entry.first + "/Disabled";
        const auto before = setting(raw,key);
        auto list = tokens(before);
        for (auto id : events) if (contains(added,id))
            list.erase(std::remove_if(list.begin(),list.end(),[id](const auto& t){ return isEvent(t,id); }),list.end());
        const auto after = join(list);
        if (after != before) writeSetting(raw,key,after);
        Statement remove(raw,"DELETE FROM kanalansage_sound_state WHERE pack=?");
        remove.bind(1,entry.first); remove.next();
    }
    if (!pack.empty() && pack != "nosounds") {
        auto key = pack + "/Disabled";
        const auto before = setting(raw,key);
        auto list = tokens(before);
        for (auto id : events) {
            if (contains(list,id)) continue;
            list.push_back(std::to_string(id));
            if (!contains(owned,id)) owned.push_back(std::to_string(id));
        }
        const auto after = join(list);
        if (after != before) {
            writeSetting(raw,key,after);
            Statement remember(raw,"INSERT OR REPLACE INTO kanalansage_sound_state(pack,added) VALUES(?,?)");
            remember.bind(1,pack); remember.bind(2,join(owned)); remember.next();
        }
    }
    // TS3 flags and ownership commit together. Closing an uncommitted database rolls back.
    exec(raw,"COMMIT");
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    wchar_t* end = nullptr;
    auto number = std::wcstoull(argv[2], &end, 10);
    if (!number || !end || *end) return 2;
    HANDLE parent = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(number));
    if (WaitForSingleObject(parent,INFINITE) != WAIT_OBJECT_0) return 3;
    CloseHandle(parent);
    const fs::path profile = fs::path(argv[1]).parent_path();
    const auto errorLog = profile/L"kanalansage-meldungen.log";
    try {
        update(profile);
        std::error_code ec;
        fs::remove(errorLog,ec);
        return 0;
    } catch (const std::exception& e) {
        std::ofstream(errorLog) << "Kanalansage: " << e.what() << '\n';
        return 1;
    }
}
