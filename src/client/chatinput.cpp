//
// Moonlit NBT Client - the chat send choke point (see chatinput.hpp)
//
// The optional `sendChat` detour is the send-side choke point for
// builds where `sig::chatSendTarget()` resolves (sendhook>=2). The
// chat text box heap scan that used to live here was removed in
// v1.1.0 (default-OFF, 1.26.63.01-only, ~2.3 GB walk).
//
// The two game-code hooks that used to live here were REMOVED: the text-box
// textOut slot hook and the TextPacket builder hook. Both were disabled in
// shipping code (the textOut slot crashed the game when hooked, and the packet
// builder's guessed ABI crashed on a plain chat send), so they were dead code
// that still carried profile entries. The keyboard hook plus the detour below
// cover interception.
//
#include "chatinput.hpp"

#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/msvc_string.hpp"
#include "commands.hpp"
#include "flags.hpp"
#include "gamechat.hpp"
#include "game.hpp"
#include "instance.hpp"
#include "sig.hpp"
#include "tagbuild.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace mc::chatinput {
    namespace {

        // The MSVC std::string layout itself lives in core/msvc_string.hpp (C-07).

        // ------------------------------------------------ chat SEND detour
        //
        // `bool sendChat(void* this, std::string& message)` resolved from its call
        // site (see sig::chatSendTarget / table entry ChatScreen::sendChat_call).
        // It is testable one step at a time (`sendhook=1` logs only,
        // `sendhook=2` intercepts).
        using SendChatFn = bool (*)(void* self, void* message);
        SendChatFn                      g_sendChatOriginal{};
        hook::InlineHook*               g_sendChat{};
        // Last ChatScreen instance seen by the detour, for sendLine().
        std::atomic<void*>              g_chatScreen{};
        std::atomic<unsigned long long> g_sendSeen{0};
        std::atomic<unsigned long long> g_sendBlocked{0};
        // Player-sent line listener (Code Builder PlayerMessage).
        std::mutex                               g_listenerMutex;
        std::function<void(const std::string&)>  g_sentLineListener;

        // Defined with the packet path below; the detour's triple
        // capture already needs the shared-control release.
        bool vcallTarget(void* object, std::size_t slotOffset,
                         void** fnOut,
                         bool allowStaticObject = false);
        void releaseShared(void* control);
        void freeGameString(mc::msvc::String& str);

        // NonOwner<ClientInstance> triple {aliveFlag*, control*,
        // ci*} copied out of the ChatScreen controller
        // (+0x48/+0x50/+0x58) by the send detour. Unlike the
        // controller object itself -- which dies when the chat
        // screen closes -- the triple stays usable while
        // *aliveFlag == 1, because the control reference we hold
        // (uses count at control+8, incremented on capture)
        // keeps the alive flag's owner alive. This is exactly
        // the copy onSend makes before calling the slash-command
        // handler, so holding it reproduces the typed-command
        // path without a screen.
        struct CiTriple {
            void* alive{};
            void* ctrl{};
            void* ci{};
        };
        std::mutex g_tripleMutex;
        CiTriple   g_ciTriple{};
        bool       g_ciTripleValid{false};

        bool ctrlLooksValid(void* ctrl) {
            if (!ctrl || mem::inMainModule(ctrl)) return false;
            void* vt = nullptr;
            long uses = 0;
            if (!mem::safeRead(ctrl, &vt, sizeof(vt)) || !vt ||
                !mem::inMainModule(vt) ||
                !mem::safeRead(static_cast<std::uint8_t*>(ctrl) + 8,
                               &uses, sizeof(uses)) ||
                uses <= 0 || uses > 1000000) {
                return false;
            }
            return true;
        }

        void captureCiTriple(void* self) {
            CiTriple fresh{};
            unsigned char aliveFlag = 0;
            if (!mem::safeRead(static_cast<char*>(self) + 0x48,
                               &fresh.alive, sizeof(fresh.alive)) ||
                !mem::safeRead(static_cast<char*>(self) + 0x50,
                               &fresh.ctrl, sizeof(fresh.ctrl)) ||
                !mem::safeRead(static_cast<char*>(self) + 0x58,
                               &fresh.ci, sizeof(fresh.ci)) ||
                !fresh.alive || !fresh.ci ||
                mem::inMainModule(fresh.ci) ||
                !mem::safeRead(fresh.alive, &aliveFlag,
                               sizeof(aliveFlag)) ||
                aliveFlag != 1 ||
                (fresh.ctrl && !ctrlLooksValid(fresh.ctrl))) {
                return;
            }
            CiTriple old{};
            bool hadOld = false;
            {
                std::scoped_lock lock(g_tripleMutex);
                if (g_ciTripleValid &&
                    g_ciTriple.alive == fresh.alive &&
                    g_ciTriple.ctrl == fresh.ctrl &&
                    g_ciTriple.ci == fresh.ci) {
                    return;
                }
                if (fresh.ctrl) {
                    InterlockedIncrement(
                        reinterpret_cast<volatile long*>(
                            static_cast<std::uint8_t*>(fresh.ctrl) +
                            8));
                }
                old = g_ciTriple;
                hadOld = g_ciTripleValid;
                g_ciTriple = fresh;
                g_ciTripleValid = true;
            }
            if (hadOld) releaseShared(old.ctrl);
            log::info("chatinput: captured CI triple alive={:p} "
                      "ctrl={:p} ci={:p}",
                      fresh.alive, fresh.ctrl, fresh.ci);
        }

        // Copies the captured triple out with its own control
        // reference (caller releases ctrl after the call), after
        // checking it still belongs to the published in-world
        // ClientInstance and its alive flag is still set. The
        // handler itself traps (deadc0de) on a dead triple, so
        // refusing here is what keeps a stale capture safe.
        bool tripleForSend(CiTriple* out) {
            const instance::Snapshot snap = instance::snapshot();
            if (snap.trust != instance::Trust::full ||
                !snap.inWorld || !snap.ci) {
                return false;
            }
            {
                std::scoped_lock lock(g_tripleMutex);
                if (!g_ciTripleValid) return false;
                *out = g_ciTriple;
                if (out->ctrl) {
                    if (!ctrlLooksValid(out->ctrl)) return false;
                    InterlockedIncrement(
                        reinterpret_cast<volatile long*>(
                            static_cast<std::uint8_t*>(out->ctrl) +
                            8));
                }
            }
            unsigned char aliveFlag = 0;
            if (out->ci != snap.ci || !out->alive ||
                !mem::safeRead(out->alive, &aliveFlag,
                               sizeof(aliveFlag)) ||
                aliveFlag != 1) {
                releaseShared(out->ctrl);
                *out = {};
                return false;
            }
            return true;
        }

        // The send choke point. `message` is an MSVC std::string&.
        bool detourSendChat(void* self, void* message) {
            if (self &&
                g_chatScreen.exchange(self,
                                      std::memory_order_relaxed) != self) {
                void* vt = nullptr;
                void* alive = nullptr;
                (void)mem::safeRead(self, &vt, sizeof(vt));
                (void)mem::safeRead(static_cast<char*>(self) + 0x48,
                                    &alive, sizeof(alive));
                log::info("chatinput: captured ChatScreen self={:p} "
                          "vtable={:p} alive={:p}",
                          self, vt, alive);
            }
            if (self) captureCiTriple(self);
            const unsigned long long n = ++g_sendSeen;
            std::string text;
            const bool readable = mc::msvc::read(message, &text);
            const auto& flags = mc::flags::get();
            // P1-5: in intercept mode an unreadable message string is treated as
            // a command rather than forwarded. A chat line is capped at 256
            // characters, so "unreadable" is an anomaly, and forwarding it is
            // exactly the leak this detour exists to prevent.
            if (!readable && flags.sendHook >= 2) {
                ++g_sendBlocked;
                if (n <= 12) {
                    log::warn("[chatsend] #{} 送信テキストを読めないため遮断しました", n);
                }
                return false;
            }
            const bool ours = !text.empty() && commands::isClientCommand(text);

            if (flags.probe || n <= 12 || ours) {
                log::info("[chatsend] #{} '{}' ({} bytes) ours={} mode={}", n, text,
                          text.size(), ours, flags.sendHook);
            }

            if (flags.sendHook >= 2 && ours) {
                // Intercept: the original never runs, so no packet is built for
                // this line and nothing can reach the server. Execution goes to
                // the existing worker queue -- never run a save on this thread.
                commands::enqueue(text);
                ++g_sendBlocked;
                log::info("[chatsend] 遮断してローカル実行へ: '{}'", text);
                // Clear the box so the next Enter does not resend this line.
                (void)mc::msvc::clear(message);
                return false;
            }
            const bool ok =
                g_sendChatOriginal ? g_sendChatOriginal(self, message)
                                   : false;
            // Report player-sent lines (never our intercepted
            // client commands: those returned above; never
            // sendLine() lines: those call the original directly
            // and do not pass through here). Reported regardless
            // of `ok`: its exact meaning is not pinned, and the
            // line was handed to the game either way.
            if (readable && !text.empty()) {
                std::function<void(const std::string&)> listener;
                {
                    std::scoped_lock lock(g_listenerMutex);
                    listener = g_sentLineListener;
                }
                if (listener) listener(text);
            }
            return ok;
        }


        // --------------------------------------- live packet send path
        //
        // The captured ChatScreen dies when the chat screen closes
        // (2026-12-20 02:33 deadc0de crash), so on 70/71 sendLine()
        // replicates sendChat's tail from the live ClientInstance
        // instead (see Profile::textPacketFactory for the measured
        // slots/offsets). This is the same TextPacket a typed
        // NON-slash line produces, built by the game's own
        // factory and handed to the game's own packet sender, so
        // no screen needs to exist or have existed. Slash lines
        // must not come here: a typed slash command never becomes
        // a TextPacket (see sendSlashLine below), and one sent
        // this way is silently ignored by the game.
        // Every pointer is validated before it is called through;
        // any failure returns false BEFORE anything is sent, and
        // the caller falls back to the captured-ChatScreen path.

        bool vcallTarget(void* object, std::size_t slotOffset,
                         void** fnOut, bool allowStaticObject) {
            // Heap objects are the norm; the game allocator is the
            // one measured exception: its global (71 RVA
            // 0x1390bbf8) holds a pointer to a static object inside
            // the module's .data (runtime RVA ~0x1390b858, vtable
            // in .rdata, slot +8 = allocate), exactly as the slash
            // handler itself dereferences it (71 0x772df43:
            // mov rcx,[global]; mov rax,[rcx]; mov rax,[rax+8];
            // edx=0x28; call). Rejecting in-module objects here
            // made every execute-wrapper send fail with "game
            // allocator ... invalid" (2026-12-20 03:16 log). The
            // vtable/function checks below still apply either way.
            if (!object ||
                (!allowStaticObject && mem::inMainModule(object))) {
                return false;
            }
            void* vt = nullptr;
            if (!mem::safeRead(object, &vt, sizeof(vt)) || !vt ||
                !mem::inMainModule(vt)) {
                return false;
            }
            void* fn = nullptr;
            const auto* slot =
                static_cast<const std::uint8_t*>(vt) + slotOffset;
            if (!mem::safeRead(slot, &fn, sizeof(fn)) || !fn ||
                !mem::inMainModule(fn) || !mem::isExecutable(fn)) {
                return false;
            }
            *fnOut = fn;
            return true;
        }

        // MSVC _Ref_count_base release, exactly as sendChat's
        // cleanup does it: uses at +8, weaks at +0xc, vtable[0]
        // destroy, vtable[1] delete-self.
        void releaseShared(void* control) {
            if (!control) return;
            auto* uses = reinterpret_cast<volatile long*>(
                static_cast<std::uint8_t*>(control) + 8);
            if (InterlockedDecrement(uses) != 0) return;
            void* fn = nullptr;
            if (vcallTarget(control, 0, &fn)) {
                reinterpret_cast<void (*)(void*)>(fn)(control);
            }
            auto* weaks = reinterpret_cast<volatile long*>(
                static_cast<std::uint8_t*>(control) + 0xc);
            if (InterlockedDecrement(weaks) != 0) return;
            if (vcallTarget(control, 8, &fn)) {
                reinterpret_cast<void (*)(void*)>(fn)(control);
            }
        }

        // Frees a game-allocated MSVC string buffer with the game's
        // sized operator delete, mirroring the exe's own string
        // cleanups (including the >= 0x1000 alignment adjustment).
        void freeGameString(mc::msvc::String& str) {
            if (str.capacity < 0x10) return;
            void* del = game::va(game::P().gameSizedDelete);
            void* ptr = nullptr;
            std::memcpy(&ptr, str.buf, sizeof(ptr));
            if (!del || !ptr) return;  // leak rather than guess
            std::uint64_t bytes = str.capacity + 1;
            void* adj = ptr;
            if (bytes >= 0x1000) {
                std::uint64_t base = 0;
                if (!mem::safeRead(static_cast<std::uint8_t*>(ptr) - 8,
                                   &base, sizeof(base))) {
                    return;
                }
                const auto offset =
                    reinterpret_cast<std::uintptr_t>(ptr) - 8 - base;
                if (offset >= 0x20) return;  // not the shape we measured
                adj = reinterpret_cast<void*>(base);
                bytes += 0x28;
            }
            reinterpret_cast<void (*)(void*, std::uint64_t)>(del)(adj,
                                                                  bytes);
            str = {};
            str.capacity = 15;
        }

        // Views `value` as an MSVC string for the factory. The
        // factory only reads/copies its inputs (verified in its
        // body), so the heap form may point at our own buffer;
        // `value` must outlive the factory call.
        void viewAsMsvcString(const std::string& value,
                              mc::msvc::String* out) {
            *out = {};
            out->size = value.size();
            if (value.size() <= 15) {
                std::memcpy(out->buf, value.data(), value.size());
                out->capacity = 15;
            } else {
                const char* ptr = value.data();
                std::memcpy(out->buf, &ptr, sizeof(ptr));
                out->capacity = value.size();
            }
        }

        std::string readLocalPlayerName() {
            void* player = instance::localPlayer();
            if (!player) return {};
            std::string name;
            if (!mc::msvc::read(static_cast<const std::uint8_t*>(player) +
                                    0xc00,
                                &name, /*strict=*/true))
                return {};
            return name;
        }

        bool sendLineViaPacket(const std::string& line) {
            const auto& profile = game::P();
            if (!profile.textPacketFactory || !profile.textPacketDtor ||
                !profile.textPacketBaseVtable ||
                !profile.gameSizedDelete) {
                return false;  // unpinned build: captured path only
            }
            void* factory = game::va(profile.textPacketFactory);
            void* dtor = game::va(profile.textPacketDtor);
            void* baseVtable = game::va(profile.textPacketBaseVtable);
            if (!factory || !mem::inMainModule(factory) ||
                !mem::isExecutable(factory) || !dtor ||
                !mem::inMainModule(dtor) || !mem::isExecutable(dtor) ||
                !baseVtable || !mem::inMainModule(baseVtable)) {
                log::warn("chatinput: sendLine packet path: profile "
                          "addresses do not validate");
                return false;
            }
            const instance::Snapshot snap = instance::snapshot();
            if (snap.trust != instance::Trust::full || !snap.inWorld ||
                !snap.ci) {
                log::warn("chatinput: sendLine packet path: no live "
                          "in-world ClientInstance");
                return false;
            }
            void* ci = snap.ci;
            void* player = instance::localPlayer();
            if (!player) {
                log::warn("chatinput: sendLine packet path: no "
                          "LocalPlayer");
                return false;
            }
            std::string name;
            if (!mc::msvc::read(static_cast<const std::uint8_t*>(player) +
                                    0xc00,
                                &name, /*strict=*/true) ||
                name.empty()) {
                log::warn("chatinput: sendLine packet path: player "
                          "name at LocalPlayer+0xc00 unreadable");
                return false;
            }
            // Packet sender: CI vcall +0x840, send at sender +0x10.
            void* senderFn = nullptr;
            if (!vcallTarget(ci, 0x840, &senderFn)) {
                log::warn("chatinput: sendLine packet path: CI "
                          "sender slot +0x840 invalid");
                return false;
            }
            void* sender =
                reinterpret_cast<void* (*)(void*)>(senderFn)(ci);
            void* sendFn = nullptr;
            if (!vcallTarget(sender, 0x10, &sendFn)) {
                log::warn("chatinput: sendLine packet path: packet "
                          "sender {:p} invalid",
                          sender);
                return false;
            }
            // Platform/id string: CI vcall +0x3b8 fills an
            // std::string out-param (game-allocated when long).
            void* idFn = nullptr;
            if (!vcallTarget(ci, 0x3b8, &idFn)) {
                log::warn("chatinput: sendLine packet path: CI id "
                          "slot +0x3b8 invalid");
                return false;
            }
            mc::msvc::String idRaw{};
            idRaw.capacity = 15;
            reinterpret_cast<void (*)(void*, void*)>(idFn)(ci, &idRaw);
            std::string id;
            const bool idOk = mc::msvc::read(&idRaw, &id, true);
            freeGameString(idRaw);
            if (!idOk) {
                log::warn("chatinput: sendLine packet path: id "
                          "string unreadable");
                return false;
            }
            // XUID string: shared object from CI vcall +0x4c8;
            // empty when there is no object or its +0x18 check is
            // true, else the string its +0xa8 returns.
            std::string xuid;
            void* sharedFn = nullptr;
            if (!vcallTarget(ci, 0x4c8, &sharedFn)) {
                log::warn("chatinput: sendLine packet path: CI "
                          "shared slot +0x4c8 invalid");
                return false;
            }
            void* pair =
                reinterpret_cast<void* (*)(void*)>(sharedFn)(ci);
            void* object = nullptr;
            void* control = nullptr;
            if (!pair ||
                !mem::safeRead(pair, &object, sizeof(object)) ||
                !mem::safeRead(static_cast<std::uint8_t*>(pair) + 8,
                               &control, sizeof(control))) {
                log::warn("chatinput: sendLine packet path: shared "
                          "pair {:p} unreadable",
                          pair);
                return false;
            }
            if (object) {
                if (control) {
                    InterlockedIncrement(reinterpret_cast<volatile long*>(
                        static_cast<std::uint8_t*>(control) + 8));
                }
                void* checkFn = nullptr;
                void* stringFn = nullptr;
                bool ok = vcallTarget(object, 0x18, &checkFn) &&
                          vcallTarget(object, 0xa8, &stringFn);
                if (ok &&
                    !reinterpret_cast<bool (*)(void*)>(checkFn)(object)) {
                    void* str = reinterpret_cast<void* (*)(void*)>(
                        stringFn)(object);
                    ok = str && mc::msvc::read(str, &xuid, true);
                }
                releaseShared(control);
                if (!ok) {
                    log::warn("chatinput: sendLine packet path: "
                              "xuid string unreadable");
                    return false;
                }
            }
            mc::msvc::String nameS{}, lineS{}, xuidS{}, idS{};
            viewAsMsvcString(name, &nameS);
            viewAsMsvcString(line, &lineS);
            viewAsMsvcString(xuid, &xuidS);
            viewAsMsvcString(id, &idS);
            // Disengaged optional<string>: 0x28 bytes, engaged
            // byte at +0x20 = 0, exactly as sendChat passes it.
            alignas(8) unsigned char optional[0x28]{};
            alignas(16) unsigned char packet[0x100]{};
            using FactoryFn = void* (*)(void*, void*, void*, void*,
                                        void*, void*);
            reinterpret_cast<FactoryFn>(factory)(packet, &nameS, &lineS,
                                                 optional, &xuidS,
                                                 &idS);
            void* packetVtable = nullptr;
            std::memcpy(&packetVtable, packet, sizeof(packetVtable));
            if (!packetVtable || !mem::inMainModule(packetVtable)) {
                log::warn("chatinput: sendLine packet path: factory "
                          "produced vtable {:p}; not sending",
                          packetVtable);
                return false;
            }
            reinterpret_cast<void (*)(void*, void*)>(sendFn)(sender,
                                                             packet);
            std::memcpy(packet, &baseVtable, sizeof(baseVtable));
            reinterpret_cast<void (*)(void*)>(dtor)(packet + 0x30);
            log::info("chatinput: sendLine packet '{}' -> sent "
                      "(name {} bytes, xuid {} bytes, id {} bytes)",
                      line, name.size(), xuid.size(), id.size());
            return true;
        }


        // --------------------------------------- slash command path
        //
        // A typed slash line branches in onSend into
        // slashCommandHandler(line, &triple): local parse, local
        // execute when the integrated-server conditions hold,
        // otherwise a CommandRequestPacket to the server. Two
        // ways to reproduce it without a chat screen:
        //
        //   1. handler + captured triple (preferred: identical to
        //      hand-typing, including the server fallback);
        //   2. the handler's local-execute tail rebuilt from the
        //      live ClientInstance (commandExecute wrapper), for
        //      when no chat line was ever sent and therefore no
        //      triple exists. This always executes locally, which
        //      is what the handler does in a single-player world.
        //
        // Both run on the caller's thread; sendLine callers are
        // game-thread (Code Builder tick, module clicks).

        bool profileFn(std::uintptr_t fileVa, void** fnOut) {
            void* fn = game::va(fileVa);
            if (!fn || !mem::inMainModule(fn) ||
                !mem::isExecutable(fn)) {
                return false;
            }
            *fnOut = fn;
            return true;
        }

        bool sendSlashViaHandler(const std::string& line) {
            void* handler = nullptr;
            if (!profileFn(game::P().slashCommandHandler,
                           &handler)) {
                return false;
            }
            CiTriple triple{};
            if (!tripleForSend(&triple)) {
                log::info("chatinput: sendLine slash: no captured "
                          "CI triple for '{}'; trying execute "
                          "wrapper",
                          line);
                return false;
            }
            mc::msvc::String msg{};
            if (!mc::msvc::write(
                    &msg, line,
                    [](std::size_t n) {
                        return tagbuild::gameAllocate(n);
                    })) {
                log::warn("chatinput: sendLine slash: cannot "
                          "build line string");
                releaseShared(triple.ctrl);
                return false;
            }
            using HandlerFn = bool (*)(void* line, void* triple);
            const bool ok =
                reinterpret_cast<HandlerFn>(handler)(&msg, &triple);
            freeGameString(msg);
            releaseShared(triple.ctrl);
            log::info("chatinput: sendLine slash '{}' -> handler "
                      "returned {}",
                      line, ok);
            return true;  // handed to the game either way
        }

        bool sendSlashViaExecute(const std::string& line,
                                 bool* successOut = nullptr) {
            const auto& profile = game::P();
            void* execute = nullptr;
            void* uuidInit = nullptr;
            void* playerFn = nullptr;
            void* vtableBase = game::va(profile.commandOriginVtableBase);
            void* vtableFinal =
                game::va(profile.commandOriginVtableFinal);
            void* allocatorGlobal =
                game::va(profile.gameAllocatorGlobal);
            if (!profileFn(profile.commandExecute, &execute) ||
                !profileFn(profile.commandOriginUuidInit,
                           &uuidInit) ||
                !profileFn(profile.commandOriginPlayerFn,
                           &playerFn) ||
                !vtableBase || !mem::inMainModule(vtableBase) ||
                !vtableFinal || !mem::inMainModule(vtableFinal) ||
                !allocatorGlobal ||
                !mem::inMainModule(allocatorGlobal)) {
                log::warn("chatinput: sendLine slash execute: "
                          "profile addresses do not validate");
                return false;
            }
            const instance::Snapshot snap = instance::snapshot();
            if (snap.trust != instance::Trust::full ||
                !snap.inWorld || !snap.ci) {
                log::warn("chatinput: sendLine slash execute: no "
                          "live in-world ClientInstance");
                return false;
            }
            void* ci = snap.ci;
            void* player = instance::localPlayer();
            if (!player || mem::inMainModule(player)) {
                log::warn("chatinput: sendLine slash execute: no "
                          "LocalPlayer");
                return false;
            }
            // Holder: CI vcall +0x468 fills a NonOwner triple;
            // holder = [triple.ci + 0xd8], registry = [holder+0x10]
            // (validated, not otherwise needed by the wrapper).
            void* holderFn = nullptr;
            if (!vcallTarget(ci, 0x468, &holderFn)) {
                log::warn("chatinput: sendLine slash execute: CI "
                          "slot +0x468 invalid");
                return false;
            }
            CiTriple triple{};
            reinterpret_cast<void (*)(void*, void*)>(holderFn)(ci,
                                                               &triple);
            unsigned char aliveFlag = 0;
            void* holder = nullptr;
            void* registry = nullptr;
            const bool holderOk =
                triple.alive && triple.ci &&
                !mem::inMainModule(triple.ci) &&
                mem::safeRead(triple.alive, &aliveFlag,
                              sizeof(aliveFlag)) &&
                aliveFlag == 1 &&
                (!triple.ctrl || ctrlLooksValid(triple.ctrl)) &&
                mem::safeRead(static_cast<std::uint8_t*>(triple.ci) +
                                  0xd8,
                              &holder, sizeof(holder)) &&
                holder && !mem::inMainModule(holder) &&
                mem::safeRead(static_cast<std::uint8_t*>(holder) +
                                  0x10,
                              &registry, sizeof(registry)) &&
                registry && !mem::inMainModule(registry);
            if (!holderOk) {
                log::warn("chatinput: sendLine slash execute: "
                          "holder triple alive={:p} ctrl={:p} "
                          "obj={:p} holder={:p} registry={:p} "
                          "does not validate",
                          triple.alive, triple.ctrl, triple.ci,
                          holder, registry);
                releaseShared(triple.ctrl);
                return false;
            }
            // Origin fields from the player, gathered before the
            // allocation so a failure cannot leak the origin.
            void* playerField = nullptr;
            void* playerValuePtr =
                reinterpret_cast<void* (*)(void*)>(playerFn)(player);
            void* playerValue = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(player) +
                                   0x200,
                               &playerField, sizeof(playerField)) ||
                !playerValuePtr ||
                mem::inMainModule(playerValuePtr) ||
                !mem::safeRead(playerValuePtr, &playerValue,
                               sizeof(playerValue))) {
                log::warn("chatinput: sendLine slash execute: "
                          "player origin fields unreadable");
                releaseShared(triple.ctrl);
                return false;
            }
            // Game allocator: global holds the allocator object
            // (a static in-module object, see vcallTarget), its
            // vcall +8 allocates.
            void* allocator = nullptr;
            void* allocFn = nullptr;
            if (!mem::safeRead(allocatorGlobal, &allocator,
                               sizeof(allocator)) ||
                !vcallTarget(allocator, 8, &allocFn,
                             /*allowStaticObject=*/true)) {
                log::warn("chatinput: sendLine slash execute: "
                          "game allocator {:p} invalid",
                          allocator);
                releaseShared(triple.ctrl);
                return false;
            }
            void* origin = reinterpret_cast<void* (*)(void*,
                                                      std::uint64_t)>(
                allocFn)(allocator, 0x28);
            if (!origin || mem::inMainModule(origin)) {
                log::warn("chatinput: sendLine slash execute: "
                          "origin allocation failed");
                releaseShared(triple.ctrl);
                return false;
            }
            std::memset(origin, 0, 0x28);
            std::memcpy(origin, &vtableBase, sizeof(vtableBase));
            reinterpret_cast<void (*)(void*, int)>(uuidInit)(
                static_cast<std::uint8_t*>(origin) + 8, 0);
            std::memcpy(origin, &vtableFinal, sizeof(vtableFinal));
            std::memcpy(static_cast<std::uint8_t*>(origin) + 0x18,
                        &playerValue, sizeof(playerValue));
            std::memcpy(static_cast<std::uint8_t*>(origin) + 0x20,
                        &playerField, sizeof(playerField));
            mc::msvc::String msg{};
            if (!mc::msvc::write(
                    &msg, line,
                    [](std::size_t n) {
                        return tagbuild::gameAllocate(n);
                    })) {
                // Destroy the origin the way the wrapper would:
                // vtable[0](origin, 1). Never guess a free.
                void* dtor = nullptr;
                if (vcallTarget(origin, 0, &dtor)) {
                    reinterpret_cast<void (*)(void*, int)>(dtor)(
                        origin, 1);
                }
                log::warn("chatinput: sendLine slash execute: "
                          "cannot build line string");
                releaseShared(triple.ctrl);
                return false;
            }
            // The handler passes an uninitialised out; zeroing is
            // the safer superset. Its first byte is the result.
            alignas(16) unsigned char out[0x40]{};
            void* originPtr = origin;
            using ExecuteFn = void* (*)(void* holder, void* out,
                                        void** originPtr, void* line,
                                        int version,
                                        unsigned char internal);
            reinterpret_cast<ExecuteFn>(execute)(holder, out,
                                                 &originPtr, &msg,
                                                 0x39, 0);
            freeGameString(msg);
            releaseShared(triple.ctrl);
            log::info("chatinput: sendLine slash '{}' -> execute "
                      "wrapper out[0]={} out={:02x} {:02x} {:02x} "
                      "{:02x} {:02x} {:02x} {:02x} {:02x} "
                      "originPtr={:p}",
                      line, static_cast<unsigned>(out[0]), out[0],
                      out[1], out[2], out[3], out[4], out[5],
                      out[6], out[7], originPtr);
            if (successOut) *successOut = out[0] != 0;
            return true;
        }

        bool sendSlashLine(const std::string& line) {
            if (sendSlashViaHandler(line)) return true;
            if (sendSlashViaExecute(line)) return true;
            log::warn("chatinput: sendLine slash '{}' could not "
                      "be handed to the game (not sent as "
                      "TextPacket: typed slash commands never "
                      "take that path)",
                      line);
            return false;
        }

        // The chat text box heap scan (boxscan) was removed in
        // v1.1.0: it was default-OFF, only ever resolvable on
        // 1.26.63.01 (chatBoxVtable pinned there only), and walked
        // ~2.3 GB. Command interception rests on the keyboard
        // accumulation + the send detour, as it already did on
        // every current build.
    } // namespace

    bool init() {
        if (!mc::mem::mainModule().valid()) return false;

        // ---- THE CHAT SEND DETOUR (send-side choke point where it resolves)
        //
        // Resolved from the call site; sig::chatSendTarget() verifies that the hit
        // and target RVAs are the ones measured on 1.26.70.3 and refuses otherwise.
        // `sendhook=1` only observes (always calls the original), `2` intercepts.
        const int mode = mc::flags::get().sendHook;
        if (mode <= 0) {
            log::info("chatinput: 送信デツアーは無効です (sendhook=0)");
        } else if (void* sendTarget = sig::chatSendTarget()) {
            g_sendChat = &hook::HookManager::get().addInline(
                "ChatScreen::sendChat", sendTarget,
                reinterpret_cast<void*>(&detourSendChat));
            if (g_sendChat && g_sendChat->installed()) {
                g_sendChatOriginal = reinterpret_cast<SendChatFn>(g_sendChat->original());
                log::info("chatinput: チャット送信デツアーを設置しました ({:p}) mode={}",
                          sendTarget, mode);
            } else {
                log::error("chatinput: 送信デツアーの設置に失敗しました");
                g_sendChat = nullptr;
            }
        } else {
            log::warn("chatinput: 送信関数を解決できませんでした "
                      "(このビルドはキーボードフックで遮断します)");
        }
        if (!g_sendChat) {
            log::info("chatinput: ゲーム側チャットフックは無効です "
                      "(遮断はキーボードフックで行います)");
            // P1-5: make the effective mode explicit. With no detour, the
            // keyboard hook does NOT step aside (inputhook checks active()), so
            // known commands are still swallowed and the box cleared.
            log::warn("chatinput: 送信デツアー未設置のため、キーボード遮断が"
                      "有効な遮断経路です (既知コマンドのみ遮断、未知の .foo は素通し)");
        }

        return true;
    }

    bool active() {
        return g_sendChat && g_sendChat->installed();
    }

    void setSentLineListener(
        std::function<void(const std::string&)> listener) {
        std::scoped_lock lock(g_listenerMutex);
        g_sentLineListener = std::move(listener);
    }

    std::string localPlayerName() { return readLocalPlayerName(); }

    bool localPlayerPosition(float out[3]) {
        void* player = instance::localPlayer();
        if (!player || !out) return false;
        const auto& e = game::P().entity;
        void* posPtr = nullptr;
        const auto* field =
            static_cast<const std::uint8_t*>(player) + e.actorPosition;
        if (!mem::safeRead(field, &posPtr, sizeof(posPtr)) || !posPtr)
            return false;
        float pos[3]{};
        if (!mem::safeRead(posPtr, pos, sizeof(pos))) return false;
        for (float v : pos)
            if (!std::isfinite(v)) return false;
        if (std::fabs(pos[0]) > 3.0e7f || std::fabs(pos[2]) > 3.0e7f ||
            pos[1] < -512.0f || pos[1] > 1024.0f)
            return false;
        out[0] = pos[0];
        out[1] = pos[1];
        out[2] = pos[2];
        return true;
    }

    bool sendLine(const std::string& line) {
        // Slash lines on pinned builds (70/71) go through the
        // game's slash-command handler / execute wrapper, never
        // the TextPacket path (typed slash commands do not take
        // it and are ignored there). No fallback to the captured
        // ChatScreen either: sendChat's tail is that same packet.
        if (!line.empty() && line[0] == '/' &&
            game::P().slashCommandHandler) {
            return sendSlashLine(line);
        }
        // Live packet path (70/71): no ChatScreen needed. It only
        // returns true after the packet was handed to the game's
        // sender, so falling through cannot double-send.
        if (sendLineViaPacket(line)) return true;
        void* self = g_chatScreen.load(std::memory_order_relaxed);
        if (!self || !g_sendChatOriginal) return false;
        // The captured ChatScreen may have been destroyed since the last
        // send; only call through it while its vtable still reads as game
        // code. (A stale-but-plausible object remains a risk; the instance
        // is refreshed on every real chat send.)
        void* vt = nullptr;
        if (!mem::safeRead(self, &vt, sizeof(vt)) || !vt ||
            !mem::inMainModule(vt)) {
            log::warn("chatinput: sendLine: 捕捉した ChatScreen が無効です");
            g_chatScreen.store(nullptr, std::memory_order_relaxed);
            return false;
        }
        // The original's first act (70 0x15ea090 / 71 0x160f020) is a
        // NonOwnerPointer alive check on self+0x48: null, or *alive==0,
        // deliberately traps with mov [rax],0xdeadc0de. That is exactly
        // the 2026-12-20 02:33 crash (71 fault RVA 0x160f167) on the
        // first Code Builder commandRequest transfer: the captured
        // object had died when the chat screen closed, but its vtable
        // still read as game code, so the check above passed. Mirror
        // the original's check and refuse instead of calling into
        // the trap. (Layout verified identical on 70/71; other builds
        // share the same codegen pattern, and refusing is safe.)
        void* alive = nullptr;
        unsigned char aliveFlag = 0;
        if (!mem::safeRead(static_cast<char*>(self) + 0x48, &alive,
                           sizeof(alive)) ||
            !alive ||
            !mem::safeRead(alive, &aliveFlag, sizeof(aliveFlag)) ||
            aliveFlag == 0) {
            log::warn("chatinput: sendLine: captured ChatScreen is "
                      "dead (alive={:p}); refusing '{}'",
                      alive, line);
            g_chatScreen.store(nullptr, std::memory_order_relaxed);
            return false;
        }
        // MSVC std::string on our stack; the heap form (size > 15) must come
        // from the game's allocator because the game may free it.
        mc::msvc::String msg{};
        if (!mc::msvc::write(&msg, line,
                             [](std::size_t n) { return tagbuild::gameAllocate(n); })) {
            log::warn("chatinput: sendLine: 文字列を構築できません");
            return false;
        }
        const bool ok = g_sendChatOriginal(self, &msg);
        log::info("chatinput: sendLine '{}' -> {}", line, ok);
        return ok;
    }

    bool sendLineWithResult(const std::string& line,
                            bool* success) {
        if (line.empty() || line[0] != '/' ||
            !game::P().slashCommandHandler)
            return false;
        return sendSlashViaExecute(line, success);
    }

    void shutdown() {
        setSentLineListener({});
        {
            CiTriple old{};
            bool hadOld = false;
            {
                std::scoped_lock lock(g_tripleMutex);
                old = g_ciTriple;
                hadOld = g_ciTripleValid;
                g_ciTriple = {};
                g_ciTripleValid = false;
            }
            if (hadOld) releaseShared(old.ctrl);
        }
    }

    std::string status() {
        const char* send = active() ? "送信デツアー有効" : "送信デツアー無効";
        return std::format("{} / 送信観測 {} 件 / 遮断 {} 件", send,
                           g_sendSeen.load(), g_sendBlocked.load());
    }

} // namespace mc::chatinput

