// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#include "game/game.h"
#include "game/level_up.h"
#include "game/perk_menu.h"
#include "coop/gear_lockers.h"
#include "coop/activator_uses.h"
#include "coop/chat.h"
#include "coop/quests.h"
#include "coop/talk_log.h"
#include "coop/vats_feel.h"
#include "coop/balance.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <atomic>
#include <utility>
#include <array>
#include <cctype>
#include <cmath>
#include <mutex>
#include <deque>
#include <functional>
#include <intrin.h>
#include "coop/attack_versions.h"
#include "coop/clock.h"
#include "coop/shot_counter.h"
#include "game/addresses.h"
#include "game/mover.h"
#include "log.h"
#include "nvse/PluginAPI.h"
#include "nvse/GameForms.h"
#include "nvse/GameObjects.h"
#include "nvse/GameProcess.h"
#include <map>
#include <set>
#include <string>
#include "game/internal.h"

namespace game
{
        uint8_t* HookStart(uintptr_t function, const uint8_t* expect, size_t length, const void* to)
        {
            auto* at = reinterpret_cast<uint8_t*>(function);
            if (length < 5 || length > 16 || std::memcmp(at, expect, length) != 0)
                return nullptr;
            auto* back = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE,
                PAGE_EXECUTE_READWRITE));
            if (!back)
                return nullptr;
            std::memcpy(back, at, length);
            back[length] = 0xE9;
            int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(at + length) -
                reinterpret_cast<uintptr_t>(back + length + 5));
            std::memcpy(back + length + 1, &rel, 4);
            DWORD old;
            if (!VirtualProtect(at, length, PAGE_EXECUTE_READWRITE, &old))
                return nullptr;
            at[0] = 0xE9;
            rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - reinterpret_cast<uintptr_t>(at + 5));
            std::memcpy(at + 1, &rel, 4);
            for (size_t k = 5; k < length; ++k)
                at[k] = 0x90;
            VirtualProtect(at, length, old, &old);
            FlushInstructionCache(GetCurrentProcess(), at, length);
            return back;
        }

        uintptr_t HookCall(uintptr_t site, const void* to)
        {
            auto* at = reinterpret_cast<uint8_t*>(site);
            if (at[0] != 0xE8)
                return 0;
            int32_t rel;
            std::memcpy(&rel, at + 1, 4);
            uintptr_t was = site + 5 + rel;
            DWORD old;
            if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
                return 0;
            rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(to) - (site + 5));
            std::memcpy(at + 1, &rel, 4);
            VirtualProtect(at, 5, old, &old);
            FlushInstructionCache(GetCurrentProcess(), at, 5);
            return was;
        }

    namespace
    {
        constexpr uintptr_t kClearFormCall = 0x0084855D;   // BGSSaveLoadGame::LoadGame -> ClearForm (returns to 848562)
        constexpr uintptr_t kClearForm = 0x0084A880;
        uintptr_t g_clearForm = 0;
        int g_clearFormLogs = 0;

        // the game's form map (NiTPointerMap: vtable, bucket count, buckets, item count; entries next/key/data): the
        // entry that still points at a freed object is unlinked, as deleting the form would (its id is free again)
        void ForgetGoneForm(const void* object)
        {
            struct Entry { Entry* next; uint32_t key; const void* data; };
            struct Map { void* vtable; uint32_t buckets; Entry** table; uint32_t items; };
            auto* map = *reinterpret_cast<Map**>(addr::kFormMap);
            if (!map || !map->table)
                return;
            for (uint32_t b = 0; b < map->buckets; ++b)
                for (Entry** link = &map->table[b]; *link;)
                {
                    if ((*link)->data == object)
                    {
                        LOG_INFO("Saves: form %08X unlisted (its object was already gone)", (*link)->key);
                        *link = (*link)->next;
                        --map->items;
                        continue;
                    }
                    link = &(*link)->next;
                }
        }

        void __fastcall ClearFormGuard(void* saveLoad, void*, TESForm* form)
        {
            uintptr_t table = form ? *reinterpret_cast<const uintptr_t*>(form) : 0;
            bool valid = table >= 0x01000000 && table < 0x01300000;   // the game's own vtables
            if (form && !valid && g_clearFormLogs < 40)
            {
                ++g_clearFormLogs;
                LOG_INFO("Saves: loading replaces form %08X (type %u, vtable %08X): its object is already gone; left "
                    "alone (the save's own form takes its place)", form->refID, form->typeID, static_cast<unsigned>(table));
            }
            if (form && valid)
                reinterpret_cast<void(__thiscall*)(void*, TESForm*)>(g_clearForm)(saveLoad, form);
            else if (form)
                ForgetGoneForm(form);
        }

        constexpr uintptr_t kWriteSaveCall = 0x008505BB;   // BGSSaveLoadManager's save -> BGSSaveLoadGame::SaveGame
        constexpr uintptr_t kSaveLoadGame = 0x011DDF38, kSaveGameLoading = 0x0042CE10;
        constexpr uintptr_t kInitForms = 0x008492B0, kAllowChanges = 0x004623F0;
        uintptr_t g_writeSave = 0;

        // references read from the save keep ids where pointers go until InitForms. The game can leave some waiting for
        // that until the player's next cell change, and saving one of those crashes
        uint32_t FinishReferences(void* saveLoad)
        {
            uint32_t waiting = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(saveLoad) + 0x2C);
            if (waiting)
            {
                auto allowChanges = reinterpret_cast<bool(__thiscall*)(void*, bool)>(kAllowChanges);
                bool was = allowChanges(saveLoad, false);
                reinterpret_cast<void(__thiscall*)(void*, bool)>(kInitForms)(saveLoad, false);
                allowChanges(saveLoad, was);
            }
            return waiting;
        }

        void __fastcall FinishThenSave(void* saveLoad, void*, void* file)
        {
            if (uint32_t waiting = FinishReferences(saveLoad))
                LOG_INFO("Saves: finished loading %u references before saving", waiting);
            reinterpret_cast<void(__thiscall*)(void*, void*)>(g_writeSave)(saveLoad, file);
        }

        void __fastcall SkipTimeChange(void*, void*, float, bool) {}
    }

    namespace
    {
        uint8_t* g_setSpeed = nullptr;

        void __fastcall WatchedSpeedChange(void* timer, void*, float speed, bool now)
        {
            static float lastSpeed = -1.0f;
            static uintptr_t lastCaller = 0;
            uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress()) - 5;
            if (speed != lastSpeed || caller != lastCaller)
                LOG_INFO("Speed: %g asked by the game code at %08X%s", speed, static_cast<unsigned>(caller),
                    now ? " (now)" : "");
            lastSpeed = speed;
            lastCaller = caller;
            using Fn = void(__thiscall*)(void*, float, bool);
            reinterpret_cast<Fn>(g_setSpeed)(timer, speed, now);
        }
    }

    bool WatchSpeedChanges()
    {
        if (!g_setSpeed)
        {
            static const uint8_t kStart[6] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08};
            g_setSpeed = HookStart(addr::kSetTimeMultiplier, kStart, sizeof(kStart),
                reinterpret_cast<const void*>(&WatchedSpeedChange));
        }
        return g_setSpeed != nullptr;
    }

    void SetWorldSpeed(float speed)
    {
        using Fn = void(__thiscall*)(void*, float, bool);
        reinterpret_cast<Fn>(addr::kSetTimeMultiplier)(reinterpret_cast<void*>(addr::kTimeGlobal), speed, true);
    }

    int KeepVatsAtFullSpeed()
    {
        static int skipped = -1;
        if (skipped >= 0)
            return skipped;
        skipped = 0;
        for (uintptr_t site : addr::kVatsTimeCalls)
        {
            uintptr_t was = HookCall(site, reinterpret_cast<const void*>(&SkipTimeChange));
            if (was)
                ++skipped;
            if (was && was != addr::kSetTimeMultiplier)
                LOG_INFO("VATS: another plugin changes the speed at %08X too (%08X); co-op skips it",
                    static_cast<unsigned>(site), static_cast<unsigned>(was));
        }
        return skipped;
    }

    namespace
    {
        bool g_holdKillCam = false;

        uintptr_t g_pickCameraPath = 0;
        bool g_ownViewPlayback = true;

        void* __fastcall NoVatsCameraPath(void* paths, void*, TESObjectREFR* attacker, TESObjectREFR* target)
        {
            if (!g_ownViewPlayback && g_pickCameraPath)
            {
                using Fn = void*(__thiscall*)(void*, TESObjectREFR*, TESObjectREFR*);
                void* path = reinterpret_cast<Fn>(g_pickCameraPath)(paths, attacker, target);
                LOG_INFO("VATS: the game's playback camera path %08X on %08X (lab)",
                    path ? static_cast<TESForm*>(path)->refID : 0, target ? target->refID : 0);
                return path;
            }
            static uint32_t s_lastTarget = 0;
            uint32_t id = target ? target->refID : 0;
            if (id != s_lastTarget)
            {
                s_lastTarget = id;
                LOG_INFO("VATS: playback in the player's own view (no camera path) on %08X", id);
            }
            return nullptr;
        }
    }

    namespace
    {
        uintptr_t g_shotStage = 0;

        int __fastcall MeleeShotStage(void* shot)
        {
            if (!shot || !g_shotStage)
            {
                static bool s_logged = false;
                if (!s_logged)
                    LOG_INFO("VATS: a melee action without a camera shot: its check passed (own-view playback)");
                s_logged = true;
                return 0x7FFFFFFF;
            }
            using Fn = int(__fastcall*)(void*);
            return reinterpret_cast<Fn>(g_shotStage)(shot);
        }
    }

    bool PlayVatsInOwnView()
    {
        static int s_done = -1;
        if (s_done >= 0)
            return s_done != 0;
        g_shotStage = HookCall(addr::kVatsMeleeShotStageCall, reinterpret_cast<const void*>(&MeleeShotStage));
        if (!g_shotStage)
        {
            LOG_ERROR("VATS: the melee check's call isn't there (%08X); the game's playback camera stays",
                static_cast<unsigned>(addr::kVatsMeleeShotStageCall));
            s_done = 0;
            return false;
        }
        if (g_shotStage != addr::kVatsShotStage)
            LOG_INFO("VATS: another plugin is at %08X too (%08X); co-op calls it when there's a shot",
                static_cast<unsigned>(addr::kVatsMeleeShotStageCall), static_cast<unsigned>(g_shotStage));
        uintptr_t was = HookCall(addr::kVatsPickCameraPathCall, reinterpret_cast<const void*>(&NoVatsCameraPath));
        s_done = was != 0;
        g_pickCameraPath = was;
        if (was && was != addr::kVatsPickCameraPath)
            LOG_INFO("VATS: another plugin picks the playback camera at %08X too (%08X); co-op skips it",
                static_cast<unsigned>(addr::kVatsPickCameraPathCall), static_cast<unsigned>(was));
        return s_done != 0;
    }

    void SetVatsOwnViewPlayback(bool on)
    {
        g_ownViewPlayback = on;
    }

    namespace
    {
        uintptr_t g_deathPlayback = 0;
        bool g_noDownedPlayback = true;

        void __fastcall DeathPlaybackUnlessDowned(void* vats, void*)
        {
            TESObjectREFR* player = Player();
            if (g_noDownedPlayback && !coop::vats::DeathPlaybackAllowed(LifeState(player)))
            {
                static uint32_t s_skipped = 0;
                if (s_skipped++ % 1000 == 0)
                    LOG_INFO("Downed: no death playback for our player (knocked out, not dead; %u so far)",
                        s_skipped);
                return;
            }
            using Fn = void(__thiscall*)(void*);
            reinterpret_cast<Fn>(g_deathPlayback)(vats);
        }
    }

    bool NoDeathPlaybackWhenDowned()
    {
        static int s_done = -1;
        if (s_done >= 0)
            return s_done != 0;
        g_deathPlayback =
            HookCall(addr::kPlayerUpdateDeathPlaybackCall, reinterpret_cast<const void*>(&DeathPlaybackUnlessDowned));
        s_done = g_deathPlayback != 0;
        if (g_deathPlayback && g_deathPlayback != addr::kVatsPlayerDeathPlayback)
            LOG_INFO("Downed: another plugin starts the player's death playback at %08X too (%08X); co-op passes on "
                "to it", static_cast<unsigned>(addr::kPlayerUpdateDeathPlaybackCall),
                static_cast<unsigned>(g_deathPlayback));
        return s_done != 0;
    }

    void SetDownedDeathPlayback(bool on)
    {
        g_noDownedPlayback = !on;
    }

    uint32_t VatsMode()
    {
        return *reinterpret_cast<const uint32_t*>(addr::kVatsCameraData + addr::kVatsCameraMode);
    }

    void SetKillCamMode(uint32_t mode, bool hold)
    {
        TESObjectREFR* player = Player();
        if (player)
            *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(player) + layout::kPlayerKillCamMode) = mode;
        g_holdKillCam = hold;
    }

    void KeepVatsFeel()
    {
        float* floor = reinterpret_cast<float*>(addr::kVatsTargetFovMin + addr::kSettingValue);
        float own = coop::vats::FovFloor(*reinterpret_cast<const float*>(addr::kDefaultWorldFov + addr::kSettingValue));
        if (own > 0.0f && *floor != own)
        {
            LOG_INFO("VATS: aiming keeps the player's own field of view, %g (its floor was %g)", own, *floor);
            *floor = own;
        }
        TESObjectREFR* player = Player();
        if (!player || g_holdKillCam)
            return;
        uint32_t* killCam = reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(player) + layout::kPlayerKillCamMode);
        if (*killCam != 0)
        {
            LOG_INFO("VATS: kill camera off in co-op (its mode was %u)", *killCam);
            *killCam = 0;
        }
    }
    namespace
    {
        constexpr uintptr_t kPackageRadiusCall = 0x0091C099;   // MiddleHighProcess::UpdatePackage -> the package's radius
        constexpr uintptr_t kPackageRadius = 0x00676280;
        uintptr_t g_packageRadius = 0;

        uint32_t __fastcall PackageRadiusGuard(void* package, void*, void* actor)
        {
            return package ? reinterpret_cast<uint32_t(__thiscall*)(void*, void*)>(g_packageRadius)(package, actor) : 0;
        }
    }

    bool InstallPackageGuard()
    {
        if (g_packageRadius)
            return true;
        uintptr_t was = HookCall(kPackageRadiusCall, reinterpret_cast<const void*>(&PackageRadiusGuard));
        if (was && was != kPackageRadius)
        {
            HookCall(kPackageRadiusCall, reinterpret_cast<const void*>(was));
            return false;
        }
        g_packageRadius = was;
        return was != 0;
    }

    bool InstallLoadFormGuard()
    {
        if (g_clearForm)
            return true;
        uintptr_t was = HookCall(kClearFormCall, reinterpret_cast<const void*>(&ClearFormGuard));
        if (was && was != kClearForm)
        {
            HookCall(kClearFormCall, reinterpret_cast<const void*>(was));
            return false;
        }
        g_clearForm = was;
        return was != 0;
    }

    // a place loaded for a friend, or an actor moved to a place that wasn't loaded: the game leaves their references
    // unfinished until our player's next cell change, and crashes when it uses one before
    void FinishLoadedReferences()
    {
        void* saveLoad = *reinterpret_cast<void**>(kSaveLoadGame);
        if (!saveLoad || reinterpret_cast<bool(__thiscall*)(void*)>(kSaveGameLoading)(saveLoad))
            return;
        if (uint32_t waiting = FinishReferences(saveLoad))
            LOG_DEBUG("Finished loading %u references the game left waiting", waiting);
    }

    namespace
    {
        constexpr uintptr_t kInteriorAttachCall = 0x0045410C;   // TES::LoadInterior -> TESObjectCELL::AttachModels
        constexpr uintptr_t kCellAttachModels = 0x0054BCF0;
        uintptr_t g_attachModels = 0;

        // the game finishes an interior's references only when it makes the interior's scene. One we ran for a friend
        // still has its scene, but its references can have been loaded again just now
        void __fastcall FinishThenAttach(void* cell, void*, bool queue)
        {
            FinishLoadedReferences();
            reinterpret_cast<void(__thiscall*)(void*, bool)>(g_attachModels)(cell, queue);
        }
    }

    bool InstallInteriorAttachGuard()
    {
        if (!g_attachModels)
            g_attachModels = HookCall(kInteriorAttachCall, reinterpret_cast<const void*>(&FinishThenAttach));
        if (g_attachModels && g_attachModels != kCellAttachModels)
            LOG_INFO("Interiors: another plugin hooks the game's attach call too; ours goes first and passes on");
        return g_attachModels != 0;
    }

    bool InstallSaveGuard()
    {
        if (!g_writeSave)
            g_writeSave = HookCall(kWriteSaveCall, reinterpret_cast<const void*>(&FinishThenSave));
        return g_writeSave != 0;
    }

    namespace
    {
        // BSTexturePalette's calls of BSTexMap::Remove: PurgeUnusedTextures and RemoveTexture
        constexpr uintptr_t kTextureRemoveCalls[2] = {0x00A61DEC, 0x00A61F80};
        constexpr uintptr_t kRemoveTexture = 0x00A61890;
        constexpr uintptr_t kTexturesByFile = 0x011F4468;
        constexpr uint32_t kFileBuckets = 1001;
        struct TextureItem { void* texture; uintptr_t file; };
        struct FileNode { TextureItem* item; FileNode* next; };
        struct FileMap { FileNode* buckets[kFileBuckets]; uint32_t count; };

        // The game takes a texture out of its by-file table by the file. When two textures have the same file that can be the
        // other one's node, and this one's then points at freed memory: the next lookup changes whatever is there by then.
        // The item keeps its file only when its own node is still in the table (called with the table locked)
        void __fastcall RemoveTextureAndNode(void* map, void*, TextureItem* item)
        {
            auto* files = *reinterpret_cast<FileMap**>(kTexturesByFile);
            if (files && item->file)
                for (FileNode** link = &files->buckets[(item->file >> 4) % kFileBuckets]; *link; link = &(*link)->next)
                    if ((*link)->item == item)
                    {
                        FileNode* node = *link;
                        *link = node->next;
                        --files->count;
                        reinterpret_cast<void(__cdecl*)(void*)>(addr::kFormHeapFree)(node);
                        break;
                    }
            reinterpret_cast<void(__thiscall*)(void*, TextureItem*)>(kRemoveTexture)(map, item);
        }
    }

    bool InstallTextureTableFix()
    {
        bool ok = true;
        for (uintptr_t site : kTextureRemoveCalls)
        {
            uintptr_t was = HookCall(site, reinterpret_cast<const void*>(&RemoveTextureAndNode));
            if (was == kRemoveTexture)
                continue;
            ok = false;
            if (was)
                HookCall(site, reinterpret_cast<const void*>(was));
        }
        return ok;
    }

    namespace
    {
        // end of Actor::SetAnimAction: only a high process keeps the action and its sequence (the others' is empty)
        constexpr uintptr_t kSetAnimActionEnd = 0x008A7540;
        void* g_keepAnimAction = nullptr;

        // JIP LN NVSE replaces the virtual call after this and writes both into any process. The smaller ones end before
        // that, so it changed whatever came next in memory (random crashes, most of them later while travelling)
        __declspec(naked) void AnimActionGuard()
        {
            __asm
            {
                mov ecx, [ebp - 0x10]
                mov ecx, [ecx + 0x68]
                test ecx, ecx
                jz skip
                cmp dword ptr [ecx + 0x28], 0
                jne skip
                jmp g_keepAnimAction
            skip:
                push 0x008A7567
                ret
            }
        }
    }

    bool InstallAnimActionGuard()
    {
        const uint8_t kEnd[] = {0x8B, 0x4D, 0xF0, 0x83, 0x79, 0x68, 0x00};
        if (!g_keepAnimAction)
            g_keepAnimAction = HookStart(kSetAnimActionEnd, kEnd, sizeof(kEnd),
                reinterpret_cast<const void*>(&AnimActionGuard));
        return g_keepAnimAction != nullptr;
    }

    namespace
    {
        // NavMeshObstacleManager: what characters walk around, and the doors
        enum { kAddObstacle, kRemoveObstacle, kDoorOpens, kDoorCloses, kDoorGoes, kObstacleChanges };
        using ObstacleFn = void(__thiscall*)(void* manager, TESObjectREFR* ref);
        using ManagerFn = void(__thiscall*)(void* manager);
        struct ObstacleChange { void* manager; TESObjectREFR* ref; int what; };
        ObstacleFn g_changeObstacle[kObstacleChanges];
        ManagerFn g_updateObstacles = nullptr, g_clearObstacles = nullptr;
        std::vector<ObstacleChange> g_waitingObstacles;
        std::mutex g_waitingObstaclesLock;
        std::atomic<bool> g_obstaclesWait{false};
        std::atomic<DWORD> g_obstacleUpdater{0};
        DWORD g_obstacleThread = 0;

        void ApplyWaitingObstacles()
        {
            if (!g_obstaclesWait)
                return;
            std::vector<ObstacleChange> now;
            {
                std::lock_guard<std::mutex> lock(g_waitingObstaclesLock);
                now.swap(g_waitingObstacles);
                g_obstaclesWait = false;
            }
            for (const ObstacleChange& c : now)
                g_changeObstacle[c.what](c.manager, c.ref);
        }

        // The game's lists have no lock, but the threads that load 3D change them too. With cells coming in around a friend
        // that often met a change by the main thread, and the freed list nodes damaged other memory. The other threads'
        // changes wait for the main thread's next one or the next update, whichever comes first
        template <int What>
        void __fastcall ChangeObstacle(void* manager, void*, TESObjectREFR* ref)
        {
            DWORD thread = GetCurrentThreadId();
            if (thread != g_obstacleThread && thread != g_obstacleUpdater)
            {
                std::lock_guard<std::mutex> lock(g_waitingObstaclesLock);
                g_waitingObstacles.push_back({manager, ref, What});
                g_obstaclesWait = true;
                return;
            }
            ApplyWaitingObstacles();
            g_changeObstacle[What](manager, ref);
        }

        void __fastcall UpdateObstacles(void* manager, void*)
        {
            DWORD before = g_obstacleUpdater.exchange(GetCurrentThreadId());
            ApplyWaitingObstacles();
            g_updateObstacles(manager);
            g_obstacleUpdater = before;
        }

        void __fastcall ClearObstacles(void* manager, void*)
        {
            {
                std::lock_guard<std::mutex> lock(g_waitingObstaclesLock);
                g_waitingObstacles.clear();
                g_obstaclesWait = false;
            }
            g_clearObstacles(manager);
        }
    }

    bool InstallObstacleGuard()
    {
        if (g_updateObstacles)
            return true;
        const uint8_t kFrame[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF};
        const uint8_t kAdd[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC};
        const uint8_t kGoes[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14};
        struct Start { uintptr_t at; const uint8_t* bytes; size_t length; const void* to; void** original; };
        const Start starts[] = {
            {0x006C0C30, kAdd, sizeof(kAdd), reinterpret_cast<const void*>(&ChangeObstacle<kAddObstacle>),
                reinterpret_cast<void**>(&g_changeObstacle[kAddObstacle])},
            {0x006C0C80, kFrame, sizeof(kFrame), reinterpret_cast<const void*>(&ChangeObstacle<kRemoveObstacle>),
                reinterpret_cast<void**>(&g_changeObstacle[kRemoveObstacle])},
            {0x006C0DC0, kFrame, sizeof(kFrame), reinterpret_cast<const void*>(&ChangeObstacle<kDoorOpens>),
                reinterpret_cast<void**>(&g_changeObstacle[kDoorOpens])},
            {0x006C0F10, kFrame, sizeof(kFrame), reinterpret_cast<const void*>(&ChangeObstacle<kDoorCloses>),
                reinterpret_cast<void**>(&g_changeObstacle[kDoorCloses])},
            {0x006C1060, kGoes, sizeof(kGoes), reinterpret_cast<const void*>(&ChangeObstacle<kDoorGoes>),
                reinterpret_cast<void**>(&g_changeObstacle[kDoorGoes])},
            {0x006C09F0, kFrame, sizeof(kFrame), reinterpret_cast<const void*>(&ClearObstacles),
                reinterpret_cast<void**>(&g_clearObstacles)},
            {0x006C3640, kFrame, sizeof(kFrame), reinterpret_cast<const void*>(&UpdateObstacles),
                reinterpret_cast<void**>(&g_updateObstacles)}};
        for (const Start& s : starts)
            if (std::memcmp(reinterpret_cast<const void*>(s.at), s.bytes, s.length) != 0)
                return false;
        g_obstacleThread = GetCurrentThreadId();
        for (const Start& s : starts)
            if (!(*s.original = HookStart(s.at, s.bytes, s.length, s.to)))
                return false;
        return true;
    }

    // Taking an entry out of a BSSimpleArray can move the rest to a smaller buffer. All 12 functions that do it copy too many
    // entries then, and one with room for 1025 to 2047 is halved even when it's full, so both write past the new buffer. The
    // list of trees to hide is short until a friend is far away, then it has over a thousand. The entries now stay in the
    // buffer they're in
    bool FixArrayRemoval()
    {
        constexpr uintptr_t kCanShrink = 0x006F3170;
        const uint8_t kWas[] = {0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x81, 0x78, 0x0C, 0x00, 0x04};
        const uint8_t kNo[] = {0x32, 0xC0, 0xC3};   // xor al,al; ret
        auto* at = reinterpret_cast<uint8_t*>(kCanShrink);
        if (std::memcmp(at, kNo, sizeof(kNo)) == 0)
            return true;
        DWORD old;
        if (std::memcmp(at, kWas, sizeof(kWas)) != 0 || !VirtualProtect(at, sizeof(kNo), PAGE_EXECUTE_READWRITE, &old))
            return false;
        std::memcpy(at, kNo, sizeof(kNo));
        VirtualProtect(at, sizeof(kNo), old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, sizeof(kNo));
        return true;
    }
}
