// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// TestDocuments=<folder>. Test copies of the game get their own My Games\FalloutNV for saves, so
// they can never read or write the player's real saves. Without it the test copies use the player's real
// Documents\My Games\FalloutNV (INIs + saves) whatever their MO2 profiles say.
// How: the game builds every save path from BSUtilities_GetPersonalPath() (0x004DC110 = "mov eax, 0x01202FA0"), a
// 260-byte buffer filled at start-up ("...\Documents\My Games\FalloutNV\") + SLocalSavePath. After start-up
// (DeferredInit) we write the test folder there. Not earlier: taking over SHGetFolderPathA at plugin load makes the game
// quit to its launcher; and its INIs are read by then (from the real folder, read-only for us).

#include "dev/test_documents.h"
#include "log.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <windows.h>
#include <shlobj.h>

namespace dev
{
    namespace
    {
        std::string g_documents;   // the test Documents folder (no trailing slash), empty = off
        constexpr uintptr_t kGetPersonalPath = 0x004DC110;
        constexpr uintptr_t kPersonalPath = 0x01202FA0;
        const uint8_t kExpected[] = {0x55, 0x8B, 0xEC, 0xB8, 0xA0, 0x2F, 0x20, 0x01, 0x5D, 0xC3};
    }

    void InstallTestDocuments(const std::string& folder)
    {
        g_documents = folder;
        while (!g_documents.empty() && (g_documents.back() == '\\' || g_documents.back() == '/'))
            g_documents.pop_back();
    }

    bool ApplyTestSavePath()
    {
        if (g_documents.empty())
            return false;
        if (std::memcmp(reinterpret_cast<const void*>(kGetPersonalPath), kExpected, sizeof(kExpected)) != 0)
        {
            LOG_WARN("Test documents: the game's personal-path function isn't as expected; real folder kept");
            return false;
        }
        std::string mine = g_documents + "\\My Games\\FalloutNV\\";
        auto* path = reinterpret_cast<char*>(kPersonalPath);
        std::string before(path, strnlen(path, MAX_PATH));
        CreateDirectoryA(g_documents.c_str(), nullptr);
        CreateDirectoryA((g_documents + "\\My Games").c_str(), nullptr);
        CreateDirectoryA(mine.c_str(), nullptr);
        strncpy_s(path, MAX_PATH, mine.c_str(), _TRUNCATE);
        LOG_INFO("Test documents: saves now go to %s (was %s)", mine.c_str(), before.c_str());
        return true;
    }

    namespace
    {
        std::string g_appData;   // test copy's own "AppData\Local" (no trailing slash)
        decltype(&SHGetFolderPathA) g_getFolderPath = nullptr;

        // only local AppData (the game builds <it>\FalloutNV\ and reads plugins.txt there); Documents stays real
        HRESULT WINAPI GetFolderPathHook(HWND window, int folder, HANDLE token, DWORD flags, LPSTR path)
        {
            if (!g_appData.empty() && path && (folder & 0xFF) == CSIDL_LOCAL_APPDATA)
            {
                strncpy_s(path, MAX_PATH, g_appData.c_str(), _TRUNCATE);
                return S_OK;
            }
            return g_getFolderPath(window, folder, token, flags, path);
        }

        void* PatchImport(const char* dll, const char* function, void* replacement)
        {
            auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleA(nullptr));
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            HMODULE module = GetModuleHandleA(dll);
            void* target = module ? reinterpret_cast<void*>(GetProcAddress(module, function)) : nullptr;
            if (!dir.VirtualAddress || !target)
                return nullptr;
            for (auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp)
            {
                if (_stricmp(reinterpret_cast<const char*>(base + imp->Name), dll) != 0)
                    continue;
                for (auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk); thunk->u1.Function;
                     ++thunk)
                {
                    if (reinterpret_cast<void*>(thunk->u1.Function) != target)
                        continue;
                    DWORD old;
                    VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                    thunk->u1.Function = reinterpret_cast<uintptr_t>(replacement);
                    VirtualProtect(&thunk->u1.Function, sizeof(void*), old, &old);
                    return target;
                }
            }
            return nullptr;
        }
    }

    bool ApplyTestAppData(const std::string& folder)
    {
        if (folder.empty() || g_getFolderPath)
            return false;
        g_appData = folder;
        while (!g_appData.empty() && (g_appData.back() == '\\' || g_appData.back() == '/'))
            g_appData.pop_back();
        // the game fills its AppData path (0x01202E98) after plugins load, from SHGetFolderPathA(CSIDL_LOCAL_APPDATA)
        g_getFolderPath = reinterpret_cast<decltype(g_getFolderPath)>(
            PatchImport("SHELL32.dll", "SHGetFolderPathA", reinterpret_cast<void*>(GetFolderPathHook)));
        auto* path = reinterpret_cast<const char*>(0x01202E98);
        if (g_getFolderPath)
            LOG_INFO("Test AppData: local AppData is %s for the game (its path so far: \"%s\")", g_appData.c_str(),
                std::string(path, strnlen(path, MAX_PATH)).c_str());
        else
            LOG_WARN("Test AppData: couldn't take over SHGetFolderPathA; the real AppData is used");
        return g_getFolderPath != nullptr;
    }

    std::string DocumentsFolder()
    {
        if (!g_documents.empty())
            return g_documents;
        char documents[MAX_PATH];
        if (FAILED(SHGetFolderPathA(nullptr, CSIDL_PERSONAL, nullptr, 0, documents)))
            return "";
        return documents;
    }
}
