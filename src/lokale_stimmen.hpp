#pragma once
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <vector>
#include <sqlite3.h>
#include "stimmen.hpp"

namespace stimmen {
namespace fs = std::filesystem;

inline std::optional<Voice> inspect(const fs::path& model, const std::wstring& label) {
    std::error_code ec;
    const fs::path config(model.wstring() + L".json");
    if (!fs::is_regular_file(model, ec) || fs::file_size(config, ec) > 4 * 1024 * 1024 || ec) return {};
    std::ifstream input(config, std::ios::binary);
    if (!input) return {};
    std::string json((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    sqlite3* db = nullptr;
    auto code = sqlite3_open(":memory:", &db);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection(db, sqlite3_close);
    if (code != SQLITE_OK) return {};
    const char* sql = "SELECT lower(substr(coalesce(nullif(json_extract(?1,'$.language.code'),''),"
                      "json_extract(?1,'$.espeak.voice')),1,2)),json_extract(?1,'$.audio.sample_rate')";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) != SQLITE_OK) return {};
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(statement, sqlite3_finalize);
    if (sqlite3_bind_text(statement, 1, json.data(), static_cast<int>(json.size()), SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(statement) != SQLITE_ROW || sqlite3_column_type(statement,0) != SQLITE_TEXT ||
        sqlite3_column_type(statement,1) != SQLITE_INTEGER) return {};
    const std::string language(reinterpret_cast<const char*>(sqlite3_column_text(statement,0)));
    auto rate = sqlite3_column_int64(statement,1);
    if ((language != "de" && language != "en") || rate < 8000 || rate > 96000) return {};
    return Voice{L"piper:" + label, label + L" (lokal)", model.wstring(), static_cast<uint32_t>(rate),
                 voice_variant::Style::original, language == "en"};
}

inline std::vector<Voice> catalog(const fs::path& folder, bool english) {
    std::vector<Voice> result;
    for (const auto& voice : choices) if (voice.english == english) result.push_back(voice);
    std::error_code ec;
    auto local = folder / (english ? L"en" : L"de");
    for (fs::directory_iterator it(local, ec), end; it != end && !ec; it.increment(ec)) {
        auto label = it->path().filename().wstring();
        if (label.empty() || label.front() == L'.') continue;
        auto voice = inspect(it->path() / L"voice.onnx", label);
        if (voice && voice->english == english) result.push_back(*voice);
    }
    return result;
}
}
