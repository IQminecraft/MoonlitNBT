//
// Moonlit Client - Code Builder companion-origin command path
//
#include "codebuilder_companion.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "codebuilder_webview.hpp"
#include "game.hpp"
#include "instance.hpp"

namespace mc::companion {
    namespace {

        // Native commandResponse delivery is optional: commands execute
        // without it. Disabled until the full callback lifetime across
        // eject is proven (the callback would otherwise point into this
        // DLL after unload).
        std::atomic<bool> g_installResponseCallback{true};
        std::atomic<int> g_inFlightTarget{0};

        std::mutex      g_mutex;
        void*           g_service{nullptr};      // service primary iface
        void*           g_serviceCtrl{nullptr};  // factory shared_ptr control
        void*           g_ownerCtrl{nullptr};    // owner lock reference
        void*           g_owner{nullptr};        // owner passed to factory
        void*           g_callbackMemory{nullptr};
        void*           g_fakeTarget{nullptr};
        void*           g_fakeControl{nullptr};
        void*           g_fakeVtable{nullptr};

        struct SharedPair {
            void* ptr;
            void* ctrl;
        };
        struct NonOwnerPtr {
            const bool* alive;
            void*       ctrl;
            void*       ptr;
        };

        struct MsvcString {
            char          buf[16];
            std::uint64_t size;
            std::uint64_t capacity;
        };

        bool readMsvcString(const void* object, std::string& out) {
            out.clear();
            if (!object) return false;
            MsvcString s{};
            if (!mem::safeRead(object, &s, sizeof(s))) return false;
            if (s.size == 0) return true;
            if (s.size > 16384 || s.capacity < s.size) return false;
            const char* data = s.buf;
            if (s.capacity > 15) {
                void* heap = nullptr;
                std::memcpy(&heap, s.buf, sizeof(heap));
                if (!heap || !mem::isReadable(heap, s.size))
                    return false;
                data = static_cast<const char*>(heap);
            }
            out.assign(data, static_cast<std::size_t>(s.size));
            return true;
        }

        void writeMsvcString(MsvcString& out, const std::string& value,
                             char*& heapOut) {
            heapOut = nullptr;
            std::memset(&out, 0, sizeof(out));
            out.size = value.size();
            if (value.size() <= 15) {
                std::memcpy(out.buf, value.data(), value.size());
                out.capacity = 15;
                return;
            }
            heapOut = static_cast<char*>(
                HeapAlloc(GetProcessHeap(), 0, value.size() + 1));
            if (!heapOut) {
                out.size = 0;
                out.capacity = 0;
                return;
            }
            std::memcpy(heapOut, value.data(), value.size());
            heapOut[value.size()] = '\0';
            std::memcpy(out.buf, &heapOut, sizeof(heapOut));
            out.capacity = value.size();
        }

        // Both commandRequest (body.commandLine) and MakeCode 2.X
        // action:agent envelopes go through the same game payload
        // handler. Only the envelope differs.
        bool submitPayloadLocked(const std::string& payload,
                                 std::string& error) {
            const auto& p = game::P();
            void* handler = game::va(p.companionPayloadHandler);
            if (!handler || !mem::inMainModule(handler) ||
                !mem::isExecutable(handler)) {
                error = "companion payload handler invalid";
                return false;
            }
            // The game's handler reads an MSVC std::string. It only
            // parses it and does not take ownership of the stack
            // wrapper; the heap buffer is retained below because the
            // JSON body parser may keep zero-copy string_views into it
            // until the queued command executes.
            MsvcString str{};
            char* heap = nullptr;
            writeMsvcString(str, payload, heap);
            if (payload.size() > 15 && !heap) {
                error = "companion payload allocation failed";
                return false;
            }
            using HandlerFn = void (__fastcall*)(void*, void*);
            reinterpret_cast<HandlerFn>(handler)(g_service, &str);
            if (heap) {
                static std::mutex keepMutex;
                static std::vector<char*> keep;
                std::lock_guard keepLock(keepMutex);
                keep.push_back(heap);
            }
            return true;
        }

        std::string jsonEscape(const std::string& v) {
            std::string out;
            out.reserve(v.size() + 8);
            for (const unsigned char c : v) {
                switch (c) {
                    case '"': out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            char b[8];
                            std::snprintf(b, sizeof(b), "\\u%04x", c);
                            out += b;
                        } else {
                            out += static_cast<char>(c);
                        }
                        break;
                }
            }
            return out;
        }

        // The response callback functor captures a shared_ptr to the
        // WebView instance and calls its vtable+0x88 with a formatted
        // string. We supply a stand-in object whose +0x88 slot logs the
        // message; the native functor copy/move/invoke code then works
        // unchanged.
        using TargetInvoke = void (__fastcall*)(void*, void*);

        void __fastcall fakeTargetInvoke(void* self, void* message) {
            g_inFlightTarget.fetch_add(1, std::memory_order_acq_rel);
            struct InFlightGuard {
                ~InFlightGuard() {
                    g_inFlightTarget.fetch_sub(
                        1, std::memory_order_acq_rel);
                }
            } guard;
            std::string text;
            const bool ok = readMsvcString(message, text);
            log::info("CodeBuilder companion: response target "
                      "self={:p} message={} text={}",
                      self, ok ? text.size() : 0,
                      text.size() > 1500
                          ? text.substr(0, 1500) + "..."
                          : text);
            // 0x955580 formats the response exactly as the Education
            // host would execute it in its CEF view. Execute the same
            // statement in our MakeCode WebView and, for agent
            // requests, emit AgentCommand after the commandResponse.
            if (ok) mc::cbwebview::deliverNativeResponse(text);
        }

        // Native callback functor layout (71 0x1029a080 <-> setup
        // 0x9409ea). Slots 0/8 copy and move a captured shared_ptr,
        // slot 0x10 invokes it, slot 0x20 destroys it.
        struct FunctionWrapper {
            void*        vtable;
            void*        target;
            void*        control;
            std::uint8_t pad[0x20];
            void*        self;
        };

        struct FakeTarget {
            void* vtable;
        };

        // Strong/weak counts (control+8/control+0xc) are kept far from
        // zero: this process-lifetime stand-in must never run the
        // game-allocator deleter of the real platform object.
        struct FakeControl {
            void*        vtable;
            std::uint32_t strong;
            std::uint32_t weak;
            std::uint8_t  tail[8];
        };

        // The target/control/vtable are process-heap allocations, not
        // DLL statics: the game's callback wrapper keeps pointing at
        // them after this DLL is ejected. On shutdown we replace the
        // target's +0x88 code pointer with the game's own return-true
        // stub, so a delayed or later callback never enters unmapped
        // DLL code.
        void* vtableSlot(void* object, std::size_t off) {
            void* vt = nullptr;
            if (!object || !mem::safeRead(object, &vt, sizeof(vt)) ||
                !vt || !mem::isReadable(
                           static_cast<std::uint8_t*>(vt) + off,
                           sizeof(void*)))
                return nullptr;
            void* fn = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(vt) + off,
                               &fn, sizeof(fn)))
                return nullptr;
            if (!fn || !mem::inMainModule(fn) ||
                !mem::isExecutable(fn))
                return nullptr;
            return fn;
        }

        bool lockOwnerFromRoot(void* rootObj, NonOwnerPtr& out) {
            out = {};
            void* inner = nullptr;
            if (!rootObj ||
                !mem::safeRead(static_cast<std::uint8_t*>(rootObj) + 0x20,
                               &inner, sizeof(inner)) ||
                !inner)
                return false;
            void* embedded =
                static_cast<std::uint8_t*>(inner) + 0x18;
            void* lockFn = vtableSlot(embedded, 0x30);
            if (!lockFn) return false;
            using LockFn = void* (__fastcall*)(void*, void*);
            reinterpret_cast<LockFn>(lockFn)(embedded, &out);
            return out.ptr && out.ctrl;
        }

        void installResponseCallback(void* service) {
            const auto& p = game::P();
            void* invokeVtable = game::va(p.companionResponseCallbackVtable);
            if (!invokeVtable || !mem::inMainModule(invokeVtable)) {
                log::warn("CodeBuilder companion: callback vtable "
                          "not pinned for this build");
                return;
            }
            void* setFn = game::va(p.companionSetResponseCallback);
            if (!setFn || !mem::inMainModule(setFn) ||
                !mem::isExecutable(setFn)) {
                log::warn("CodeBuilder companion: set-callback "
                          "address invalid");
                return;
            }
            void** vt = static_cast<void**>(HeapAlloc(
                GetProcessHeap(), HEAP_ZERO_MEMORY, 0x90));
            auto* target = static_cast<FakeTarget*>(HeapAlloc(
                GetProcessHeap(), HEAP_ZERO_MEMORY,
                sizeof(FakeTarget)));
            auto* control = static_cast<FakeControl*>(HeapAlloc(
                GetProcessHeap(), HEAP_ZERO_MEMORY,
                sizeof(FakeControl)));
            if (!vt || !target || !control) {
                log::warn("CodeBuilder companion: response target "
                          "allocation failed");
                if (vt) HeapFree(GetProcessHeap(), 0, vt);
                if (target) HeapFree(GetProcessHeap(), 0, target);
                if (control) HeapFree(GetProcessHeap(), 0, control);
                return;
            }
            vt[0x88 / sizeof(void*)] =
                reinterpret_cast<void*>(&fakeTargetInvoke);
            target->vtable = vt;
            control->strong = 0x40000000u;
            control->weak = 0x40000000u;
            auto* cb = static_cast<FunctionWrapper*>(
                HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                          sizeof(FunctionWrapper)));
            if (!cb) {
                HeapFree(GetProcessHeap(), 0, vt);
                HeapFree(GetProcessHeap(), 0, target);
                HeapFree(GetProcessHeap(), 0, control);
                return;
            }
            cb->vtable = invokeVtable;
            cb->target = target;
            cb->control = control;
            cb->self = cb;
            g_fakeVtable = vt;
            g_fakeTarget = target;
            g_fakeControl = control;
            using SetFn = void (__fastcall*)(void*, void*);
            reinterpret_cast<SetFn>(setFn)(service, cb);
            g_callbackMemory = cb;
            void* selfPtr = nullptr;
            mem::safeRead(static_cast<std::uint8_t*>(service) + 0x680,
                          &selfPtr, sizeof(selfPtr));
            log::info("CodeBuilder companion: response callback "
                      "installed (service={:p} self={:p} "
                      "callback={:p})",
                      service, selfPtr, static_cast<void*>(cb));
        }

    } // namespace

    bool ready() {
        std::lock_guard lock(g_mutex);
        return g_service != nullptr;
    }

    bool ensure(void* rootObj) {
        std::lock_guard lock(g_mutex);
        if (g_service) return true;
        NonOwnerPtr owner{nullptr, nullptr, nullptr};
        if (!lockOwnerFromRoot(rootObj, owner)) {
            log::warn("CodeBuilder companion: owner lock failed "
                      "(root={:p})", rootObj);
            return false;
        }
        const auto& p = game::P();
        void* factory = game::va(p.companionServiceFactory);
        if (!factory || !mem::inMainModule(factory) ||
            !mem::isExecutable(factory)) {
            log::warn("CodeBuilder companion: factory address "
                      "invalid ({:p})", factory);
            return false;
        }
        SharedPair svc{nullptr, nullptr};
        using FactoryFn = void (__fastcall*)(void*, void*);
        reinterpret_cast<FactoryFn>(factory)(owner.ptr, &svc);
        if (!svc.ptr || !svc.ctrl ||
            mem::inMainModule(svc.ptr)) {
            log::warn("CodeBuilder companion: factory returned "
                      "no service (ptr={:p} ctrl={:p})",
                      svc.ptr, svc.ctrl);
            return false;
        }
        if (g_installResponseCallback.load(
                std::memory_order_relaxed))
            installResponseCallback(svc.ptr);
        g_service = svc.ptr;
        g_serviceCtrl = svc.ctrl;
        g_ownerCtrl = owner.ctrl;
        g_owner = owner.ptr;
        log::info("CodeBuilder companion: service ready "
                  "(service={:p} ctrl={:p} owner={:p} "
                  "embedded context via owner+0x28)",
                  svc.ptr, svc.ctrl, owner.ptr);
        return true;
    }

    bool submitCommandLine(const std::string& requestId,
                           const std::string& commandLine,
                           std::string& error) {
        error.clear();
        std::lock_guard lock(g_mutex);
        if (!g_service) {
            error = "companion service not ready";
            return false;
        }
        const std::string payload =
            "{\"header\":{\"version\":1,\"requestId\":\"" +
            jsonEscape(requestId) +
            "\",\"messagePurpose\":\"commandRequest\","
            "\"messageType\":\"commandRequest\"},\"body\":"
            "{\"commandLine\":\"" +
            jsonEscape(commandLine) +
            "\",\"version\":1}}";
        if (!submitPayloadLocked(payload, error)) return false;
        log::info("CodeBuilder companion: command submitted "
                  "requestId={} commandLine='{}'",
                  requestId, commandLine);
        return true;
    }

    bool submitPayload(const std::string& payload,
                       std::string& error) {
        error.clear();
        std::lock_guard lock(g_mutex);
        if (!g_service) {
            error = "companion service not ready";
            return false;
        }
        if (payload.empty()) {
            error = "companion payload empty";
            return false;
        }
        if (!submitPayloadLocked(payload, error)) return false;
        log::info("CodeBuilder companion: raw payload submitted "
                  "({} bytes) {}",
                  payload.size(),
                  payload.size() > 1200
                      ? payload.substr(0, 1200) + "..."
                      : payload);
        return true;
    }

    void shutdown() {
        std::lock_guard lock(g_mutex);
        if (g_fakeVtable) {
            void* trueStub = game::va(
                game::P().webviewGateTrueStub);
            if (trueStub && mem::inMainModule(trueStub) &&
                mem::isExecutable(trueStub)) {
                auto* slot = reinterpret_cast<void**>(
                    static_cast<std::uint8_t*>(g_fakeVtable) + 0x88);
                InterlockedExchangePointer(
                    reinterpret_cast<PVOID volatile*>(slot),
                    trueStub);
                // Let a callback that is already inside our function
                // leave before the loader unmaps this DLL.
                for (int i = 0; i < 200 &&
                                g_inFlightTarget.load(
                                    std::memory_order_acquire) > 0;
                     ++i)
                    Sleep(5);
                log::info("CodeBuilder companion: response callback "
                          "detached (target+0x88 -> game stub RVA "
                          "{:#x}, inFlight={})",
                          reinterpret_cast<std::uintptr_t>(trueStub) -
                              reinterpret_cast<std::uintptr_t>(
                                  mem::mainModule().base),
                          g_inFlightTarget.load(
                              std::memory_order_acquire));
            } else {
                log::warn("CodeBuilder companion: no game stub to "
                          "detach the response target; eject may leave "
                          "a stale callback");
            }
        }
        // The service itself is game-owned and is intentionally not
        // released here. The callback target/control live in process
        // heap memory, and the only DLL code pointer they contained
        // has been replaced above, so a later callback is harmless.
        g_service = nullptr;
        g_serviceCtrl = nullptr;
        g_ownerCtrl = nullptr;
        g_owner = nullptr;
        g_callbackMemory = nullptr;
        g_fakeVtable = nullptr;
        g_fakeTarget = nullptr;
        g_fakeControl = nullptr;
    }

} // namespace mc::companion
