// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// TestMute=1 mutes this game process in the Windows mixer (its audio sessions), so test copies stay
// silent whatever the game's own volume settings are (the test copies read the player's real INIs, volume 1.0).

#include "dev/test_mute.h"
#include "log.h"

#include <cstdint>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>

namespace dev
{
    namespace
    {
        bool g_on = false;
        uint32_t g_next = 0;
        int g_muted = 0;

        template <typename T>
        void Release(T*& p)
        {
            if (p)
                p->Release();
            p = nullptr;
        }

        // mute every audio session of this process on the default output device; returns how many
        int MuteOurSessions()
        {
            int count = 0;
            IMMDeviceEnumerator* devices = nullptr;
            IMMDevice* device = nullptr;
            IAudioSessionManager2* manager = nullptr;
            IAudioSessionEnumerator* sessions = nullptr;
            if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                    reinterpret_cast<void**>(&devices))) ||
                FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
                FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void**>(&manager))) ||
                FAILED(manager->GetSessionEnumerator(&sessions)))
            {
                Release(sessions); Release(manager); Release(device); Release(devices);
                return 0;
            }
            int n = 0;
            sessions->GetCount(&n);
            DWORD me = GetCurrentProcessId();
            for (int i = 0; i < n; ++i)
            {
                IAudioSessionControl* control = nullptr;
                IAudioSessionControl2* control2 = nullptr;
                ISimpleAudioVolume* volume = nullptr;
                DWORD pid = 0;
                if (SUCCEEDED(sessions->GetSession(i, &control)) &&
                    SUCCEEDED(control->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&control2))) &&
                    SUCCEEDED(control2->GetProcessId(&pid)) && pid == me &&
                    SUCCEEDED(control->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&volume))))
                {
                    BOOL muted = FALSE;
                    volume->GetMute(&muted);
                    if (!muted)
                        volume->SetMute(TRUE, nullptr);
                    ++count;
                }
                Release(volume); Release(control2); Release(control);
            }
            Release(sessions); Release(manager); Release(device); Release(devices);
            return count;
        }
    }

    void SetTestMute(bool on)
    {
        g_on = on;
    }

    void KeepTestMuted()
    {
        if (!g_on)
            return;
        uint32_t now = GetTickCount();
        if (static_cast<int32_t>(now - g_next) < 0)
            return;
        g_next = now + 3000;   // sessions appear when the game starts a sound device; check now and then
        HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        int n = MuteOurSessions();
        if (SUCCEEDED(init))
            CoUninitialize();
        if (n != g_muted)
        {
            g_muted = n;
            LOG_INFO("Test mute: %d audio session(s) of this game muted in the Windows mixer", n);
        }
    }
}
