// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// Hardware write watch on one address, on every thread of the game; counts each writing instruction.
// Finds what keeps overwriting a value, such as a character's look target.
#include "dev/look_watch.h"

#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>

namespace dev
{
    namespace
    {
        std::atomic<uintptr_t> g_addr{0};
        PVOID g_handler = nullptr;
        constexpr int kSlots = 24;
        std::atomic<uint32_t> g_eip[kSlots];
        std::atomic<uint32_t> g_count[kSlots];
        std::atomic<uint32_t> g_total{0};

        LONG CALLBACK Handler(EXCEPTION_POINTERS* e)
        {
            if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(e->ContextRecord->Dr6 & 1) || !g_addr)
                return EXCEPTION_CONTINUE_SEARCH;
            uint32_t eip = e->ContextRecord->Eip;
            ++g_total;
            for (int i = 0; i < kSlots; ++i)
            {
                uint32_t cur = g_eip[i].load();
                if (cur == eip)
                {
                    ++g_count[i];
                    break;
                }
                uint32_t empty = 0;
                if (cur == 0 && g_eip[i].compare_exchange_strong(empty, eip))
                {
                    ++g_count[i];
                    break;
                }
            }
            e->ContextRecord->Dr6 = 0;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        void SetOnAllThreads(uintptr_t addr)
        {
            DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE)
                return;
            THREADENTRY32 te = {sizeof te};
            for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
            {
                if (te.th32OwnerProcessID != pid || te.th32ThreadID == me)
                    continue;
                HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
                if (!t)
                    continue;
                if (SuspendThread(t) != static_cast<DWORD>(-1))
                {
                    CONTEXT c = {};
                    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (GetThreadContext(t, &c))
                    {
                        c.Dr0 = addr;
                        // DR0: break on write (01), 4 bytes (11), enabled locally
                        c.Dr7 = addr ? ((c.Dr7 & ~0x000F0003u) | 1u | (1u << 16) | (3u << 18)) : (c.Dr7 & ~0x000F0003u);
                        SetThreadContext(t, &c);
                    }
                    ResumeThread(t);
                }
                CloseHandle(t);
            }
            CloseHandle(snap);
        }

        DWORD WINAPI Worker(LPVOID p)
        {
            SetOnAllThreads(reinterpret_cast<uintptr_t>(p));
            return 0;
        }

        void Apply(uintptr_t addr)
        {
            HANDLE h = CreateThread(nullptr, 0, Worker, reinterpret_cast<LPVOID>(addr), 0, nullptr);
            if (h)
            {
                WaitForSingleObject(h, 3000);
                CloseHandle(h);
            }
        }
    }

    std::string LookWatchStart(uintptr_t addr)
    {
        if (!g_handler)
            g_handler = AddVectoredExceptionHandler(1, Handler);
        for (int i = 0; i < kSlots; ++i)
        {
            g_eip[i] = 0;
            g_count[i] = 0;
        }
        g_total = 0;
        g_addr = addr;
        Apply(addr);
        char buf[64];
        std::snprintf(buf, sizeof buf, "watching writes to %08X", static_cast<unsigned>(addr));
        return buf;
    }

    std::string LookWatchStop()
    {
        Apply(0);
        g_addr = 0;
        std::string out = "writes " + std::to_string(g_total.load()) + ":";
        char buf[40];
        for (int i = 0; i < kSlots; ++i)
            if (g_eip[i])
            {
                std::snprintf(buf, sizeof buf, " %08X x%u", g_eip[i].load(), g_count[i].load());
                out += buf;
            }
        return out;
    }
}
