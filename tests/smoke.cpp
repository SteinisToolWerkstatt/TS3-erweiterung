#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include "ts3_functions.h"
#include "../src/rufnamen.hpp"
#include "../src/dialog.h"

namespace fs = std::filesystem;
using namespace std::chrono_literals;
static std::atomic_int status{STATUS_CONNECTION_ESTABLISHED}, plays{0}, errors{0};
static fs::path output;
static const wchar_t* dialogText = nullptr;
static int expectedVoice = 0, targetVoice = 0;
static bool previewVoice = false, storeVoice = false, checkedPicker = false;
static bool notificationsEnabled = true, notificationDialogSeen = false;

BOOL CALLBACK fillDialog(HWND window, LPARAM) {
    if (GetDlgItem(window, ID_MELDUNGEN_AKTIV)) {
        notificationDialogSeen = true;
        CheckDlgButton(window, ID_MELDUNGEN_AKTIV, notificationsEnabled ? BST_CHECKED : BST_UNCHECKED);
        PostMessageW(window, WM_COMMAND, IDOK, 0);
        return FALSE;
    }
    if (HWND list = GetDlgItem(window, ID_STIMME_LISTE)) {
        checkedPicker = SendMessageW(list, CB_GETCOUNT, 0, 0) == 4 &&
                        SendMessageW(list, CB_GETCURSEL, 0, 0) == expectedVoice;
        const wchar_t* labels[] = {L"Karlsson", L"Karlssina", L"Thorsten", L"Thorsina"};
        for (int i = 0; i < 4; ++i) {
            wchar_t name[64]{};
            checkedPicker = checkedPicker && SendMessageW(list, CB_GETLBTEXTLEN, i, 0) < 64 &&
                SendMessageW(list, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(name)) != CB_ERR &&
                std::wstring(name) == labels[i];
        }
        SendMessageW(list, CB_SETCURSEL, targetVoice, 0);
        if (previewVoice) SendMessageW(window, WM_COMMAND, ID_STIMME_PROBE, 0);
        PostMessageW(window, WM_COMMAND, storeVoice ? IDOK : IDCANCEL, 0);
        return FALSE;
    }
    if (!GetDlgItem(window, ID_RUFNAME) || !GetWindowLongPtrW(window, DWLP_USER)) return TRUE;
    SetDlgItemTextW(window, ID_RUFNAME, dialogText);
    PostMessageW(window, WM_COMMAND, IDOK, 0);
    return FALSE;
}
void CALLBACK dialogTimer(HWND, UINT, UINT_PTR, DWORD) {
    EnumThreadWindows(GetCurrentThreadId(), fillDialog, 0);
}

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
template<class T> T symbol(HMODULE plugin, const char* name) {
    auto address = GetProcAddress(plugin, name);
    check(address != nullptr, name);
    return reinterpret_cast<T>(address);
}
unsigned int capture(uint64 server, const char* file) {
    if (server != 10) return 1;
    std::ifstream input(fs::u8path(file), std::ios::binary);
    char header[44]{};
    input.read(header, sizeof(header));
    if (!input || std::memcmp(header, "RIFF", 4) || std::memcmp(header+8, "WAVEfmt ", 8)) return 1;
    auto dest = output / ("test-" + std::to_string(plays.load()+1) + ".wav");
    fs::copy_file(fs::u8path(file), dest, fs::copy_options::overwrite_existing);
    ++plays;
    return 0;
}
void awaitPlays(int expected) {
    auto deadline = std::chrono::steady_clock::now() + 40s;
    while (plays.load() < expected && !errors && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(20ms);
    check(plays == expected && errors == 0, "missing or unexpected announcement");
}
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    output = fs::absolute(fs::u8path(argv[2]));
    fs::create_directories(output);
    using rufnamen::automatic;
    check(automatic("[XYNO] PinkPanther86 | Kevin") == "Kevin", "pipe");
    check(automatic("[XYNO] Cpt_Dreca /Marco") == "Marco", "slash");
    check(automatic("Pilot/Rüdiger") == "Rüdiger", "slash without spaces");
    check(automatic("[XYNO] DonGeilo_Steinsdorfer | Marco") == "Marco", "second Marco");
    check(automatic("[XYNO] oOschnitzelOo") == "schnitzel", "ornament");
    check(automatic("[XYNO] Pablo2708") == "Pablo2708", "number preserved");
    check(automatic("[XYNO] andi_koch | ") == "andi koch", "empty suffix");
    check(automatic("[XYNO] [Team] Änne") == "Änne", "multiple tags");
    auto plugin = LoadLibraryW(fs::u8path(argv[1]).c_str());
    check(plugin != nullptr, "LoadLibrary");
    TS3Functions api{};
    api.getConfigPath = [](char* out, size_t count) {
        std::snprintf(out, count, "%s", output.u8string().c_str());
    };
    api.getConnectionStatus = [](uint64, int* out) -> unsigned { *out = status; return 0; };
    api.getClientID = [](uint64, anyID* out) -> unsigned { *out = 1; return 0; };
    api.getChannelOfClient = [](uint64, anyID, uint64* out) -> unsigned { *out = 5; return 0; };
    api.getClientVariableAsString = [](uint64, anyID client, size_t key, char** out) -> unsigned {
        if (key == CLIENT_NICKNAME) *out = _strdup(client == 2 ? "[XYNO] PinkPanther86 | Kevin" : "[XYNO] Cpt_Dreca /Marco");
        else if (key == CLIENT_UNIQUE_IDENTIFIER) *out = _strdup(client == 2 ? "A+/=" : "a+/=");
        else return 1;
        return 0;
    };
    api.freeMemory = [](void* p) -> unsigned { std::free(p); return 0; };
    api.playWaveFile = capture;
    api.logMessage = [](const char* msg, LogLevel, const char*, uint64) -> unsigned {
        std::fprintf(stderr, "%s\n", msg); ++errors; return 0;
    };
    api.printMessageToCurrentTab = [](const char*) {};
    symbol<void(*)(TS3Functions)>(plugin,"ts3plugin_setFunctionPointers")(api);
    check(symbol<int(*)()>(plugin,"ts3plugin_apiVersion")() == 26, "API 26");
    auto init = symbol<int(*)()>(plugin,"ts3plugin_init");
    auto shutdown = symbol<void(*)()>(plugin,"ts3plugin_shutdown");
    auto menu = symbol<void(*)(uint64,PluginMenuType,int,uint64)>(plugin,"ts3plugin_onMenuItemEvent");
    check(init() == 0, "plugin init");
    auto registerID = symbol<void(*)(const char*)>(plugin,"ts3plugin_registerPluginID");
    registerID("kanalansage-test");
    auto release = symbol<void(*)(void*)>(plugin,"ts3plugin_freeMemory");
    PluginMenuItem** entries = nullptr;
    char* icon = nullptr;
    symbol<void(*)(PluginMenuItem***,char**)>(plugin,"ts3plugin_initMenus")(&entries,&icon);
    check(entries && entries[0] && entries[1] && entries[2] && entries[3] && !entries[4] && !icon &&
          entries[3]->type == PLUGIN_MENU_TYPE_GLOBAL && std::strcmp(entries[3]->text, "TeamSpeak-Meldungen ...") == 0 &&
          entries[0]->type == PLUGIN_MENU_TYPE_CLIENT && entries[1]->type == PLUGIN_MENU_TYPE_CLIENT &&
          entries[2]->type == PLUGIN_MENU_TYPE_GLOBAL && std::strcmp(entries[0]->text, "Rufnamen festlegen ...") == 0 &&
          std::strcmp(entries[1]->text, "Ansage anhören") == 0, "menu registration");
    const int edit = entries[0]->id, preview = entries[1]->id;
    const int picker = entries[2]->id;
    const int notifications = entries[3]->id;
    release(entries[0]); release(entries[1]); release(entries[2]); release(entries[3]); release(entries);
    check(FindResourceW(plugin, MAKEINTRESOURCEW(ID_RUFNAME_DIALOG), MAKEINTRESOURCEW(5)) != nullptr,
          "dialog resource");
    auto command = symbol<int(*)(uint64,const char*)>(plugin,"ts3plugin_processCommand");
    auto move = symbol<void(*)(uint64,anyID,uint64,uint64,int,const char*)>(plugin,"ts3plugin_onClientMoveEvent");
    auto forced = symbol<void(*)(uint64,anyID,uint64,uint64,int,anyID,const char*,const char*,const char*)>(
        plugin,"ts3plugin_onClientMoveMovedEvent");
    auto previous = GetThreadDesktop(GetCurrentThreadId());
    auto desktopName = L"TS3-Kanalansage-Test-" + std::to_wstring(GetCurrentProcessId());
    auto desktop = CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    bool testDialog = desktop && SetThreadDesktop(desktop);
    const auto ini = output / L"kanalansage-namen.ini";
    if (testDialog) {
        UINT_PTR settingsTimer = SetTimer(nullptr, 0, 40, dialogTimer);
        check(settingsTimer != 0, "notifications timer");
        notificationsEnabled = false;
        menu(10,PLUGIN_MENU_TYPE_GLOBAL,notifications,0);
        wchar_t pack[16]{};
        GetPrivateProfileStringW(L"Meldungen",L"Paket",L"",pack,16,ini.c_str());
        check(notificationDialogSeen && std::wstring(pack)==L"!", "disable automatic setup");
        notificationsEnabled = true;
        command(10,"meldungen");
        GetPrivateProfileStringW(L"Meldungen",L"Paket",L"",pack,16,ini.c_str());
        check(std::wstring(pack)==L"*", "automatic sound pack via chat");
        KillTimer(nullptr,settingsTimer);
        dialogText = L"Björni";
        UINT_PTR timer = SetTimer(nullptr, 0, 40, dialogTimer);
        check(timer != 0, "dialog timer");
        menu(10,PLUGIN_MENU_TYPE_CLIENT,edit,2);
        KillTimer(nullptr, timer);
        wchar_t alias[128]{};
        GetPrivateProfileStringW(L"Personen",L"412b2f3d",L"",alias,128,ini.c_str());
        check(std::wstring(alias) == L"@Björni", "stored local alias");
        GetPrivateProfileStringW(L"Personen",L"612b2f3d",L"",alias,128,ini.c_str());
        check(!alias[0], "separate identities");
    }
    status = STATUS_CONNECTION_ESTABLISHING;
    move(10,2,0,5,0,"");
    status = STATUS_CONNECTION_ESTABLISHED;
    move(10,1,1,5,0,""); // yourself
    move(10,2,5,0,2,""); // leaves server
    move(10,2,5,6,1,""); // goes elsewhere
    move(10,2,5,5,1,""); // no move
    check(command(10,"test") == 0, "test command");
    awaitPlays(1);
    move(10,2,0,5,0,""); // joins directly
    move(10,3,7,5,1,""); // switches channels
    forced(10,2,7,5,1,4,"Admin","",""); // moved by a moderator
    awaitPlays(4);
    shutdown();
    check(init() == 0, "reload");
    if (testDialog) {
        menu(10,PLUGIN_MENU_TYPE_CLIENT,preview,2);
        awaitPlays(5);
        dialogText = L"";
        UINT_PTR timer = SetTimer(nullptr, 0, 40, dialogTimer);
        menu(10,PLUGIN_MENU_TYPE_CLIENT,edit,2);
        KillTimer(nullptr, timer);
        wchar_t alias[128]{};
        GetPrivateProfileStringW(L"Personen",L"412b2f3d",L"",alias,128,ini.c_str());
        check(!alias[0], "reset stored alias");
        auto selectVoice = [&](int expected, int target, bool previewIt, bool saveIt, bool useMenu) {
            expectedVoice = expected; targetVoice = target;
            previewVoice = previewIt; storeVoice = saveIt; checkedPicker = false;
            UINT_PTR tick = SetTimer(nullptr, 0, 40, dialogTimer);
            check(tick != 0, "picker timer");
            if (useMenu) menu(10, PLUGIN_MENU_TYPE_GLOBAL, picker, 0);
            else check(command(10, "stimme") == 0, "voice command");
            KillTimer(nullptr, tick);
            check(checkedPicker, "voice list or selected voice");
        };
        // A saved MLS sub-speaker from 0.4.0 falls back to Karlsson.
        check(WritePrivateProfileStringW(L"Ansage", L"Stimme", L"mls:235", ini.c_str()), "seed old setting");
        selectVoice(0, 0, true, false, true);
        awaitPlays(6);
        selectVoice(0, 1, true, true, false);
        awaitPlays(7);
        shutdown();
        check(init() == 0, "reload Karlssina");
        selectVoice(1, 2, true, false, true); // preview Thorsten and cancel
        awaitPlays(8);
        selectVoice(1, 3, true, true, false);
        awaitPlays(9);
        shutdown();
        check(init() == 0, "reload Thorsina");
        selectVoice(3, 3, false, false, false);
        move(10, 2, 0, 5, 0, "");
        awaitPlays(10);
        // Existing Thorsten and Karlsson settings keep their respective originals.
        check(WritePrivateProfileStringW(L"Ansage", L"Stimme", L"thorsten", ini.c_str()), "seed Thorsten");
        selectVoice(2, 2, false, false, true);
        check(WritePrivateProfileStringW(L"Ansage", L"Stimme", L"karlsson", ini.c_str()), "seed Karlsson");
        selectVoice(0, 0, false, false, true);
        for (int i = 6; i <= 10; ++i) {
            std::ifstream in(output / ("test-" + std::to_string(i) + ".wav"), std::ios::binary);
            uint32_t rate = 0;
            in.seekg(24); in.read(reinterpret_cast<char*>(&rate), sizeof(rate));
            check(rate == (i <= 7 ? 16000u : 22050u), "output sample rate");
        }
        SetThreadDesktop(previous);
    }
    if (desktop) CloseDesktop(desktop);
    int completed = plays;
    // Load the imported-voice catalog exactly as a subsequent TS3 session would.
    auto model = fs::u8path(argv[1]).parent_path() / "kanalansage/stimmen/en_US-ljspeech-medium.onnx";
    auto local = output / "kanalansage-stimmen/en/Local Test Voice";
    fs::create_directories(local);
    fs::copy_file(model,local/"voice.onnx");
    std::ifstream originalConfig(fs::path(model.wstring()+L".json"), std::ios::binary);
    std::string config((std::istreambuf_iterator<char>(originalConfig)), std::istreambuf_iterator<char>());
    auto rateKey = config.find("\"sample_rate\"");
    auto rateValue = config.find("22050", rateKey);
    check(rateValue != std::string::npos, "English model sample rate");
    config.replace(rateValue, 5, "24000"); // distinct from the bundled voice, to detect fallback
    std::ofstream(local/"voice.onnx.json", std::ios::binary) << config;
    check(WritePrivateProfileStringW(L"Ansage",L"Sprache",L"en",ini.c_str()), "store English");
    check(WritePrivateProfileStringW(L"Ansage",L"StimmeEN",L"piper:Local Test Voice",ini.c_str()), "store imported voice");
    check(WritePrivateProfileStringW(L"Ansage",L"Abgang",L"1",ini.c_str()), "enable departures");
    move(10,3,7,5,1,"");
    awaitPlays(++completed);
    {
        std::ifstream in(output / ("test-" + std::to_string(completed) + ".wav"), std::ios::binary);
        uint32_t rate = 0;
        in.seekg(24); in.read(reinterpret_cast<char*>(&rate), sizeof(rate));
        check(in && rate == 24000, "English join uses the imported model");
    }
    auto timeout = symbol<void(*)(uint64,anyID,uint64,uint64,int,const char*)>(plugin,"ts3plugin_onClientMoveTimeoutEvent");
    timeout(10,3,5,0,2,"timeout");
    timeout(10,3,5,0,2,"duplicate");
    awaitPlays(++completed);
    check(WritePrivateProfileStringW(L"Ansage",L"Sprache",L"de",ini.c_str()), "restore German");
    move(10,2,7,5,1,"");
    awaitPlays(++completed);
    move(10,2,5,7,1,"");
    awaitPlays(++completed);
    command(10,"test");
    std::this_thread::sleep_for(100ms);
    shutdown(); // interrupt an in-flight synthesis and unload
    check(plays == completed && !errors, "cancel during unload");
    FreeLibrary(plugin);
    std::printf("API 26, names, menus, voice, joins, exclusions, reload, shutdown: OK. Dialog save/preview/reset: %s\n",
                testDialog ? "OK" : "no isolated Windows desktop available");
}
