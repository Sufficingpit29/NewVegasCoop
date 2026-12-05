// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

// Who writes a value: a hardware write breakpoint (DR0) on every thread of the game, counted per
// writing instruction (and its caller). Used to find what writes an actor's facing.

#include "dev/rot_watch.h"

#include "log.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

namespace dev
{
    namespace
    {
        struct Hit
        {
            std::atomic<uint32_t> eip{0};
            std::atomic<uint32_t> caller{0};
            std::atomic<uint32_t> caller2{0};
            std::atomic<uint32_t> caller3{0};
            std::atomic<uint32_t> count{0};
        };
        constexpr int kSlots = 64;
        Hit g_hits[kSlots];
        std::atomic<uint32_t> g_dropped{0};
        uintptr_t g_watched = 0;
        PVOID g_handler = nullptr;

        void Record(uint32_t eip, uint32_t caller, uint32_t caller2, uint32_t caller3)
        {
            for (Hit& h : g_hits)
            {
                uint32_t was = h.eip.load();
                if (was == eip && h.caller.load() == caller && h.caller2.load() == caller2 && h.caller3.load() == caller3)
                {
                    ++h.count;
                    return;
                }
                if (!was)
                {
                    uint32_t empty = 0;
                    if (h.eip.compare_exchange_strong(empty, eip))
                    {
                        h.caller = caller;
                        h.caller2 = caller2;
                        h.caller3 = caller3;
                        h.count = 1;
                        return;
                    }
                    if (empty == eip && h.caller.load() == caller && h.caller2.load() == caller2 &&
                        h.caller3.load() == caller3)
                    {
                        ++h.count;
                        return;
                    }
                }
            }
            ++g_dropped;
        }

        LONG CALLBACK OnException(EXCEPTION_POINTERS* info)
        {
            if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_watched)
                return EXCEPTION_CONTINUE_SEARCH;
            CONTEXT* c = info->ContextRecord;
            if (!(c->Dr6 & 1))
                return EXCEPTION_CONTINUE_SEARCH;
            uint32_t caller = 0, caller2 = 0, caller3 = 0;
            __try
            {
                // three frames up the EBP chain
                const uint32_t* f = reinterpret_cast<const uint32_t*>(c->Ebp);
                caller = f[1];
                f = reinterpret_cast<const uint32_t*>(f[0]);
                caller2 = f[1];
                f = reinterpret_cast<const uint32_t*>(f[0]);
                caller3 = f[1];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            Record(c->Eip, caller, caller2, caller3);
            c->Dr6 = 0;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

        struct SetJob
        {
            DWORD caller;
            uintptr_t addr;
            int threads = 0;
        };

        // the breakpoint goes on every thread but this helper (it can't set its own while running); the
        // command's thread gets it too, from here
        DWORD WINAPI SetAll(LPVOID p)
        {
            auto* job = static_cast<SetJob*>(p);
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE)
                return 0;
            THREADENTRY32 e{sizeof(e)};
            DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
            for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e))
            {
                if (e.th32OwnerProcessID != pid || e.th32ThreadID == me)
                    continue;
                HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE,
                    e.th32ThreadID);
                if (!t)
                    continue;
                if (SuspendThread(t) != static_cast<DWORD>(-1))
                {
                    CONTEXT c{};
                    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (GetThreadContext(t, &c))
                    {
                        c.Dr0 = job->addr;
                        // DR0 on (bit 0), break on write (RW0 = 01, bits 16-17), 4 bytes (LEN0 = 11, bits 18-19)
                        c.Dr7 = job->addr ? ((c.Dr7 & ~0x000F0003u) | 0x1u | (0x1u << 16) | (0x3u << 18))
                                          : (c.Dr7 & ~0x000F0003u);
                        c.Dr6 = 0;
                        if (SetThreadContext(t, &c))
                            ++job->threads;
                    }
                    ResumeThread(t);
                }
                CloseHandle(t);
            }
            CloseHandle(snap);
            return 0;
        }

        int SetEverywhere(uintptr_t addr)
        {
            SetJob job{GetCurrentThreadId(), addr};
            HANDLE t = CreateThread(nullptr, 0, SetAll, &job, 0, nullptr);
            if (!t)
                return 0;
            WaitForSingleObject(t, 5000);
            CloseHandle(t);
            return job.threads;
        }
    }

    std::string RotWatchStart(uintptr_t addr)
    {
        if (g_watched)
            RotWatchStop();
        for (Hit& h : g_hits)
        {
            h.eip = 0;
            h.caller = 0;
            h.count = 0;
        }
        g_dropped = 0;
        if (!g_handler)
            g_handler = AddVectoredExceptionHandler(1, OnException);
        g_watched = addr;
        int n = SetEverywhere(addr);
        char out[96];
        std::snprintf(out, sizeof(out), "watching writes to %08X on %d threads", static_cast<unsigned>(addr), n);
        LOG_INFO("Lab: %s", out);
        return out;
    }

    std::string RotWatchStop()
    {
        if (!g_watched)
            return "not watching";
        SetEverywhere(0);
        g_watched = 0;
        std::vector<const Hit*> hits;
        for (const Hit& h : g_hits)
            if (h.eip.load())
                hits.push_back(&h);
        std::sort(hits.begin(), hits.end(), [](const Hit* a, const Hit* b) { return a->count.load() > b->count.load(); });
        std::string out;
        char one[96];
        for (const Hit* h : hits)
        {
            std::snprintf(one, sizeof(one), "%s%08X<-%08X<-%08X<-%08X x%u", out.empty() ? "" : " ", h->eip.load(),
                h->caller.load(), h->caller2.load(), h->caller3.load(), h->count.load());
            out += one;
            LOG_INFO("Lab: write at %08X (called from %08X): %u times", h->eip.load(), h->caller.load(), h->count.load());
        }
        if (g_dropped)
            out += " (+" + std::to_string(g_dropped.load()) + " more)";
        return out.empty() ? "no writes" : out;
    }
}
