//
// Moonlit NBT Client - SNBT tree -> genuine game CompoundTag (see tagbuild.hpp)
//
#include "tagbuild.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/perf.hpp"
#include "game.hpp"
#include "gamenbt.hpp"

#include <cstring>
#include <format>
#include <vector>

namespace mc::tagbuild {
    namespace {

        // Addresses come from the active version profile (game_profile.hpp):
        //   tagCreate, putTag, listAdd, allocatorGlobal,
        //   tagPayload (0x08) and listElemType (0x20).
        //
        // The allocator global is the `.data` slot Tag::create itself loads:
        //
        //     mov rcx, [rip+...]   ; rcx = allocator object
        //     mov rax, [rcx]       ; rax = vtable
        //     mov rax, [rax+8]     ; slot 1 = alloc(this, size)
        //     mov edx, size
        //     call [rip+...]
        //
        // It must be the GAME allocator: strings/keys the game later frees with
        // its own sized delete would corrupt the heap if they came from the
        // DLL's CRT heap.
        //
        using CreateFn = void (*)(void** out, unsigned char type);
        using PutTagFn = void* (*)(void* self, void* key, void* value);
        using ListAddFn = void (*)(void* self, void** uniquePtr);
        using AllocFn = void* (*)(void* self, std::size_t size);

        void* gameAlloc(std::size_t size) {
            void* allocator = nullptr;
            if (!mem::safeRead(game::va(game::P().allocatorGlobal), &allocator, sizeof(allocator)) ||
                !allocator) {
                return nullptr;
            }
            void* vt = nullptr;
            if (!mem::safeRead(allocator, &vt, sizeof(vt)) || !vt ||
                !mem::inMainModule(vt)) {
                return nullptr;
            }
            void* fn = nullptr;
            if (!mem::safeRead(static_cast<void**>(vt) + 1, &fn, sizeof(fn)) || !fn ||
                !mem::inMainModule(fn) || !mem::isExecutable(fn)) {
                return nullptr;
            }
            return reinterpret_cast<AllocFn>(fn)(allocator, size);
        }

        bool gameAllocAvailable() {
            void* allocator = nullptr;
            if (!mem::safeRead(game::va(game::P().allocatorGlobal), &allocator, sizeof(allocator)) ||
                !allocator) {
                log::error("tagbuild: アロケータ global {:p} を読めません", game::va(game::P().allocatorGlobal));
                return false;
            }
            void* vt = nullptr;
            if (!mem::safeRead(allocator, &vt, sizeof(vt)) || !vt) {
                log::error("tagbuild: アロケータ {:p} の vtable を読めません", allocator);
                return false;
            }
            void* fn = nullptr;
            if (!mem::safeRead(static_cast<void**>(vt) + 1, &fn, sizeof(fn)) || !fn) {
                log::error("tagbuild: alloc slot を読めません (vt={:p})", vt);
                return false;
            }
            log::info("tagbuild: allocator={:p} vt={:p} fn={:p} inModule={}", allocator, vt, fn,
                      mem::inMainModule(fn) ? "yes" : "no");
            void* p = gameAlloc(16);
            log::info("tagbuild: 試しに 16 バイト確保 -> {:p}", p);
            return p != nullptr;
        }

        bool inGameCode(std::uintptr_t fileVa) {
            void* p = game::va(fileVa);
            return p && mem::inMainModule(p) && mem::isExecutable(p);
        }

        // MSVC `std::string`: 16-byte SSO buffer, size at +0x10, capacity at +0x18.
        // The game's own `ItemStack::save` builds its keys exactly like this.
        struct MsvcString {
            char     buf[16];
            uint64_t size;
            uint64_t capacity;
        };
        static_assert(sizeof(MsvcString) == 32);

        // Fills `s` with `value`.
        //
        // Short strings stay inline (capacity 15). Longer ones MUST come from the
        // game's allocator: the game's destructor frees them with its own delete,
        // and mixing the DLL CRT's heap with the game's would corrupt it -- that
        // exact mismatch is what made long keys fail before.
        bool makeString(MsvcString& s, const std::string& value, bool forKey) {
            std::memset(&s, 0, sizeof(s));
            s.size = value.size();
            if (value.size() <= 15) {
                std::memcpy(s.buf, value.data(), value.size());
                s.capacity = 15;
                return true;
            }
            void* mem = gameAlloc(value.size() + 1);
            if (!mem) {
                log::error("tagbuild: 文字列用メモリを確保できません ({} バイト)", value.size());
                return false;
            }
            std::memcpy(mem, value.data(), value.size());
            static_cast<char*>(mem)[value.size()] = '\0';
            std::memcpy(s.buf, &mem, sizeof(void*));   // pointer replaces the SSO buffer
            // MSVC allocates capacity+1 and reports capacity, so the game's sized
            // delete matches.
            s.capacity = value.size();
            (void)forKey;
            return true;
        }

        // Builds one tag of any type. `root` is only used for logging/depth.
        void* buildOne(const nbt::Tag& src, int depth);

        // Inserts one child compound entry. `putTag` MOVES the value and frees a
        // heap-allocated key, so the key must come from the game's allocator
        // (makeString does that) and must not be freed here.
        bool putEntry(void* compound, const std::string& key, void* value) {
            MsvcString k;
            if (!makeString(k, key, /*forKey=*/true)) return false;
            auto put = reinterpret_cast<PutTagFn>(game::va(game::P().putTag));
            put(compound, &k, value);
            return true;
        }

        void* buildCompound(const nbt::CompoundTag& src, int depth) {
            void* c = nullptr;
            auto create = reinterpret_cast<CreateFn>(game::va(game::P().tagCreate));
            create(&c, static_cast<unsigned char>(nbt::Type::Compound));
            if (!c) return nullptr;
            if (gamenbt::tagTypeId(c) != 10) {
                log::error("tagbuild: create(10) が Compound ではありません");
                return nullptr;
            }
            for (const auto& [key, child] : src.entries()) {
                log::info("tagbuild: エントリ '{}' (type {}) を構築", key,
                          static_cast<int>(child->type()));
                void* v = buildOne(*child, depth + 1);
                if (!v) return nullptr;
                log::info("tagbuild:   {:p} を putTag", v);
                if (!putEntry(c, key, v)) return nullptr;
                log::info("tagbuild:   putTag OK");
            }
            return c;
        }

        void* buildList(const nbt::ListTag& src, int depth) {
            void* l = nullptr;
            auto create = reinterpret_cast<CreateFn>(game::va(game::P().tagCreate));
            create(&l, static_cast<unsigned char>(nbt::Type::List));
            if (!l) return nullptr;
            if (gamenbt::tagTypeId(l) != 9) {
                log::error("tagbuild: create(9) が List ではありません");
                return nullptr;
            }

            // Element type lives at +0x20; an empty list is End (0).
            std::int32_t elem = static_cast<std::int32_t>(src.elementType());
            mem::safeWrite(static_cast<std::uint8_t*>(l) + game::P().listElemType, &elem,
                           sizeof(elem));

            if (src.empty()) return l;

            auto add = reinterpret_cast<ListAddFn>(game::va(game::P().listAdd));
            for (const auto& item : src.items()) {
                void* v = buildOne(*item, depth + 1);
                if (!v) return nullptr;
                // `add` takes a std::unique_ptr<Tag>* -- one pointer that the
                // callee nulls as it takes ownership.
                void* slot = v;
                add(l, &slot);
            }
            return l;
        }

        void* buildOne(const nbt::Tag& src, int depth) {
            if (depth > 32) {
                log::error("tagbuild: 深すぎます (depth {})", depth);
                return nullptr;
            }
            if (!inGameCode(game::P().tagCreate)) return nullptr;

            switch (src.type()) {
            case nbt::Type::Compound:
                return buildCompound(static_cast<const nbt::CompoundTag&>(src), depth);
            case nbt::Type::List:
                return buildList(static_cast<const nbt::ListTag&>(src), depth);
            default:
                break;
            }

            auto create = reinterpret_cast<CreateFn>(game::va(game::P().tagCreate));
            void* t = nullptr;
            create(&t, static_cast<unsigned char>(src.type()));
            if (!t) {
                log::error("tagbuild: create({}) が nullptr を返しました",
                           static_cast<int>(src.type()));
                return nullptr;
            }
            if (gamenbt::tagTypeId(t) != static_cast<int>(src.type())) {
                log::error("tagbuild: create({}) の型が一致しません ({})",
                           static_cast<int>(src.type()), gamenbt::tagTypeId(t));
                return nullptr;
            }

            auto* p = static_cast<std::uint8_t*>(t) + game::P().tagPayload;
            switch (src.type()) {
            case nbt::Type::Byte: {
                const auto& v = static_cast<const nbt::ByteTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::Short: {
                const auto& v = static_cast<const nbt::ShortTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::Int: {
                const auto& v = static_cast<const nbt::IntTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::Long: {
                const auto& v = static_cast<const nbt::LongTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::Float: {
                const auto& v = static_cast<const nbt::FloatTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::Double: {
                const auto& v = static_cast<const nbt::DoubleTag&>(src).value;
                return mem::safeWrite(p, &v, sizeof(v)) ? t : nullptr;
            }
            case nbt::Type::String: {
                MsvcString s;
                if (!makeString(s, static_cast<const nbt::StringTag&>(src).value,
                                /*forKey=*/false)) {
                    return nullptr;
                }
                return mem::safeWrite(p, &s, sizeof(s)) ? t : nullptr;
            }
            case nbt::Type::ByteArray:
            case nbt::Type::IntArray:
            case nbt::Type::LongArray: {
                // std::vector<T> at +0x08: {first, last, end}.
                const std::size_t elemSize =
                    src.type() == nbt::Type::ByteArray    ? 1
                    : src.type() == nbt::Type::IntArray   ? 4
                                                          : 8;
                std::size_t count = 0;
                const void* data = nullptr;
                if (src.type() == nbt::Type::ByteArray) {
                    const auto& v = static_cast<const nbt::ByteArrayTag&>(src).value;
                    count = v.size(); data = v.data();
                } else if (src.type() == nbt::Type::IntArray) {
                    const auto& v = static_cast<const nbt::IntArrayTag&>(src).value;
                    count = v.size(); data = v.data();
                } else {
                    const auto& v = static_cast<const nbt::LongArrayTag&>(src).value;
                    count = v.size(); data = v.data();
                }
                if (count == 0) return t;
                void* mem = gameAlloc(count * elemSize);
                if (!mem) return nullptr;
                std::memcpy(mem, data, count * elemSize);
                auto* first = static_cast<std::uint8_t*>(mem);
                auto* last = first + count * elemSize;
                void* vec[3] = {first, last, last};
                return mem::safeWrite(p, vec, sizeof(vec)) ? t : nullptr;
            }
            default:
                log::error("tagbuild: 未対応の型 {}", static_cast<int>(src.type()));
                return nullptr;
            }
        }

    } // namespace

    bool available() {
        return inGameCode(game::P().tagCreate) && inGameCode(game::P().putTag) && inGameCode(game::P().listAdd) && gameAllocAvailable();
    }

    void* buildCompound(const nbt::Tag& src) {
        if (!available()) {
            log::error("tagbuild: 必要な関数が解決できません");
            return nullptr;
        }
        if (!src.isCompound()) {
            log::error("tagbuild: ルートが Compound ではありません");
            return nullptr;
        }
        return buildOne(src, 0);
    }

    bool buildAndVerify(const nbt::Tag& src, void** outTag, std::string* note) {
        if (outTag) *outTag = nullptr;
        if (!available()) {
            if (note) *note = "構築に必要な関数が解決できません";
            return false;
        }

        // ---- smoke test -------------------------------------------------
        // One Byte tag, created, written and read back. If this is the step that
        // dies then `Tag::create` itself is unusable and nothing below should be
        // attempted; if it passes, a crash later is inside putTag/add.
        {
            log::info("tagbuild: スモークテスト create(1) 開始");
            auto create = reinterpret_cast<CreateFn>(game::va(game::P().tagCreate));
            void* t = nullptr;
            create(&t, 1);
            log::info("tagbuild:   作成 {:p}", t);
            if (!t) {
                if (note) *note = "Tag::create が nullptr";
                return false;
            }
            const int id = gamenbt::tagTypeId(t);
            log::info("tagbuild:   getId={}", id);
            if (id != 1) {
                if (note) *note = std::format("create(1) の型が {}", id);
                return false;
            }
            const std::uint8_t v = 7;
            if (!mem::safeWrite(static_cast<std::uint8_t*>(t) + game::P().tagPayload, &v, 1)) {
                if (note) *note = "ペイロードを書けません";
                return false;
            }
            std::uint8_t back = 0;
            if (!mem::safeRead(static_cast<std::uint8_t*>(t) + game::P().tagPayload, &back, 1) ||
                back != v) {
                if (note) *note = "ペイロードを読み戻せません";
                return false;
            }
            log::info("tagbuild:   スモークテスト OK");
        }

        void* built = buildCompound(src);
        if (!built) {
            if (note) *note = "ゲーム側タグの構築に失敗";
            return false;
        }

        // Read it back with our own reader: the ONLY trustworthy check that the
        // object we are about to hand to the game is what the SNBT said.
        gamenbt::ReadLimits limits;
        limits.maxDepth = 32;
        limits.maxElements = 20000;
        limits.maxString = 65536;
        auto back = gamenbt::readCompound(built, limits);
        if (!back) {
            if (note) *note = "構築したタグを読み戻せません";
            return false;
        }
        auto* c = static_cast<nbt::CompoundTag*>(back.get());
        // Compare STRUCTURALLY, not by SNBT text: the game's CompoundTag is a
        // key-ordered map, so reading a built tag back yields keys in
        // alphabetical order (measured 2026-12-19: a photo tag built as
        // photo_uuid/photo_owner/photo_name read back as
        // photo_name/photo_owner/photo_uuid, and a full stack built as
        // Name/Count/Damage/tag read back as Count/Damage/Name/tag). The
        // values were intact; a string compare reported a bogus mismatch and
        // blocked the apply. tagsEqual ignores compound key order while
        // still checking every key, type and value (list order included).
        if (!nbt::tagsEqual(src, *c)) {
            const std::string got = c->toSnbt();
            const std::string want = src.toSnbt();
            // Report the first difference rather than dumping two huge strings.
            std::size_t i = 0;
            while (i < got.size() && i < want.size() && got[i] == want[i]) ++i;
            if (note) {
                *note = std::format("読み戻しが一致しません (位置 {}): want '{}' got '{}'", i,
                                    want.substr(i, 60), got.substr(i, 60));
            }
            return false;
        }
        if (note) *note = std::format("構築 OK ({} エントリ)", c->size());
        if (outTag) *outTag = built;
        return true;
    }

    // Public: the game allocator, for other modules that must hand the game a
    // buffer it will free itself (e.g. a GuiMessage's std::string).
    void* gameAllocate(std::size_t size) {
        mc::perf::allocGame();
        return gameAlloc(size);
    }

} // namespace mc::tagbuild

