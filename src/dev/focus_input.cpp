// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// FocusInput=1 (two copies of the game played on two monitors). With OneTweak's NonExclusive input (so
// Alt-Tab and moving between the games work), both games read the keyboard and mouse at once: typing in one moves
// both. This hands a game the keyboard and mouse only while one of its windows is in front:
// DirectInput devices' GetDeviceState / GetDeviceData (vtable slots 9 / 10, shared by every device of that kind in
// the process; found through a device of our own) report nothing pressed while another program is in front.

#include "dev/focus_input.h"
#include "log.h"

#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <cstdio>
#include <cstring>

namespace dev
{
    namespace
    {
        using GetStateFn = HRESULT(__stdcall*)(void*, DWORD, void*);
        using GetDataFn = HRESULT(__stdcall*)(void*, DWORD, void*, DWORD*, DWORD);
        GetStateFn g_getState = nullptr;
        bool g_on = false;
        GetDataFn g_getData = nullptr;
        // tests: keys held down as if pressed (DIK scan codes), released at the given tick (0: until let go)
        DWORD g_heldUntil[256] = {};
        bool g_held[256] = {};
        // and as buffered events (a press, a release), for what the game reads that way
        struct KeyEvent { uint8_t scan; bool down; };
        KeyEvent g_events[64];
        int g_eventCount = 0;
        DWORD g_sequence = 0x40000000;
        void* g_keyboard = nullptr;   // the device that reads a 256-key state (the mouse shares these slots)

        void QueueKey(uint8_t scan, bool down)
        {
            if (g_eventCount < 64)
                g_events[g_eventCount++] = {scan, down};
        }

        bool OursInFront()
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            return pid == GetCurrentProcessId();
        }

        // a device lost while the windows were switched is taken back once this game is in front (Acquire, vtable slot 7)
        using AcquireFn = HRESULT(__stdcall*)(void*);
        bool Reacquire(void* device, HRESULT hr)
        {
            if ((hr != DIERR_INPUTLOST && hr != DIERR_NOTACQUIRED) || !device || !OursInFront())
                return false;
            auto acquire = reinterpret_cast<AcquireFn>((*reinterpret_cast<void***>(device))[7]);
            static int s_said = 0;
            bool ok = SUCCEEDED(acquire(device));
            if (s_said++ < 10)
                LOG_INFO("Focus input: a device was lost (%08lX); taken back: %s", static_cast<unsigned long>(hr),
                    ok ? "yes" : "no");
            return ok;
        }

        HRESULT __stdcall GetState(void* device, DWORD size, void* data)
        {
            HRESULT hr = g_getState(device, size, data);
            if (Reacquire(device, hr))
                hr = g_getState(device, size, data);
            if (g_on && SUCCEEDED(hr) && data && !OursInFront())
                std::memset(data, 0, size);
            if (SUCCEEDED(hr) && data && size == 256)
            {
                g_keyboard = device;
                DWORD now = GetTickCount();
                for (int k = 0; k < 256; ++k)
                {
                    if (g_held[k] && g_heldUntil[k] && static_cast<LONG>(now - g_heldUntil[k]) >= 0)
                    {
                        g_held[k] = false;
                        QueueKey(static_cast<uint8_t>(k), false);
                    }
                    if (g_held[k])
                        static_cast<uint8_t*>(data)[k] = 0x80;
                }
            }
            return hr;
        }

        HRESULT __stdcall GetData(void* device, DWORD size, void* data, DWORD* count, DWORD flags)
        {
            DWORD wanted = count ? *count : 0;
            HRESULT hr = g_getData(device, size, data, count, flags);
            if (Reacquire(device, hr))
            {
                if (count)
                    *count = wanted;
                hr = g_getData(device, size, data, count, flags);
            }
            if (g_on && SUCCEEDED(hr) && count && !OursInFront() && !(flags & DIGDD_PEEK))
                *count = 0;   // read (so it doesn't pile up), then dropped
            if (SUCCEEDED(hr) && count && data && device == g_keyboard && size == sizeof(DIDEVICEOBJECTDATA) && g_eventCount &&
                !(flags & DIGDD_PEEK))
            {
                auto* out = static_cast<DIDEVICEOBJECTDATA*>(data);
                int used = 0;
                while (used < g_eventCount && *count < wanted)
                {
                    DIDEVICEOBJECTDATA& e = out[(*count)++];
                    e = {};
                    e.dwOfs = g_events[used].scan;
                    e.dwData = g_events[used].down ? 0x80 : 0;
                    e.dwTimeStamp = GetTickCount();
                    e.dwSequence = g_sequence++;
                    ++used;
                }
                std::memmove(g_events, g_events + used, (g_eventCount - used) * sizeof(KeyEvent));
                g_eventCount -= used;
            }
            return hr;
        }

        bool Patch(void** slot, void* ours, void** original)
        {
            DWORD old = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
                return false;
            *original = *slot;
            *slot = ours;
            VirtualProtect(slot, sizeof(void*), old, &old);
            return true;
        }
    }

    namespace
    {
        bool g_switchDown = false;
        DWORD g_escAt = 0;
        // F6 is read for the whole PC (GetAsyncKeyState), not per window, so the game just handed the front would see
        // it still held: after any switch, F6 counts only once it's let go and pressed again, and not within a second
        DWORD g_switchedAt = 0;
        constexpr DWORD kSwitchQuietMs = 1000;

        // the other game's main window: a visible top-level window of another FalloutNV.exe
        struct Find { DWORD us; HWND found; };
        BOOL CALLBACK OtherGame(HWND w, LPARAM p)
        {
            auto* f = reinterpret_cast<Find*>(p);
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid == f->us || !IsWindowVisible(w) || GetWindow(w, GW_OWNER))
                return TRUE;
            char cls[64] = "";
            GetClassNameA(w, cls, sizeof(cls));
            if (std::strcmp(cls, "Fallout: New Vegas") != 0)
                return TRUE;
            f->found = w;
            return FALSE;
        }

        HANDLE g_comeForward = nullptr;   // the other game sets it: we take the front ourselves

        HANDLE ComeForwardEvent(DWORD pid)
        {
            char name[64];
            std::snprintf(name, sizeof(name), "Local\\NVCoopComeForward-%lu", static_cast<unsigned long>(pid));
            return CreateEventA(nullptr, FALSE, FALSE, name);
        }

        HWND OurWindow()
        {
            struct Mine { DWORD pid; HWND found; } m{GetCurrentProcessId(), nullptr};
            EnumWindows([](HWND w, LPARAM p) -> BOOL {
                auto* m = reinterpret_cast<Mine*>(p);
                DWORD pid = 0;
                GetWindowThreadProcessId(w, &pid);
                char cls[64] = "";
                GetClassNameA(w, cls, sizeof(cls));
                if (pid != m->pid || !IsWindowVisible(w) || std::strcmp(cls, "Fallout: New Vegas") != 0)
                    return TRUE;
                m->found = w;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&m));
            return m.found;
        }

        // the other game asked us to come forward (it was in front and allowed us to)
        void ComeForward()
        {
            HWND w = OurWindow();
            if (!w)
                return;
            if (IsIconic(w))
                ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
            BringWindowToTop(w);
            SetActiveWindow(w);
            SetFocus(w);
            RECT r;
            if (GetWindowRect(w, &r))
                SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
            INPUT nudge = {};   // a tiny mouse move, so the game's input wakes up without a click
            nudge.type = INPUT_MOUSE;
            nudge.mi.dx = 1;
            nudge.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &nudge, sizeof(INPUT));
            g_switchDown = true;   // the F6 that sent us here is still down: not ours
            g_switchedAt = GetTickCount();
            LOG_INFO("Focus input: switched here (F6 in the other game)");
        }

        void SwitchToOther()
        {
            Find f{GetCurrentProcessId(), nullptr};
            EnumWindows(OtherGame, reinterpret_cast<LPARAM>(&f));
            if (!f.found)
            {
                LOG_INFO("Focus input: F6, but no other game window found");
                return;
            }
            // the documented way: the program in front allows the other one to take the front, and the other one takes
            // it itself (asking it through a named event); the pushes below stay as a fallback
            DWORD otherPid = 0;
            GetWindowThreadProcessId(f.found, &otherPid);
            AllowSetForegroundWindow(otherPid);
            if (HANDLE e = ComeForwardEvent(otherPid))
            {
                SetEvent(e);
                CloseHandle(e);
            }
            if (IsIconic(f.found))
                ShowWindow(f.found, SW_RESTORE);
            // Windows' foreground lock only half-grants this (the window then needs a click): an Alt tap and
            // joining the other window's input thread make the switch a real one
            INPUT alt[2] = {};
            alt[0].type = alt[1].type = INPUT_KEYBOARD;
            alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
            alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(2, alt, sizeof(INPUT));
            DWORD ours = GetCurrentThreadId(), theirs = GetWindowThreadProcessId(f.found, nullptr);
            bool joined = theirs && theirs != ours && AttachThreadInput(ours, theirs, TRUE);
            BringWindowToTop(f.found);
            SetForegroundWindow(f.found);
            SetActiveWindow(f.found);
            SetFocus(f.found);
            if (joined)
                AttachThreadInput(ours, theirs, FALSE);
            RECT r;
            if (GetWindowRect(f.found, &r))
                SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        }
    }

    bool FocusInputFrame(bool pauseOpen)
    {
        if (!g_on)
            return false;
        if (!g_comeForward)
            g_comeForward = ComeForwardEvent(GetCurrentProcessId());
        if (g_comeForward && WaitForSingleObject(g_comeForward, 0) == WAIT_OBJECT_0)
            ComeForward();
        bool front = OursInFront();
        if (front && (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
            g_escAt = GetTickCount();
        bool held = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
        bool down = front && held;
        if (down && !g_switchDown && GetTickCount() - g_switchedAt > kSwitchQuietMs)
        {
            g_switchedAt = GetTickCount();
            SwitchToOther();
        }
        g_switchDown = held;   // the key itself, front or not: a press only counts from up
        // opened by switching windows, not by the player: away again. Whose it is is decided once, as it opens (Esc in
        // the 3 s before: theirs, left alone until they close it)
        static bool s_wasOpen = false, s_theirs = false;
        if (pauseOpen && !s_wasOpen)
            s_theirs = GetTickCount() - g_escAt < 3000;
        s_wasOpen = pauseOpen;
        return pauseOpen && !s_theirs;
    }

    namespace
    {
        void HookInput();
    }

    void SetFocusInput(bool on)
    {
        g_on = on;
        if (on)
            HookInput();
    }

    void HoldKey(uint8_t scan, bool down, uint32_t forMs)
    {
        HookInput();
        if (g_held[scan] != down)
            QueueKey(scan, down);
        g_held[scan] = down;
        g_heldUntil[scan] = down && forMs ? (GetTickCount() + forMs) | 1 : 0;
    }

    namespace
    {
    void HookInput()
    {
        if (g_getState)
            return;
        using CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
        HMODULE dinput = LoadLibraryA("dinput8.dll");
        auto create = dinput ? reinterpret_cast<CreateFn>(GetProcAddress(dinput, "DirectInput8Create")) : nullptr;
        IDirectInput8A* di = nullptr;
        if (!create || FAILED(create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A,
                reinterpret_cast<void**>(&di), nullptr)) || !di)
        {
            LOG_WARN("Focus input: no DirectInput");
            return;
        }
        IDirectInputDevice8A* keyboard = nullptr;
        if (SUCCEEDED(di->CreateDevice(GUID_SysKeyboard, &keyboard, nullptr)) && keyboard)
        {
            void** vtbl = *reinterpret_cast<void***>(keyboard);
            bool ok = Patch(&vtbl[9], reinterpret_cast<void*>(&GetState), reinterpret_cast<void**>(&g_getState)) &&
                Patch(&vtbl[10], reinterpret_cast<void*>(&GetData), reinterpret_cast<void**>(&g_getData));
            keyboard->Release();
            LOG_INFO(ok ? "Focus input: on (keyboard and mouse only while this game is in front)"
                        : "Focus input: couldn't hook DirectInput");
        }
        di->Release();
    }
    }
}
