#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include "ts3_functions.h"
#include "dialog.h"
#include "rufnamen.hpp"
#include "stimmen.hpp"
#include "lokale_stimmen.hpp"
#include "voice_variant.hpp"

extern "C" IMAGE_DOS_HEADER __ImageBase;
#define TS_EXPORT extern "C" __declspec(dllexport)
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {
TS3Functions ts{};
fs::path resources, scratch, namesFile;
HANDLE stopEvent = nullptr;
std::thread speaker;
std::mutex queueMutex;
std::condition_variable queueChanged;
bool running = false;

struct Announcement {
    uint64 server;
    uint64 channel;
    std::string name;
    stimmen::Voice voice;
    bool departed;
};
std::deque<Announcement> pending;

// Use the system brushes only in high-contrast mode. The brushes are owned by the DLL.
HBRUSH panelBrush = nullptr, fieldBrush = nullptr;
bool darkDialog(HWND window, UINT msg, WPARAM wParam, INT_PTR& result) {
    if (!panelBrush || !fieldBrush) return false;
    if (msg == WM_INITDIALOG) {
        HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON)) return false;
        SetPropW(window,L"Kanalansage.Dunkel",reinterpret_cast<HANDLE>(1));
        BOOL enabled = TRUE;
        DwmSetWindowAttribute(window,20,&enabled,sizeof(enabled));
        for (auto child = GetWindow(window,GW_CHILD); child; child = GetWindow(child,GW_HWNDNEXT))
            SetWindowTheme(child,L"DarkMode_Explorer",nullptr);
    }
    if (!GetPropW(window,L"Kanalansage.Dunkel")) return false;
    if (msg == WM_CTLCOLORDLG) { result = reinterpret_cast<INT_PTR>(panelBrush); return true; }
    if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORBTN) {
        auto dc = reinterpret_cast<HDC>(wParam);
        bool field = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
        SetTextColor(dc,RGB(236,241,253));
        SetBkColor(dc,field ? RGB(23,30,46) : RGB(34,42,60));
        result = reinterpret_cast<INT_PTR>(field ? fieldBrush : panelBrush);
        return true;
    }
    return false;
}

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

void logError(const char* message, uint64 server = 0) {
    ts.logMessage(message, LogLevel_ERROR, "Kanalansage", server);
}

uint64 currentChannel(uint64 server, anyID& self) {
    int status = 0;
    uint64 channel = 0;
    if (!server || ts.getConnectionStatus(server, &status) || status != STATUS_CONNECTION_ESTABLISHED ||
        ts.getClientID(server, &self) || ts.getChannelOfClient(server, self, &channel)) return 0;
    return channel;
}

// Keep one line of real text. Piper receives it on stdin, never as a command.
std::string spokenName(const char* utf8) {
    if (!utf8) return {};
    std::string name(utf8);
    for (char& c : name) {
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    }
    size_t start = name.find_first_not_of(' ');
    if (start == std::string::npos) return {};
    name = name.substr(start, name.find_last_not_of(' ') - start + 1);
    if (name.size() > 256 || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            name.data(), static_cast<int>(name.size()), nullptr, 0)) return {};
    // Piper supports inline phoneme markup. Treat square brackets in names as punctuation.
    for (char& c : name) if (c == '[' || c == ']') c = ' ';
    return rufnamen::trim(name);
}

std::string clientValue(uint64 server, anyID client, size_t key) {
    char* value = nullptr;
    if (ts.getClientVariableAsString(server, client, key, &value) || !value) return {};
    std::string copy(value);
    ts.freeMemory(value);
    return copy;
}

std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), value.size(), nullptr, 0);
    if (!count) return {};
    std::wstring result(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), value.size(), result.data(), count);
    return result;
}

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), value.size(), nullptr, 0, nullptr, nullptr);
    if (!count) return {};
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), value.size(), result.data(), count, nullptr, nullptr);
    return result;
}

// INI keys are case-insensitive. Encode each byte of a case-sensitive TS UID.
std::wstring identityKey(const std::string& uid) {
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring key;
    for (unsigned char c : uid) {
        key.push_back(digits[c >> 4]);
        key.push_back(digits[c & 15]);
    }
    return key;
}

bool saveSetting(const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    if (!key || !*key || namesFile.empty()) return false;
    // Windows profile functions preserve Unicode if a new file has a UTF-16 BOM.
    Handle file;
    file.value = CreateFileW(namesFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.value != INVALID_HANDLE_VALUE) {
        const wchar_t bom = 0xfeff;
        DWORD written = 0;
        if (!WriteFile(file.value, &bom, sizeof(bom), &written, nullptr) || written != sizeof(bom)) return false;
        file.close();
    } else if (GetLastError() != ERROR_FILE_EXISTS) return false;
    return WritePrivateProfileStringW(section, key, value, namesFile.c_str()) != FALSE;
}

bool saveAlias(const std::wstring& key, const std::wstring& alias) {
    // Wrap the literal name so Windows' INI quote trimming preserves it exactly.
    const auto stored = L"@" + alias;
    return saveSetting(L"Personen", key.c_str(), alias.empty() ? nullptr : stored.c_str());
}

std::wstring readAlias(const std::wstring& key) {
    if (key.empty() || namesFile.empty()) return {};
    wchar_t result[256]{};
    GetPrivateProfileStringW(L"Personen", key.c_str(), L"", result, 256, namesFile.c_str());
    return result[0] == L'@' ? result + 1 : L"";
}

struct PersonName {
    std::string nickname, automatic;
    std::wstring key, alias;
    std::string selected() const {
        auto local = utf8(alias);
        auto chosen = spokenName(local.c_str());
        return chosen.empty() ? automatic : chosen;
    }
};

PersonName personName(uint64 server, anyID client) {
    PersonName person;
    person.nickname = clientValue(server, client, CLIENT_NICKNAME);
    person.automatic = spokenName(rufnamen::automatic(person.nickname).c_str());
    person.key = identityKey(clientValue(server, client, CLIENT_UNIQUE_IDENTIFIER));
    person.alias = readAlias(person.key);
    return person;
}

INT_PTR CALLBACK editName(HWND window, UINT msg, WPARAM wParam, LPARAM lParam) {
    INT_PTR color = 0;
    if (darkDialog(window,msg,wParam,color)) return color;
    if (msg == WM_INITDIALOG) {
        auto person = reinterpret_cast<PersonName*>(lParam);
        SetWindowLongPtrW(window, DWLP_USER, lParam);
        SetDlgItemTextW(window, ID_SPIELER, wide(person->nickname).c_str());
        SetDlgItemTextW(window, ID_AUTOMATISCH, (L"Automatisch: " + wide(person->automatic)).c_str());
        SetDlgItemTextW(window, ID_RUFNAME, person->alias.c_str());
        SendDlgItemMessageW(window, ID_RUFNAME, EM_SETLIMITTEXT, 64, 0);
        SetFocus(GetDlgItem(window, ID_RUFNAME));
        SendDlgItemMessageW(window, ID_RUFNAME, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) { EndDialog(window, IDCANCEL); return TRUE; }
    if (LOWORD(wParam) != IDOK) return FALSE;
    auto person = reinterpret_cast<PersonName*>(GetWindowLongPtrW(window, DWLP_USER));
    wchar_t text[65]{};
    GetDlgItemTextW(window, ID_RUFNAME, text, 65);
    auto raw = rufnamen::trim(utf8(text));
    auto name = spokenName(raw.c_str());
    if (!raw.empty() && name.empty()) {
        MessageBoxW(window, L"Bitte gib einen aussprechbaren Namen ein.", L"Kanalansage", MB_OK);
        return TRUE;
    }
    if (!saveAlias(person->key, wide(name))) {
        MessageBoxW(window, L"Der Rufname konnte im TS-Profil nicht gespeichert werden.", L"Kanalansage", MB_ICONERROR);
        return TRUE;
    }
    EndDialog(window, IDOK);
    return TRUE;
}

std::wstring option(const wchar_t* key, const wchar_t* fallback) {
    wchar_t result[512]{};
    GetPrivateProfileStringW(L"Ansage", key, fallback, result, 512, namesFile.c_str());
    return result;
}

fs::path voicesFolder() { return namesFile.parent_path() / L"kanalansage-stimmen"; }

stimmen::Voice selectedVoice(bool english) {
    const auto id = option(english ? L"StimmeEN" : L"Stimme", english ? L"ljspeech" : L"karlsson");
    for (const auto& voice : stimmen::choices)
        if (voice.english == english && voice.id == id) return voice;
    for (const auto& voice : stimmen::catalog(voicesFolder(), english))
        if (voice.id == id) return voice;
    return english ? stimmen::choices.back() : stimmen::choices.front();
}

bool enqueue(uint64 server, uint64 channel, std::string name, const stimmen::Voice* preview = nullptr,
             bool departed = false) {
    if (name.empty()) return false;
    auto voice = preview ? *preview : selectedVoice(option(L"Sprache", L"de") == L"en");
    std::lock_guard lock(queueMutex);
    if (!running || pending.size() >= 24) return false;
    pending.push_back({server, channel, std::move(name), std::move(voice), departed});
    queueChanged.notify_one();
    return true;
}

struct VoiceDialog {
    uint64 server;
    bool english;
    std::vector<stimmen::Voice> voices;
};

void populatePicker(HWND window, VoiceDialog& state, const std::wstring& chosen) {
    HWND list = GetDlgItem(window, ID_STIMME_LISTE);
    SendMessageW(list, CB_RESETCONTENT, 0, 0);
    state.voices = stimmen::catalog(voicesFolder(), state.english);
    int active = 0;
    for (const auto& voice : state.voices) {
        auto row = SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(voice.label.c_str()));
        if (row >= 0 && voice.id == chosen) active = static_cast<int>(row);
    }
    SendMessageW(list, CB_SETCURSEL, active, 0);
    SendDlgItemMessageW(window, ID_SPRACHE, CB_SETCURSEL, state.english ? 1 : 0, 0);
}

DWORD render(const std::string& line, const fs::path& wav, const stimmen::Voice& voice);

void importVoice(HWND window, VoiceDialog& state) {
    std::array<wchar_t,32768> selected{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"Piper-Stimme (*.onnx)\0*.onnx\0\0";
    dialog.lpstrFile = selected.data();
    dialog.nMaxFile = selected.size();
    dialog.lpstrTitle = L"Piper-Stimme auswählen (.onnx mit .onnx.json)";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) return;
    fs::path stage;
    fs::path testWav;
    try {
        fs::path source(selected.data());
        const auto label = source.stem().wstring();
        auto voice = stimmen::inspect(source,label);
        if (!voice || label.empty() || label.front() == L'.')
            throw std::runtime_error("Deutsch oder Englisch erforderlich. Liegt die passende .onnx.json neben dem Modell?");
        auto parent = voicesFolder() / (voice->english ? L"en" : L"de");
        fs::create_directories(parent);
        auto target = parent / label;
        if (fs::exists(target)) throw std::runtime_error("Eine Stimme dieses Namens ist bereits importiert.");
        GUID guid{};
        wchar_t id[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,id,40)) throw std::runtime_error("Importordner fehlt.");
        auto candidate = parent / (std::wstring(L".import-") + id);
        if (!fs::create_directory(candidate)) throw std::runtime_error("Importordner belegt.");
        stage = candidate;
        auto model = stage / L"voice.onnx";
        fs::copy_file(source,model);
        fs::copy_file(fs::path(source.wstring()+L".json"), stage/L"voice.onnx.json");
        voice->model = model.wstring();
        testWav = scratch / (std::wstring(id) + L".wav");
        SetDlgItemTextW(window, ID_STIMME_STATUS, L"Stimme wird mit Piper geprüft …");
        UpdateWindow(window);
        if (!render(voice->english ? "Max joined.\n" : "Max ist da.\n", testWav, *voice))
            throw std::runtime_error("Piper konnte mit dieser Stimme keine Sprache erzeugen.");
        fs::rename(stage,target);
        stage.clear();
        state.english = voice->english;
        populatePicker(window,state,voice->id);
        SetDlgItemTextW(window,ID_STIMME_STATUS,L"Stimme importiert. Zum Übernehmen speichern.");
    } catch (const std::exception& e) {
        auto message = wide(e.what());
        MessageBoxW(window,message.empty() ? L"Die Stimme konnte nicht importiert werden." : message.c_str(),
                    L"Stimmenimport",MB_ICONERROR);
    }
    std::error_code ec;
    if (!stage.empty()) fs::remove_all(stage,ec);
    if (!testWav.empty()) fs::remove(testWav,ec);
}

INT_PTR CALLBACK chooseVoice(HWND window, UINT msg, WPARAM wParam, LPARAM lParam) {
    INT_PTR color = 0;
    if (darkDialog(window,msg,wParam,color)) return color;
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(window, DWLP_USER, lParam);
        auto& state = *reinterpret_cast<VoiceDialog*>(lParam);
        for (auto title : {L"Deutsch", L"Englisch"})
            SendDlgItemMessageW(window,ID_SPRACHE,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(title));
        populatePicker(window,state,selectedVoice(state.english).id);
        CheckDlgButton(window, ID_ABGANG, option(L"Abgang",L"0") == L"1" ? BST_CHECKED : BST_UNCHECKED);
        anyID self = 0;
        bool connected = currentChannel(state.server,self) != 0;
        EnableWindow(GetDlgItem(window,ID_STIMME_PROBE),connected);
        SetDlgItemTextW(window,ID_STIMME_STATUS,connected ? L"" : L"Für die Hörprobe mit TS verbinden.");
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    auto action = LOWORD(wParam);
    if (action == IDCANCEL) { EndDialog(window,IDCANCEL); return TRUE; }
    auto& state = *reinterpret_cast<VoiceDialog*>(GetWindowLongPtrW(window,DWLP_USER));
    if (action == ID_SPRACHE && HIWORD(wParam) == CBN_SELCHANGE) {
        state.english = SendDlgItemMessageW(window,ID_SPRACHE,CB_GETCURSEL,0,0) == 1;
        populatePicker(window,state,selectedVoice(state.english).id);
        return TRUE;
    }
    if (action == ID_PIPER_IMPORT) { importVoice(window,state); return TRUE; }
    if (action != IDOK && action != ID_STIMME_PROBE) return FALSE;
    auto row = SendDlgItemMessageW(window,ID_STIMME_LISTE,CB_GETCURSEL,0,0);
    if (row < 0 || static_cast<size_t>(row) >= state.voices.size()) return TRUE;
    const auto& voice = state.voices[row];
    if (action == ID_STIMME_PROBE) {
        anyID self = 0;
        auto channel = currentChannel(state.server,self);
        bool queued = channel && enqueue(state.server,channel,"Kevin",&voice);
        SetDlgItemTextW(window,ID_STIMME_STATUS,queued ? L"Hörprobe angefordert." : L"Hörprobe gerade nicht verfügbar.");
    } else if (saveSetting(L"Ansage",state.english ? L"StimmeEN" : L"Stimme",voice.id.c_str()) &&
               saveSetting(L"Ansage",L"Sprache",state.english ? L"en" : L"de") &&
               saveSetting(L"Ansage",L"Abgang",IsDlgButtonChecked(window,ID_ABGANG)==BST_CHECKED ? L"1" : L"0")) {
        EndDialog(window,IDOK);
    } else SetDlgItemTextW(window,ID_STIMME_STATUS,L"Speichern im TS-Profil fehlgeschlagen.");
    return TRUE;
}

void openVoicePicker(uint64 server) {
    if (!server && ts.getCurrentServerConnectionHandlerID) server = ts.getCurrentServerConnectionHandlerID();
    VoiceDialog state{server, option(L"Sprache",L"de") == L"en", {}};
    if (DialogBoxParamW(reinterpret_cast<HMODULE>(&__ImageBase),MAKEINTRESOURCEW(ID_STIMME_DIALOG),
            GetActiveWindow(),chooseVoice,reinterpret_cast<LPARAM>(&state)) == -1)
        logError("Die Stimmenauswahl konnte nicht geöffnet werden.",server);
}

std::mutex rosterMutex;
std::map<uint64, std::map<anyID, PersonName>> rosters;

void loadRoster(uint64 server) {
    anyID self = 0;
    const auto channel = currentChannel(server,self);
    std::map<anyID, PersonName> people;
    anyID* ids = nullptr;
    if (channel && ts.getChannelClientList && !ts.getChannelClientList(server,channel,&ids) && ids) {
        for (auto id = ids; *id; ++id) if (*id != self) people[*id] = personName(server,*id);
        ts.freeMemory(ids);
    }
    std::lock_guard lock(rosterMutex);
    rosters[server] = std::move(people);
}

void onMove(uint64 server, anyID client, uint64 from, uint64 to) {
    if (from == to) return;
    anyID self = 0;
    const auto channel = currentChannel(server,self);
    if (!channel) return;
    if (client == self) { loadRoster(server); return; }
    if (to == channel) {
        auto person = personName(server,client);
        {
            std::lock_guard lock(rosterMutex);
            rosters[server][client] = person;
        }
        enqueue(server,channel,person.selected());
    } else if (from == channel) {
        PersonName person;
        {
            std::lock_guard lock(rosterMutex);
            auto& others = rosters[server];
            auto found = others.find(client);
            if (found == others.end()) return;
            person = std::move(found->second);
            others.erase(found);
        }
        if (option(L"Abgang",L"0") == L"1") {
            person.alias = readAlias(person.key);
            enqueue(server,channel,person.selected(),nullptr,true);
        }
    }
}

struct Pack { std::wstring key, label; };

void addPacks(std::vector<Pack>& packs, const fs::path& folder) {
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; it != end && !ec; it.increment(ec)) {
        const auto key = L"pack/" + it->path().filename().wstring();
        const auto ini = it->path() / L"settings.ini";
        if (!fs::is_regular_file(ini, ec)) { ec.clear(); continue; }
        if (std::any_of(packs.begin(), packs.end(), [&](const Pack& p){return p.key == key;})) continue;
        wchar_t label[256]{};
        GetPrivateProfileStringW(L"info", L"name", L"", label, 256, ini.c_str());
        packs.push_back({key, *label ? std::wstring(label) : it->path().filename().wstring()});
    }
}

INT_PTR CALLBACK editNotifications(HWND window, UINT msg, WPARAM wParam, LPARAM lParam) {
    INT_PTR color = 0;
    if (darkDialog(window,msg,wParam,color)) return color;
    if (msg == WM_INITDIALOG) {
        auto& packs = *reinterpret_cast<std::vector<Pack>*>(lParam);
        SetWindowLongPtrW(window, DWLP_USER, lParam);
        wchar_t current[512]{};
        GetPrivateProfileStringW(L"Meldungen", L"Paket", L"*", current, 512, namesFile.c_str());
        if (std::wstring_view(current).rfind(L"pack/",0)==0 &&
            std::none_of(packs.begin(),packs.end(),[&](const Pack& p){return p.key==current;}))
            packs.push_back({current, current+5});
        HWND list = GetDlgItem(window, ID_MELDUNGEN_PAKET);
        for (size_t i=0; i<packs.size(); ++i) {
            auto row = SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(packs[i].label.c_str()));
            if (row < 0) continue;
            SendMessageW(list, CB_SETITEMDATA, row, i);
            if (!i || packs[i].key == current) SendMessageW(list, CB_SETCURSEL, row, 0);
        }
        const bool active = std::wstring_view(current) != L"!";
        CheckDlgButton(window, ID_MELDUNGEN_AKTIV, active ? BST_CHECKED : BST_UNCHECKED);
        EnableWindow(list, active);
        std::error_code ec;
        const bool failed = fs::is_regular_file(namesFile.parent_path()/L"kanalansage-meldungen.log",ec);
        SetDlgItemTextW(window, ID_MELDUNGEN_STATUS, failed
            ? L"Letzter Versuch fehlgeschlagen. Details stehen in kanalansage-meldungen.log im TS3-Profil. Beim Beenden wird es erneut versucht."
            : L"Wirksam nach vollständigem Beenden und erneutem Start von TS3. Haken hier entfernen, um die Änderungen des Add-ons zurückzunehmen.");
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    switch (LOWORD(wParam)) {
        case ID_MELDUNGEN_AKTIV:
            EnableWindow(GetDlgItem(window, ID_MELDUNGEN_PAKET), IsDlgButtonChecked(window,ID_MELDUNGEN_AKTIV)==BST_CHECKED);
            return TRUE;
        case IDCANCEL: EndDialog(window,IDCANCEL); return TRUE;
        case IDOK: {
            const auto& packs = *reinterpret_cast<std::vector<Pack>*>(GetWindowLongPtrW(window,DWLP_USER));
            const wchar_t* choice = L"!";
            if (IsDlgButtonChecked(window,ID_MELDUNGEN_AKTIV)==BST_CHECKED) {
                auto row = SendDlgItemMessageW(window,ID_MELDUNGEN_PAKET,CB_GETCURSEL,0,0);
                auto index = SendDlgItemMessageW(window,ID_MELDUNGEN_PAKET,CB_GETITEMDATA,row,0);
                if (row == CB_ERR || index < 0 || static_cast<size_t>(index) >= packs.size()) return TRUE;
                choice = packs[index].key.c_str();
            }
            if (saveSetting(L"Meldungen",L"Paket",choice)) EndDialog(window,IDOK);
            else SetDlgItemTextW(window,ID_MELDUNGEN_STATUS,L"Einstellung konnte im TS3-Profil nicht gespeichert werden.");
            return TRUE;
        }
    }
    return FALSE;
}

void openNotifications() {
    std::vector<Pack> packs{{L"*", L"TS3-Standard aus den Optionen"}};
    addPacks(packs,namesFile.parent_path()/L"sound");
    std::array<char,32768> app{};
    if (ts.getAppPath) ts.getAppPath(app.data(),app.size());
    if (app[0]) addPacks(packs,fs::u8path(app.data())/L"sound");
    if (DialogBoxParamW(reinterpret_cast<HMODULE>(&__ImageBase),MAKEINTRESOURCEW(ID_MELDUNGEN_DIALOG),
            GetActiveWindow(),editNotifications,reinterpret_cast<LPARAM>(&packs)) == -1)
        logError("Der Dialog fuer TeamSpeak-Meldungen konnte nicht geoeffnet werden.");
}

// Each child receives only the explicitly listed handles.
class ChildHandles {
    std::vector<unsigned char> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
public:
    ChildHandles() = default;
    ChildHandles(const ChildHandles&) = delete;
    ~ChildHandles() { if (list) DeleteProcThreadAttributeList(list); }
    template <size_t N> LPPROC_THREAD_ATTRIBUTE_LIST make(std::array<HANDLE,N>& handles) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage.resize(bytes);
        auto candidate = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(candidate, 1, 0, &bytes)) return nullptr;
        list = candidate;
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                handles.data(), sizeof(HANDLE) * handles.size(), nullptr, nullptr)) return nullptr;
        return list;
    }
};

bool scheduleNotifications() {
    if (namesFile.empty()) return false;
    Handle waitHandle;
    if (!DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),
                         &waitHandle.value,SYNCHRONIZE,TRUE,0)) return false;
    std::array<HANDLE,1> handles{waitHandle.value};
    ChildHandles attributes;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attributes.make(handles);
    if (!si.lpAttributeList) return false;
    // Pass the INI path (never a trailing backslash) and a wait-only handle to this exact TS process.
    const auto exe = resources/L"meldungen.exe";
    auto args = L"meldungen.exe \"" + namesFile.wstring() + L"\" " +
                std::to_wstring(reinterpret_cast<uintptr_t>(waitHandle.value));
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(),args.data(),nullptr,nullptr,TRUE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,nullptr,resources.c_str(),&si.StartupInfo,&process)) return false;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    return true;
}

struct WaveHeader {
    char riff[4] = {'R','I','F','F'};
    uint32_t fileBytes = 0;
    char waveFmt[8] = {'W','A','V','E','f','m','t',' '};
    uint32_t fmtBytes = 16;
    uint16_t pcm = 1, channels = 1;
    uint32_t rate = 22050, bytesPerSecond = 44100;
    uint16_t blockAlign = 2, sampleBits = 16;
    char data[4] = {'d','a','t','a'};
    uint32_t dataBytes = 0;
};
static_assert(sizeof(WaveHeader) == 44);

DWORD render(const std::string& line, const fs::path& wav, const stimmen::Voice& voice) {
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle reader, writer, output, errors, child, mainThread;
    if (!CreatePipe(&reader.value, &writer.value, &inherit, 0) ||
        !SetHandleInformation(writer.value, HANDLE_FLAG_INHERIT, 0)) return 0;
    output.value = CreateFileW(wav.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    errors.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output.value == INVALID_HANDLE_VALUE || errors.value == INVALID_HANDLE_VALUE) return 0;
    WaveHeader header;
    header.rate = voice.sampleRate;
    header.bytesPerSecond = header.rate * header.blockAlign;
    DWORD written = 0;
    if (!WriteFile(output.value, &header, sizeof(header), &written, nullptr) || written != sizeof(header)) return 0;

    std::array<HANDLE,3> handles{reader.value, output.value, errors.value};
    ChildHandles attributes;
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = reader.value;
    si.StartupInfo.hStdOutput = output.value;
    si.StartupInfo.hStdError = errors.value;
    si.lpAttributeList = attributes.make(handles);
    if (!si.lpAttributeList) return 0;
    PROCESS_INFORMATION process{};
    std::wstring args = std::wstring(L"piper.exe --quiet --model \"") + voice.model +
                        L"\" --espeak_data espeak-ng-data --output_raw";
    if (!CreateProcessW((resources / L"piper.exe").c_str(), args.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, resources.c_str(),
            &si.StartupInfo, &process)) return 0;
    child.value = process.hProcess;
    mainThread.value = process.hThread;
    reader.close();
    const bool sent = WriteFile(writer.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr)
                      && written == line.size();
    writer.close();
    HANDLE waitFor[]{stopEvent, child.value};
    if (WaitForMultipleObjects(2, waitFor, FALSE, 30000) != WAIT_OBJECT_0 + 1) {
        TerminateProcess(child.value, 1);
        WaitForSingleObject(child.value, INFINITE);
        return 0;
    }
    DWORD code = 1;
    LARGE_INTEGER size{};
    if (!sent || !GetExitCodeProcess(child.value, &code) || code || !GetFileSizeEx(output.value, &size) ||
        size.QuadPart <= 44 || size.QuadPart > 16 * 1024 * 1024 || size.QuadPart % 2) return 0;
    header.dataBytes = static_cast<uint32_t>(size.QuadPart - 44);
    if (voice.style != voice_variant::Style::original) {
        LARGE_INTEGER start{};
        start.QuadPart = sizeof(header);
        std::vector<std::int16_t> pcm(header.dataBytes / sizeof(std::int16_t));
        DWORD bytes = 0;
        if (!SetFilePointerEx(output.value, start, nullptr, FILE_BEGIN) ||
            !ReadFile(output.value, pcm.data(), header.dataBytes, &bytes, nullptr) || bytes != header.dataBytes) return 0;
        voice_variant::convert(pcm, header.rate, voice.style);
        if (!SetFilePointerEx(output.value, start, nullptr, FILE_BEGIN) ||
            !WriteFile(output.value, pcm.data(), header.dataBytes, &bytes, nullptr) || bytes != header.dataBytes) return 0;
    }
    header.fileBytes = header.dataBytes + 36;
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(output.value, zero, nullptr, FILE_BEGIN) ||
        !WriteFile(output.value, &header, sizeof(header), &written, nullptr) || written != sizeof(header)) return 0;
    return 1 + static_cast<DWORD>(1000ULL * header.dataBytes / header.bytesPerSecond);
}

void speak(const Announcement& item) {
    anyID self = 0;
    if (currentChannel(item.server, self) != item.channel) return;
    auto wav = scratch / L"ansage.wav";
    if (item.departed && option(L"Abgang", L"0") != L"1") return;
    const char* phrase = item.voice.english ? (item.departed ? " left.\n" : " joined.\n")
                                          : (item.departed ? " hat den Kanal verlassen.\n" : " ist da.\n");
    DWORD duration = render(item.name + phrase, wav, item.voice);
    if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) return;
    if (!duration) {
        logError("Piper konnte keine Sprachdatei erzeugen.", item.server);
    } else if (currentChannel(item.server, self) == item.channel) {
        std::string path = wav.u8string();
        unsigned int error = ts.playWaveFile(item.server, path.c_str());
        if (error) logError("TeamSpeak konnte die Sprachdatei nicht auf dem Wiedergabegeraet abspielen.", item.server);
        else WaitForSingleObject(stopEvent, duration + 250);
    }
    DeleteFileW(wav.c_str());
}

void consume() {
    for (;;) {
        std::unique_lock lock(queueMutex);
        queueChanged.wait(lock, [] { return !running || !pending.empty(); });
        if (!running) return;
        auto item = std::move(pending.front());
        pending.pop_front();
        lock.unlock();
        try { speak(item); }
        catch (...) { logError("Fehler beim Erzeugen der Ansage.", item.server); }
    }
}

void releaseFiles() {
    if (panelBrush) { DeleteObject(panelBrush); panelBrush = nullptr; }
    if (fieldBrush) { DeleteObject(fieldBrush); fieldBrush = nullptr; }
    if (stopEvent) { CloseHandle(stopEvent); stopEvent = nullptr; }
    if (!scratch.empty()) {
        DeleteFileW((scratch / L"ansage.wav").c_str());
        RemoveDirectoryW(scratch.c_str());
        scratch.clear();
    }
}
} // namespace

TS_EXPORT const char* ts3plugin_name() { return "Kanalansage"; }
TS_EXPORT const char* ts3plugin_author() { return "Marco & Sam"; }
TS_EXPORT const char* ts3plugin_version() { return "0.7.0"; }
TS_EXPORT const char* ts3plugin_description() { return "Sagt an, wer deinen Sprachkanal betritt und auf Wunsch verlässt. Sprache, Stimme und Abgänge unter /kanalansage stimme einstellen. Für die Aussprache: Rechtsklick auf eine Person, Rufnamen festlegen und nach Gehör schreiben, etwa Maik für Mike. Mit Ansage anhören testen."; }
TS_EXPORT int ts3plugin_apiVersion() { return 26; }
TS_EXPORT const char* ts3plugin_commandKeyword() { return "kanalansage"; }
TS_EXPORT int ts3plugin_requestAutoload() { return 1; }
TS_EXPORT void ts3plugin_setFunctionPointers(const TS3Functions funcs) { ts = funcs; }
TS_EXPORT int ts3plugin_init() {
    try {
        std::array<char,32768> config{};
        ts.getConfigPath(config.data(), config.size());
        namesFile = config[0] ? fs::u8path(config.data()) / L"kanalansage-namen.ini" : fs::path{};
        std::array<wchar_t,32768> module{};
        DWORD length = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), module.data(), module.size());
        if (!length || length >= module.size()) throw std::runtime_error("plugin path");
        resources = fs::path(module.data()).parent_path() / L"kanalansage";
        for (auto file : {L"piper.exe", L"voice.onnx", L"voice.onnx.json", L"stimmen/karlsson.onnx",
                          L"stimmen/karlsson.onnx.json", L"stimmen/en_US-ljspeech-medium.onnx",
                          L"stimmen/en_US-ljspeech-medium.onnx.json", L"espeak-ng-data/phontab"})
            if (!fs::is_regular_file(resources / file)) throw std::runtime_error("resources");
        GUID guid{};
        wchar_t id[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) throw std::runtime_error("temp name");
        auto dir = fs::temp_directory_path() / (std::wstring(L"TS3-Kanalansage-") + id);
        if (!fs::create_directory(dir)) throw std::runtime_error("temp directory");
        scratch = dir;
        panelBrush = CreateSolidBrush(RGB(34,42,60));
        fieldBrush = CreateSolidBrush(RGB(23,30,46));
        stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent) throw std::runtime_error("stop event");
        uint64* servers = nullptr;
        if (ts.getServerConnectionHandlerList && !ts.getServerConnectionHandlerList(&servers) && servers) {
            for (auto s = servers; *s; ++s) loadRoster(*s);
            ts.freeMemory(servers);
        }
        std::lock_guard lock(queueMutex);
        running = true;
        speaker = std::thread(consume);
        return 0;
    } catch (...) {
        std::lock_guard lock(queueMutex);
        running = false;
        releaseFiles();
        logError("Start fehlgeschlagen. Sprachdateien im Ordner plugins/kanalansage und Windows-Temp-Ordner pruefen.");
        return 1;
    }
}
TS_EXPORT void ts3plugin_shutdown() {
    {
        std::lock_guard lock(queueMutex);
        running = false;
        pending.clear();
        if (stopEvent) SetEvent(stopEvent);
    }
    queueChanged.notify_all();
    if (speaker.joinable()) speaker.join();
    { std::lock_guard lock(rosterMutex); rosters.clear(); }
    try {
        if (!scheduleNotifications()) logError("TeamSpeak-Meldungen konnten nicht zum Speichern vorgemerkt werden.");
    } catch (...) { logError("Einrichten der TeamSpeak-Meldungen fehlgeschlagen."); }
    releaseFiles();
}
TS_EXPORT void ts3plugin_onClientMoveEvent(uint64 s, anyID c, uint64 from, uint64 to, int, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onClientMoveMovedEvent(uint64 s, anyID c, uint64 from, uint64 to, int,
                                               anyID, const char*, const char*, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onClientKickFromChannelEvent(uint64 s, anyID c, uint64 from, uint64 to, int,
                                                      anyID, const char*, const char*, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onConnectStatusChangeEvent(uint64 server, int status, unsigned int) {
    if (status == STATUS_CONNECTION_ESTABLISHED) { loadRoster(server); return; }
    if (status != STATUS_DISCONNECTED) return;
    { std::lock_guard lock(rosterMutex); rosters.erase(server); }
    std::lock_guard lock(queueMutex);
    pending.erase(std::remove_if(pending.begin(), pending.end(), [server](const Announcement& a) {
        return a.server == server;
    }), pending.end());
}
TS_EXPORT void ts3plugin_onClientMoveTimeoutEvent(uint64 s, anyID c, uint64 from, uint64 to, int, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onClientKickFromServerEvent(uint64 s, anyID c, uint64 from, uint64 to, int,
                                                     anyID, const char*, const char*, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onClientBanFromServerEvent(uint64 s, anyID c, uint64 from, uint64 to, int,
                                                     anyID, const char*, const char*, uint64, const char*) {
    onMove(s,c,from,to);
}
TS_EXPORT void ts3plugin_onUpdateClientEvent(uint64 server, anyID client, anyID, const char*, const char*) {
    auto person = personName(server,client);
    std::lock_guard lock(rosterMutex);
    auto s = rosters.find(server);
    if (s != rosters.end() && s->second.count(client) && !person.nickname.empty())
        s->second[client] = std::move(person);
}
TS_EXPORT int ts3plugin_processCommand(uint64 server, const char* command) {
    const std::string args = rufnamen::trim(command ? command : "");
    if (args == "stimme") { openVoicePicker(server); return 0; }
    if (args == "meldungen") { openNotifications(); return 0; }
    if (args != "test" && args.rfind("test ", 0) != 0) {
        ts.printMessageToCurrentTab("Kanalansage: /kanalansage stimme, /kanalansage meldungen oder /kanalansage test [TS-Nickname]");
        return 0;
    }
    anyID self = 0;
    auto channel = currentChannel(server, self);
    if (channel) enqueue(server, channel, args.size() > 5 ?
            spokenName(rufnamen::automatic(args.substr(5)).c_str()) : "Max");
    else ts.printMessageToCurrentTab("Zum Testen mit einem Sprachserver verbinden.");
    return 0;
}

enum Menu { EDIT_NAME = 1, PREVIEW_NAME, CHOOSE_VOICE, EDIT_NOTIFICATIONS };
TS_EXPORT void ts3plugin_registerPluginID(const char*) {
    // TS3 requires this callback to register menus. These static entries need
    // no later calls to setPluginMenuEnabled, so we do not retain the ID.
}
TS_EXPORT void ts3plugin_freeMemory(void* data) { std::free(data); }
TS_EXPORT void ts3plugin_initMenus(PluginMenuItem*** items, char** icon) {
    *icon = nullptr;
    *items = nullptr;
    constexpr const char* labels[] = {"Rufnamen festlegen ...", "Ansage anhören", "Stimme auswählen ...", "TeamSpeak-Meldungen ..."};
    constexpr int count = sizeof(labels) / sizeof(labels[0]);
    auto menus = static_cast<PluginMenuItem**>(std::calloc(count+1, sizeof(PluginMenuItem*)));
    if (!menus) return;
    for (int i = 0; i < count; ++i) {
        menus[i] = static_cast<PluginMenuItem*>(std::calloc(1,sizeof(PluginMenuItem)));
        if (!menus[i]) {
            for (int j = 0; j < i; ++j) std::free(menus[j]);
            std::free(menus);
            return;
        }
        menus[i]->id = i + 1;
        menus[i]->type = menus[i]->id >= CHOOSE_VOICE ? PLUGIN_MENU_TYPE_GLOBAL : PLUGIN_MENU_TYPE_CLIENT;
        std::strcpy(menus[i]->text, labels[i]);
    }
    *items = menus;
}
TS_EXPORT void ts3plugin_onMenuItemEvent(uint64 server, PluginMenuType type, int menu, uint64 selected) {
    if (type == PLUGIN_MENU_TYPE_GLOBAL && menu == CHOOSE_VOICE) { openVoicePicker(server); return; }
    if (type == PLUGIN_MENU_TYPE_GLOBAL && menu == EDIT_NOTIFICATIONS) { openNotifications(); return; }
    if (type != PLUGIN_MENU_TYPE_CLIENT || !selected || selected > 65535) return;
    auto person = personName(server, static_cast<anyID>(selected));
    if (menu == EDIT_NAME) {
        if (person.key.empty() || namesFile.empty()) {
            ts.printMessageToCurrentTab("TS-Identität oder lokales Profil ist nicht verfügbar.");
            return;
        }
        auto result = DialogBoxParamW(reinterpret_cast<HMODULE>(&__ImageBase), MAKEINTRESOURCEW(ID_RUFNAME_DIALOG),
                        GetActiveWindow(), editName, reinterpret_cast<LPARAM>(&person));
        if (result == -1) logError("Der Rufnamen-Dialog konnte nicht geöffnet werden.", server);
    } else if (menu == PREVIEW_NAME) {
        anyID self = 0;
        auto channel = currentChannel(server, self);
        if (channel) enqueue(server, channel, person.selected());
    }
}
