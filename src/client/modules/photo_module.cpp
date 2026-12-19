//
// Moonlit Client - NoPhotoTransfer module (World)
//
#include "photo_module.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "../../core/funchook.hpp"
#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        // int photoCheck(manager, const std::string* photoName)
        //   1/2 = photo present locally, draw it
        //   0   = not present, skip draw (and, in the original, send a
        //         PhotoTransfer request to the server)
        // Verified on 1.26.70.03 (RVA 0x315acf0) and 1.26.71.01
        // (RVA 0x31801b0, signature-matched + internal call graph checked):
        //   manager+0x40 = PhotoStorage*, manager+0x48 = TypeInfo*
        //   hasPhoto(storage, typeInfo, name) -> bool
        //     70: RVA 0x20cb5f0, 71: RVA 0x20f0610
        //
        // The manager also embeds an unordered_map<string, int> state table
        // at manager+0x08 (disassembled on 71, photoCheck tail 0x3180e55):
        //   +0x08 sentinel (_Myhead), +0x18 bucket array, +0x30 mask
        //   node: _Next +0x00, _Prev +0x08, key string +0x10,
        //         state dword +0x30
        // Original state machine, per call:
        //   state == 2        -> return 2 (hasPhoto not consulted)
        //   hasPhoto == true  -> state = 2, return 1
        //   hasPhoto == false, state == 1 -> return 0 (no re-send)
        //   hasPhoto == false, otherwise  -> send PhotoTransfer request,
        //                                    state = 1, return 0
        // The detour mirrors this exactly, minus the send. It never inserts
        // a node (allocating/rehashing inside the game's map from a detour
        // is not worth the risk): when no node exists yet it answers from
        // its own cache and re-checks the map periodically, so a node
        // inserted later by another path still gets its state recorded.
        // The known caller (71 RVA 0x5f0d8f5) treats 1 and 2 identically.
        using PhotoCheckFn = int (*)(void* manager, const void* photoName);
        using HasPhotoFn   = bool (*)(void* storage, void* typeInfo,
                                      const void* photoName);

        hook::FuncHook g_hook;
        std::atomic<bool> g_active{false};
        HasPhotoFn g_hasPhoto = nullptr;

        // hasPhoto() hashes the file (SHA-256 vs photomanifest), so do not
        // call it every frame. Cache per (storage, typeInfo, name); cleared
        // on toggle, so re-enabling re-checks after placing files.
        // `recorded` means the game's state node already holds the final
        // value (2); until then the map is re-searched at most every
        // kMapRecheckInterval so a late-appearing node is still updated
        // without walking the map every frame.
        struct CacheEntry {
            bool hasPhoto = false;
            bool recorded = false;
            int lastReturn = 0;
            bool mapChecked = false;
            std::chrono::steady_clock::time_point lastMapCheck{};
        };
        constexpr auto kMapRecheckInterval = std::chrono::milliseconds(250);

        std::mutex g_cacheMutex;
        std::unordered_map<std::string, CacheEntry> g_cache;

        // One-shot diagnostics, reset on toggle: the detour runs on the
        // draw path, so per-call logging would flood the log.
        std::atomic<bool> g_loggedFirstCall{false};
        std::atomic<bool> g_loggedSuppression{false};

        bool safeReadPtr(const void* base, std::ptrdiff_t offset, void*& out) {
            out = nullptr;
            return mem::safeRead(static_cast<const char*>(base) + offset, &out,
                                 sizeof(out));
        }

        // MSVC std::string: [ptr/buf 16][size +0x10][capacity +0x18]
        bool readMsvcString(const void* str, std::string& out) {
            if (!str) return false;
            char snapshot[0x20];
            if (!mem::safeRead(str, snapshot, sizeof(snapshot))) return false;
            std::size_t size = 0, capacity = 0;
            std::memcpy(&size, snapshot + 0x10, sizeof(size));
            std::memcpy(&capacity, snapshot + 0x18, sizeof(capacity));
            if (size > 4096 || capacity < size) return false;
            if (capacity < 16) {
                out.assign(snapshot, size);
                return true;
            }
            const char* ptr = nullptr;
            std::memcpy(&ptr, snapshot, sizeof(ptr));
            if (!ptr) return false;
            out.assign(size, '\0');
            return size == 0 || mem::safeRead(ptr, out.data(), size);
        }

        // FNV-1a 64, as in the original (MSVC std::hash<string>).
        std::uint64_t fnv1a(const std::string& name) {
            std::uint64_t hash = 0xcbf29ce484222325ull;
            for (const unsigned char c : name) {
                hash ^= c;
                hash *= 0x100000001b3ull;
            }
            return hash;
        }

        // Reads one map node; returns false when the node is unreadable or
        // its key does not match. `next` is always filled when readable.
        bool nodeMatches(const void* node, const std::string& name,
                         void*& next, std::int32_t& state) {
            char snapshot[0x38];
            if (!mem::safeRead(node, snapshot, sizeof(snapshot))) return false;
            std::memcpy(&next, snapshot, sizeof(next));
            std::memcpy(&state, snapshot + 0x30, sizeof(state));
            std::string key;
            return readMsvcString(snapshot + 0x10, key) && key == name;
        }

        // Walks the _Next chain from `start` (inclusive) to the sentinel.
        bool walkChain(void* start, const void* sentinel,
                       const std::string& name, void*& nodeOut,
                       std::int32_t& stateOut) {
            void* node = start;
            for (int steps = 0; node && node != sentinel; ++steps) {
                if (steps > 100000) return false; // corrupt chain guard
                void* next = nullptr;
                std::int32_t state = 0;
                if (nodeMatches(node, name, next, state)) {
                    nodeOut = node;
                    stateOut = state;
                    return true;
                }
                if (!next) return false; // unreadable node: stop, stay safe
                node = next;
            }
            return false;
        }

        // Read-only lookup of `name` in the manager's state map. Bucket
        // first (hash & mask); if that misses, a full list walk as a
        // fallback, because the exact MSVC bucket-entry convention
        // (predecessor vs first node, empty-bucket sentinel aliasing)
        // was not fully pinned down from the disassembly. The map holds
        // one entry per photo ever checked, so the walk stays short, and
        // the caller throttles re-checks.
        bool findStateNode(void* manager, const std::string& name,
                           void*& nodeOut, std::int32_t& stateOut) {
            nodeOut = nullptr;
            stateOut = 0;
            void* sentinel = nullptr;
            void* buckets = nullptr;
            std::uint64_t mask = 0;
            if (!safeReadPtr(manager, 0x08, sentinel) || !sentinel ||
                !safeReadPtr(manager, 0x18, buckets) || !buckets ||
                !mem::safeRead(static_cast<const char*>(manager) + 0x30, &mask,
                               sizeof(mask)) ||
                mask > 0xffffffull || (mask & (mask + 1)) != 0) {
                return false;
            }
            void* bucketEntry = nullptr;
            const std::uint64_t index = fnv1a(name) & mask;
            if (safeReadPtr(buckets, static_cast<std::ptrdiff_t>(index * 8),
                            bucketEntry) &&
                bucketEntry && bucketEntry != sentinel &&
                walkChain(bucketEntry, sentinel, name, nodeOut, stateOut)) {
                return true;
            }
            void* head = nullptr;
            if (!safeReadPtr(sentinel, 0, head) || !head) return false;
            return walkChain(head, sentinel, name, nodeOut, stateOut);
        }

        // WriteProcessMemory on our own process: reports failure instead
        // of faulting if the node page went away under us.
        bool writeState(void* node, std::int32_t state) {
            SIZE_T written = 0;
            return WriteProcessMemory(
                       GetCurrentProcess(),
                       static_cast<char*>(node) + 0x30, &state, sizeof(state),
                       &written) &&
                   written == sizeof(state);
        }

        void logFirstCall(const std::string& name, const char* hasPhoto,
                          bool nodeFound, std::int32_t state, int result) {
            if (g_loggedFirstCall.exchange(true, std::memory_order_relaxed))
                return;
            log::info("NoPhotoTransfer: 初回呼び出し name='{}' hasPhoto={} "
                      "既存state={} 返却={}",
                      name, hasPhoto,
                      nodeFound ? std::to_string(state) : std::string("なし"),
                      result);
        }

        int detourPhotoCheck(void* manager, const void* photoName) {
            if (!g_active.load(std::memory_order_relaxed) || !manager ||
                !g_hasPhoto) {
                return g_hook.callOriginal<int>(manager, photoName);
            }
            void* storage = nullptr;
            void* typeInfo = nullptr;
            std::string name;
            if (!safeReadPtr(manager, 0x40, storage) || !storage ||
                !safeReadPtr(manager, 0x48, typeInfo) || !typeInfo ||
                !readMsvcString(photoName, name)) {
                // Same outcome as the original's failure path, minus the
                // transfer request.
                return 0;
            }
            const std::string key =
                std::to_string(reinterpret_cast<std::uintptr_t>(storage)) +
                "/" +
                std::to_string(reinterpret_cast<std::uintptr_t>(typeInfo)) +
                "/" + name;
            const auto now = std::chrono::steady_clock::now();
            bool haveEntry = false;
            bool cachedHasPhoto = false;
            {
                std::lock_guard lock(g_cacheMutex);
                if (auto it = g_cache.find(key); it != g_cache.end()) {
                    haveEntry = true;
                    cachedHasPhoto = it->second.hasPhoto;
                    if (it->second.recorded ||
                        (it->second.mapChecked &&
                         now - it->second.lastMapCheck < kMapRecheckInterval)) {
                        return it->second.lastReturn;
                    }
                }
            }

            void* node = nullptr;
            std::int32_t state = 0;
            const bool nodeFound = findStateNode(manager, name, node, state);

            int result = 0;
            bool hasPhoto = cachedHasPhoto;
            bool recorded = false;
            int lastReturn = 0;
            const char* hasPhotoLog = "skipped(state=2)";
            if (nodeFound && state == 2) {
                // Original returns 2 without consulting hasPhoto.
                result = 2;
                hasPhoto = true;
                recorded = true;
                lastReturn = 2;
            } else {
                if (!haveEntry)
                    hasPhoto = g_hasPhoto(storage, typeInfo, photoName);
                hasPhotoLog = hasPhoto ? "true" : "false";
                if (hasPhoto) {
                    result = 1;
                    // Later calls mirror the original: state 2 -> return 2.
                    lastReturn = 2;
                    recorded = nodeFound && writeState(node, 2);
                    if (!recorded) lastReturn = 1;
                } else {
                    result = 0;
                    lastReturn = 0;
                    // state==1 already means "request sent" in the
                    // original; anything else transitions to 1, minus
                    // the actual send. Not marked recorded: an external
                    // completion may still flip the node to 2, which the
                    // throttled re-check then picks up.
                    if (nodeFound && state != 1) writeState(node, 1);
                }
            }
            {
                std::lock_guard lock(g_cacheMutex);
                CacheEntry& entry = g_cache[key];
                entry.hasPhoto = hasPhoto;
                entry.recorded = recorded;
                entry.lastReturn = lastReturn;
                entry.mapChecked = true;
                entry.lastMapCheck = now;
            }
            logFirstCall(name, hasPhotoLog, nodeFound, state, result);
            if (result == 0 &&
                !g_loggedSuppression.exchange(true,
                                              std::memory_order_relaxed)) {
                log::info("NoPhotoTransfer: '{}' はローカルに無いため転送要求を"
                          "握り潰しました (以降このログは省略)",
                          name);
            }
            return result;
        }

        bool ensureHook() {
            if (g_hook.installed()) return true;
            const auto& profile = game::profile();
            if (!profile.photoCheck || !profile.photoHas) {
                log::warn("NoPhotoTransfer: このビルド ({}) では photo 関数が"
                          "未特定のため無効です",
                          profile.id);
                return false;
            }
            void* target = game::va(profile.photoCheck);
            // Prologue guard: refuse to hook anything that is not the
            // verified function shape (70/71 share these bytes).
            static constexpr unsigned char kPrologue[] = {
                0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xE8,
            };
            if (!target ||
                std::memcmp(target, kPrologue, sizeof(kPrologue)) != 0) {
                log::warn("NoPhotoTransfer: photoCheck のプロローグが一致しない"
                          "ためフックしません");
                return false;
            }
            g_hasPhoto = reinterpret_cast<HasPhotoFn>(game::va(profile.photoHas));
            if (!hook::initialize() ||
                !g_hook.install("photoCheck", target,
                                reinterpret_cast<void*>(&detourPhotoCheck)) ||
                !g_hook.enable()) {
                log::warn("NoPhotoTransfer: フック設置に失敗しました ({})",
                          g_hook.lastError());
                g_hasPhoto = nullptr;
                return false;
            }
            log::info("NoPhotoTransfer: photoCheck フックを設置しました");
            return true;
        }

        void clearCache() {
            {
                std::lock_guard lock(g_cacheMutex);
                g_cache.clear();
            }
            g_loggedFirstCall.store(false, std::memory_order_relaxed);
            g_loggedSuppression.store(false, std::memory_order_relaxed);
        }

    } // namespace

    NoPhotoTransfer::NoPhotoTransfer()
        : IModule("NoPhotoTransfer", Category::World,
                  "photoアイテム表示時のPhotoTransfer要求を握り潰します。"
                  "通常版では要求で内部サーバーが落ちるため。") {}

    NoPhotoTransfer::~NoPhotoTransfer() {
        g_active.store(false, std::memory_order_relaxed);
        g_hook.remove();
    }

    void NoPhotoTransfer::onEnable() {
        clearCache();
        if (ensureHook()) {
            g_active.store(true, std::memory_order_relaxed);
            log::info("NoPhotoTransfer: ON");
        }
    }

    void NoPhotoTransfer::onDisable() {
        g_active.store(false, std::memory_order_relaxed);
        clearCache();
        log::info("NoPhotoTransfer: OFF");
    }

} // namespace mc::modules
