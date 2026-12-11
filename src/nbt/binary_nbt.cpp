//
// Moonlit NBT Client - binary NBT codec
//
#include "binary_nbt.hpp"

#include <bit>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>

namespace mc::nbt {
    namespace {

        // ------------------------------------------------------ byte writer
        class Writer {
        public:
            Writer(std::string& out, bool littleEndian)
                : out_(out), le_(littleEndian) {}

            void u8(std::uint8_t v) { out_.push_back(static_cast<char>(v)); }

            void i16(std::int16_t v) { scalar(v); }
            void i32(std::int32_t v) { scalar(v); }
            void i64(std::int64_t v) { scalar(v); }

            void f32(float v) { scalar(std::bit_cast<std::uint32_t>(v)); }
            void f64(double v) { scalar(std::bit_cast<std::uint64_t>(v)); }

            void raw(const void* p, std::size_t n) {
                out_.append(static_cast<const char*>(p), n);
            }

            void str(std::string_view s) {
                if (le_) {
                    varUInt(static_cast<std::uint32_t>(s.size()));
                } else {
                    const auto n = static_cast<std::uint16_t>(
                        s.size() > 0xFFFF ? 0xFFFF : s.size());
                    i16(static_cast<std::int16_t>(n));
                    raw(s.data(), n);
                    return;
                }
                raw(s.data(), s.size());
            }

            void varUInt(std::uint32_t v) {
                while (true) {
                    std::uint8_t b = static_cast<std::uint8_t>(v & 0x7Fu);
                    v >>= 7;
                    if (v) {
                        u8(static_cast<std::uint8_t>(b | 0x80u));
                    } else {
                        u8(b);
                        return;
                    }
                }
            }

            void varInt(std::int32_t v) {
                varUInt(std::bit_cast<std::uint32_t>(v));
            }

            [[nodiscard]] bool littleEndian() const noexcept { return le_; }

        private:
            template <typename T>
            void scalar(T v) {
                const auto u = static_cast<std::make_unsigned_t<T>>(v);
                unsigned char buf[sizeof(T)];
                for (std::size_t i = 0; i < sizeof(T); ++i) {
                    const std::size_t shiftIdx = le_ ? i : (sizeof(T) - 1 - i);
                    buf[i] = static_cast<unsigned char>((u >> (shiftIdx * 8)) & 0xFF);
                }
                raw(buf, sizeof(T));
            }

            std::string& out_;
            bool         le_;
        };

        // ------------------------------------------------------ byte reader
        class Reader {
        public:
            Reader(std::span<const std::uint8_t> data, bool littleEndian)
                : d_(data), le_(littleEndian) {}

            [[nodiscard]] bool eof() const noexcept { return pos_ >= d_.size(); }
            [[nodiscard]] std::size_t pos() const noexcept { return pos_; }
            [[nodiscard]] std::size_t remaining() const noexcept {
                return pos_ <= d_.size() ? d_.size() - pos_ : 0;
            }

            bool u8(std::uint8_t& out) {
                if (remaining() < 1) return fail("予期しない終端 (unexpected end of input)");
                out = d_[pos_++];
                return true;
            }

            template <typename T>
            bool scalar(T& out) {
                if (remaining() < sizeof(T)) {
                    return fail("スカラー値が途中で切れています (truncated scalar)");
                }
                using U = std::make_unsigned_t<T>;
                U u = 0;
                for (std::size_t i = 0; i < sizeof(T); ++i) {
                    const std::size_t shiftIdx = le_ ? i : (sizeof(T) - 1 - i);
                    u |= static_cast<U>(d_[pos_ + i]) << (shiftIdx * 8);
                }
                pos_ += sizeof(T);
                out = static_cast<T>(u);
                return true;
            }

            bool f32(float& out) {
                std::uint32_t u{};
                if (!scalar(u)) return false;
                out = std::bit_cast<float>(u);
                return true;
            }

            bool f64(double& out) {
                std::uint64_t u{};
                if (!scalar(u)) return false;
                out = std::bit_cast<double>(u);
                return true;
            }

            bool str(std::string& out) {
                std::uint32_t len = 0;
                if (le_) {
                    std::uint32_t v{};
                    if (!varUInt(v)) return false;
                    len = v;
                } else {
                    std::uint16_t n{};
                    if (!scalar(n)) return false;
                    len = n;
                }
                if (len > remaining()) {
                    return fail("文字列長が残りサイズを超えています (string length exceeds input)");
                }
                out.assign(reinterpret_cast<const char*>(d_.data() + pos_), len);
                pos_ += len;
                return true;
            }

            bool varUInt(std::uint32_t& out) {
                std::uint32_t result = 0;
                int shift = 0;
                while (true) {
                    std::uint8_t b{};
                    if (!u8(b)) return false;
                    result |= static_cast<std::uint32_t>(b & 0x7Fu) << shift;
                    if ((b & 0x80u) == 0) break;
                    shift += 7;
                    if (shift > 35) return fail("varint が長すぎます (varint too long)");
                }
                out = result;
                return true;
            }

            bool varInt(std::int32_t& out) {
                std::uint32_t u{};
                if (!varUInt(u)) return false;
                out = std::bit_cast<std::int32_t>(u);
                return true;
            }

            void skip(std::size_t n) { pos_ += n; }

            bool fail(std::string msg) {
                if (err_.ok) {
                    err_.ok = false;
                    err_.message = std::move(msg);
                    err_.offset = pos_;
                }
                return false;
            }

            [[nodiscard]] const BinaryError& error() const noexcept { return err_; }
            [[nodiscard]] bool ok() const noexcept { return err_.ok; }
            [[nodiscard]] bool littleEndian() const noexcept { return le_; }

        private:
            std::span<const std::uint8_t> d_;
            std::size_t                   pos_{0};
            bool                          le_;
            BinaryError                   err_{};
        };

        constexpr std::size_t kMaxDepth = 512;
        // Guards against hostile inputs claiming billions of elements.
        constexpr std::size_t kMaxElements = 1u << 24;

        // ------------------------------------------------------ write
        bool writePayload(const Tag& t, Writer& w, int depth);

        // Writes a compound's body: one <type><name><payload> triple per entry,
        // terminated by TAG_End.
        bool writeCompoundBody(const CompoundTag& c, Writer& w, int depth) {
            for (const auto& [k, v] : c.entries()) {
                if (!v) continue;
                w.u8(static_cast<std::uint8_t>(v->type()));
                w.str(k);
                if (!writePayload(*v, w, depth + 1)) return false;
            }
            w.u8(static_cast<std::uint8_t>(Type::End));
            return true;
        }

        bool writePayload(const Tag& t, Writer& w, int depth) {
            if (depth > static_cast<int>(kMaxDepth)) return false;

            switch (t.type()) {
            case Type::Byte:
                w.u8(static_cast<std::uint8_t>(static_cast<const ByteTag&>(t).value));
                return true;
            case Type::Short:
                w.i16(static_cast<const ShortTag&>(t).value);
                return true;
            case Type::Int:
                w.i32(static_cast<const IntTag&>(t).value);
                return true;
            case Type::Long:
                w.i64(static_cast<const LongTag&>(t).value);
                return true;
            case Type::Float:
                w.f32(static_cast<const FloatTag&>(t).value);
                return true;
            case Type::Double:
                w.f64(static_cast<const DoubleTag&>(t).value);
                return true;
            case Type::String:
                w.str(static_cast<const StringTag&>(t).value);
                return true;
            case Type::ByteArray: {
                const auto& a = static_cast<const ByteArrayTag&>(t).value;
                if (w.littleEndian()) w.varUInt(static_cast<std::uint32_t>(a.size()));
                else                 w.i32(static_cast<std::int32_t>(a.size()));
                for (const auto v : a) w.u8(static_cast<std::uint8_t>(v));
                return true;
            }
            case Type::IntArray: {
                const auto& a = static_cast<const IntArrayTag&>(t).value;
                if (w.littleEndian()) w.varUInt(static_cast<std::uint32_t>(a.size()));
                else                 w.i32(static_cast<std::int32_t>(a.size()));
                for (const auto v : a) w.i32(v);
                return true;
            }
            case Type::LongArray: {
                const auto& a = static_cast<const LongArrayTag&>(t).value;
                if (w.littleEndian()) w.varUInt(static_cast<std::uint32_t>(a.size()));
                else                 w.i32(static_cast<std::int32_t>(a.size()));
                for (const auto v : a) w.i64(v);
                return true;
            }
            case Type::List: {
                const auto& l = static_cast<const ListTag&>(t);
                w.u8(static_cast<std::uint8_t>(l.elementType()));
                if (w.littleEndian()) w.varUInt(static_cast<std::uint32_t>(l.size()));
                else                 w.i32(static_cast<std::int32_t>(l.size()));
                for (const auto& e : l.items()) {
                    if (!e) continue;
                    if (!writePayload(*e, w, depth + 1)) return false;
                }
                return true;
            }
            case Type::Compound:
                return writeCompoundBody(static_cast<const CompoundTag&>(t), w, depth);
            default:
                return false;
            }
        }

        // ------------------------------------------------------ read
        bool readPayload(Reader& r, Type type, TagPtr& out, int depth);

        bool readCompoundBody(Reader& r, CompoundTag& c, int depth) {
            std::size_t elements = 0;
            while (true) {
                std::uint8_t id{};
                if (!r.u8(id)) return false;

                if (id == static_cast<std::uint8_t>(Type::End)) return true;
                if (!isKnownType(id)) {
                    return r.fail(std::format("不明なタグ型 {} (unknown tag id {})", id, id));
                }
                if (++elements > kMaxElements) {
                    return r.fail("要素数が多すぎます (too many elements)");
                }

                std::string name;
                if (!r.str(name)) return false;

                TagPtr child;
                if (!readPayload(r, static_cast<Type>(id), child, depth + 1)) return false;
                if (!child) return r.fail("タグの読み込みに失敗しました (failed to read tag)");
                c.put(std::move(name), std::move(child));
            }
        }

        bool readPayload(Reader& r, Type type, TagPtr& out, int depth) {
            if (depth > static_cast<int>(kMaxDepth)) {
                return r.fail("ネストが深すぎます (nesting too deep)");
            }

            switch (type) {
            case Type::Byte: {
                std::uint8_t v{};
                if (!r.u8(v)) return false;
                out = std::make_unique<ByteTag>(static_cast<std::int8_t>(v));
                return true;
            }
            case Type::Short: {
                std::int16_t v{};
                if (!r.scalar(v)) return false;
                out = std::make_unique<ShortTag>(v);
                return true;
            }
            case Type::Int: {
                std::int32_t v{};
                if (!r.scalar(v)) return false;
                out = std::make_unique<IntTag>(v);
                return true;
            }
            case Type::Long: {
                std::int64_t v{};
                if (!r.scalar(v)) return false;
                out = std::make_unique<LongTag>(v);
                return true;
            }
            case Type::Float: {
                float v{};
                if (!r.f32(v)) return false;
                out = std::make_unique<FloatTag>(v);
                return true;
            }
            case Type::Double: {
                double v{};
                if (!r.f64(v)) return false;
                out = std::make_unique<DoubleTag>(v);
                return true;
            }
            case Type::String: {
                std::string v;
                if (!r.str(v)) return false;
                out = std::make_unique<StringTag>(std::move(v));
                return true;
            }
            case Type::ByteArray: {
                std::int32_t n{};
                if (r.littleEndian()) {
                    std::uint32_t u{};
                    if (!r.varUInt(u)) return false;
                    n = static_cast<std::int32_t>(u);
                } else {
                    if (!r.scalar(n)) return false;
                }
                if (n < 0 || static_cast<std::size_t>(n) > r.remaining()) {
                    return r.fail("ByteArray の要素数が不正です (bad ByteArray length)");
                }
                ByteArrayTag::value_type v(static_cast<std::size_t>(n));
                for (auto& b : v) {
                    std::uint8_t x{};
                    if (!r.u8(x)) return false;
                    b = static_cast<std::int8_t>(x);
                }
                out = std::make_unique<ByteArrayTag>(std::move(v));
                return true;
            }
            case Type::IntArray: {
                std::int32_t n{};
                if (r.littleEndian()) {
                    std::uint32_t u{};
                    if (!r.varUInt(u)) return false;
                    n = static_cast<std::int32_t>(u);
                } else {
                    if (!r.scalar(n)) return false;
                }
                if (n < 0 || static_cast<std::size_t>(n) * 4 > r.remaining()) {
                    return r.fail("IntArray の要素数が不正です (bad IntArray length)");
                }
                IntArrayTag::value_type v(static_cast<std::size_t>(n));
                for (auto& x : v) {
                    if (!r.scalar(x)) return false;
                }
                out = std::make_unique<IntArrayTag>(std::move(v));
                return true;
            }
            case Type::LongArray: {
                std::int32_t n{};
                if (r.littleEndian()) {
                    std::uint32_t u{};
                    if (!r.varUInt(u)) return false;
                    n = static_cast<std::int32_t>(u);
                } else {
                    if (!r.scalar(n)) return false;
                }
                if (n < 0 || static_cast<std::size_t>(n) * 8 > r.remaining()) {
                    return r.fail("LongArray の要素数が不正です (bad LongArray length)");
                }
                LongArrayTag::value_type v(static_cast<std::size_t>(n));
                for (auto& x : v) {
                    if (!r.scalar(x)) return false;
                }
                out = std::make_unique<LongArrayTag>(std::move(v));
                return true;
            }
            case Type::List: {
                std::uint8_t elemId{};
                if (!r.u8(elemId)) return false;
                if (!isKnownType(elemId)) {
                    return r.fail(std::format("不明なリスト要素型 {} (unknown list element id)", elemId));
                }
                std::int32_t n{};
                if (r.littleEndian()) {
                    std::uint32_t u{};
                    if (!r.varUInt(u)) return false;
                    n = static_cast<std::int32_t>(u);
                } else {
                    if (!r.scalar(n)) return false;
                }
                if (n < 0) return r.fail("リスト長が負です (negative list length)");
                if (static_cast<std::size_t>(n) > kMaxElements) {
                    return r.fail("リスト長が大きすぎます (list too long)");
                }

                auto list = std::make_unique<ListTag>(static_cast<Type>(elemId));
                for (std::int32_t i = 0; i < n; ++i) {
                    TagPtr e;
                    if (!readPayload(r, static_cast<Type>(elemId), e, depth + 1)) return false;
                    list->items().push_back(std::move(e));
                }
                out = std::move(list);
                return true;
            }
            case Type::Compound: {
                auto c = std::make_unique<CompoundTag>();
                if (!readCompoundBody(r, *c, depth)) return false;
                out = std::move(c);
                return true;
            }
            default:
                return r.fail(std::format("未対応のタグ型 {} (unsupported tag type)", static_cast<int>(type)));
            }
        }

        // ------------------------------------------------------ public
        void writeImpl(const Tag& tag, std::string& out, std::string_view rootName, bool le) {
            Writer w(out, le);
            if (tag.isCompound()) {
                w.u8(static_cast<std::uint8_t>(Type::Compound));
                w.str(rootName);
                writeCompoundBody(static_cast<const CompoundTag&>(tag), w, 0);
                return;
            }
            w.u8(static_cast<std::uint8_t>(tag.type()));
            w.str(rootName);
            writePayload(tag, w, 0);
        }

        BinaryReadResult readImpl(std::span<const std::uint8_t> data, bool le) {
            BinaryReadResult res;
            Reader r(data, le);

            std::uint8_t id{};
            if (!r.u8(id)) {
                res.error = r.error();
                return res;
            }
            if (id == static_cast<std::uint8_t>(Type::End)) {
                res.tag = std::make_unique<CompoundTag>();
                res.consumed = r.pos();
                return res;
            }
            if (!isKnownType(id)) {
                r.fail(std::format("不明なルートタグ型 {} (unknown root tag id {})", id, id));
                res.error = r.error();
                return res;
            }

            std::string name;
            if (!r.str(name)) {
                res.error = r.error();
                return res;
            }

            TagPtr t;
            if (!readPayload(r, static_cast<Type>(id), t, 0)) {
                res.error = r.error();
                return res;
            }

            res.tag = std::move(t);
            res.consumed = r.pos();
            return res;
        }

    } // namespace

    void writeClassic(const Tag& tag, std::string& out, std::string_view rootName) {
        writeImpl(tag, out, rootName, /*le=*/false);
    }

    void writeNetwork(const Tag& tag, std::string& out, std::string_view rootName) {
        writeImpl(tag, out, rootName, /*le=*/true);
    }

    BinaryReadResult readClassic(std::span<const std::uint8_t> data) {
        return readImpl(data, /*le=*/false);
    }

    BinaryReadResult readNetwork(std::span<const std::uint8_t> data) {
        return readImpl(data, /*le=*/true);
    }

    std::string toHex(std::span<const std::uint8_t> data, std::size_t maxBytes) {
        std::string out;
        const std::size_t n = std::min(data.size(), maxBytes);
        out.reserve(n * 3 + 8);
        char buf[4];
        for (std::size_t i = 0; i < n; ++i) {
            if (i) out += ' ';
            std::snprintf(buf, sizeof(buf), "%02X", data[i]);
            out += buf;
        }
        if (data.size() > n) out += std::format(" ... (+{} bytes)", data.size() - n);
        return out;
    }

    std::string describeBinary(std::span<const std::uint8_t> data) {
        auto r = readClassic(data);
        if (!r.good()) {
            return std::format("binary NBT parse failed at offset {}: {}",
                               r.error.offset, r.error.message);
        }
        return std::format("{} bytes -> {}", r.consumed, r.tag->describe());
    }

} // namespace mc::nbt
