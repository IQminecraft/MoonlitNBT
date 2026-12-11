#pragma once
//
// Moonlit NBT Client - in-memory NBT tag model
//
// This is a self-contained reimplementation of Minecraft Bedrock's `Tag`
// hierarchy. It is used for:
//   * parsing / printing Mojangson (SNBT)
//   * reading / writing binary NBT (the network & on-disk encoding)
//   * acting as a layout-independent mirror of a live game CompoundTag
//
// The layout of the classes here is deliberately NOT the game's layout; if you
// need to hand a tag back to the game, go through the game's own
// Mojangson::parseTag (see client/game_nbt).
//
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mc::nbt {

    enum class Type : std::uint8_t {
        End       = 0,
        Byte      = 1,
        Short     = 2,
        Int       = 3,
        Long      = 4,
        Float     = 5,
        Double    = 6,
        ByteArray = 7,
        String    = 8,
        List      = 9,
        Compound  = 10,
        IntArray  = 11,
        LongArray = 12,
        Invalid   = 0xFF,
    };

    [[nodiscard]] std::string_view typeName(Type t) noexcept;
    [[nodiscard]] Type             typeFromId(std::uint8_t id) noexcept;
    [[nodiscard]] bool             isKnownType(std::uint8_t id) noexcept;

    class Tag;
    using TagPtr = std::unique_ptr<Tag>;

    // ------------------------------------------------------------------ Tag
    class Tag {
    public:
        Tag()          = default;
        virtual ~Tag() = default;

        Tag(const Tag&)            = delete;
        Tag& operator=(const Tag&) = delete;

        [[nodiscard]] virtual Type   type() const noexcept = 0;
        [[nodiscard]] virtual TagPtr clone() const         = 0;

        // Mojangson (SNBT), e.g. `{Count:1b,display:{Name:"hi"}}`.
        virtual void print(std::string& out) const = 0;
        [[nodiscard]] std::string toSnbt() const;

        [[nodiscard]] std::string describe() const;

        // Convenience downcasts. Return nullptr when the type does not match.
        template <typename T> [[nodiscard]] T*       as() noexcept;
        template <typename T> [[nodiscard]] const T* as() const noexcept;

        // Type predicates.
        [[nodiscard]] bool isCompound() const noexcept { return type() == Type::Compound; }
        [[nodiscard]] bool isList()     const noexcept { return type() == Type::List; }
        [[nodiscard]] bool isArray()    const noexcept {
            const auto t = type();
            return t == Type::ByteArray || t == Type::IntArray || t == Type::LongArray;
        }
        [[nodiscard]] bool isNumber() const noexcept {
            switch (type()) {
            case Type::Byte: case Type::Short: case Type::Int:
            case Type::Long: case Type::Float: case Type::Double:
                return true;
            default:
                return false;
            }
        }
    };

    // ------------------------------------------------------------ leaf tags
    class ByteTag final : public Tag {
    public:
        using value_type = std::int8_t;
        value_type value{};

        ByteTag() = default;
        explicit ByteTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Byte; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<ByteTag>(value); }
        void print(std::string& out) const override;
    };

    class ShortTag final : public Tag {
    public:
        using value_type = std::int16_t;
        value_type value{};

        ShortTag() = default;
        explicit ShortTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Short; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<ShortTag>(value); }
        void print(std::string& out) const override;
    };

    class IntTag final : public Tag {
    public:
        using value_type = std::int32_t;
        value_type value{};

        IntTag() = default;
        explicit IntTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Int; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<IntTag>(value); }
        void print(std::string& out) const override;
    };

    class LongTag final : public Tag {
    public:
        using value_type = std::int64_t;
        value_type value{};

        LongTag() = default;
        explicit LongTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Long; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<LongTag>(value); }
        void print(std::string& out) const override;
    };

    class FloatTag final : public Tag {
    public:
        using value_type = float;
        value_type value{};

        FloatTag() = default;
        explicit FloatTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Float; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<FloatTag>(value); }
        void print(std::string& out) const override;
    };

    class DoubleTag final : public Tag {
    public:
        using value_type = double;
        value_type value{};

        DoubleTag() = default;
        explicit DoubleTag(value_type v) : value(v) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::Double; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<DoubleTag>(value); }
        void print(std::string& out) const override;
    };

    class StringTag final : public Tag {
    public:
        using value_type = std::string;
        value_type value;

        StringTag() = default;
        explicit StringTag(std::string v) : value(std::move(v)) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::String; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<StringTag>(value); }
        void print(std::string& out) const override;
    };

    // ----------------------------------------------------------- array tags
    class ByteArrayTag final : public Tag {
    public:
        using value_type = std::vector<std::int8_t>;
        value_type value;

        ByteArrayTag() = default;
        explicit ByteArrayTag(value_type v) : value(std::move(v)) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::ByteArray; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<ByteArrayTag>(value); }
        void print(std::string& out) const override;
    };

    class IntArrayTag final : public Tag {
    public:
        using value_type = std::vector<std::int32_t>;
        value_type value;

        IntArrayTag() = default;
        explicit IntArrayTag(value_type v) : value(std::move(v)) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::IntArray; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<IntArrayTag>(value); }
        void print(std::string& out) const override;
    };

    class LongArrayTag final : public Tag {
    public:
        using value_type = std::vector<std::int64_t>;
        value_type value;

        LongArrayTag() = default;
        explicit LongArrayTag(value_type v) : value(std::move(v)) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::LongArray; }
        [[nodiscard]] TagPtr clone() const override { return std::make_unique<LongArrayTag>(value); }
        void print(std::string& out) const override;
    };

    // ------------------------------------------------------------ ListTag
    // Bedrock lists are homogeneous (all elements share one Type), exactly like
    // the binary format. `elementType` is End for an empty list.
    class ListTag final : public Tag {
    public:
        ListTag() = default;
        explicit ListTag(Type elementType) : elementType_(elementType) {}

        [[nodiscard]] Type   type() const noexcept override { return Type::List; }
        [[nodiscard]] TagPtr clone() const override;

        [[nodiscard]] Type elementType() const noexcept { return elementType_; }

        [[nodiscard]] std::size_t          size()  const noexcept { return items_.size(); }
        [[nodiscard]] bool                 empty() const noexcept { return items_.empty(); }
        [[nodiscard]] Tag*                 at(std::size_t i) noexcept;
        [[nodiscard]] const Tag*           at(std::size_t i) const noexcept;
        [[nodiscard]] std::vector<TagPtr>& items() noexcept { return items_; }
        [[nodiscard]] const std::vector<TagPtr>& items() const noexcept { return items_; }

        void clear() noexcept;

        // Appends and keeps elementType_ consistent. Returns false when the tag
        // type conflicts with an already-established non-empty element type.
        bool add(TagPtr tag);
        bool add(TagPtr tag, bool coerce);

        // Rebuilds every element as `to`, which must be a numeric type. Returns
        // false (leaving the list untouched) when any element is not numeric.
        bool retypeNumeric(Type to);

        void print(std::string& out) const override;

    private:
        Type                elementType_{Type::End};
        std::vector<TagPtr> items_;
    };

    // -------------------------------------------------------- CompoundTag
    class CompoundTag final : public Tag {
    public:
        using Storage = std::vector<std::pair<std::string, TagPtr>>;

        CompoundTag() = default;

        [[nodiscard]] Type   type() const noexcept override { return Type::Compound; }
        [[nodiscard]] TagPtr clone() const override;

        [[nodiscard]] std::size_t size()  const noexcept { return entries_.size(); }
        [[nodiscard]] bool        empty() const noexcept { return entries_.empty(); }

        [[nodiscard]] const Storage& entries() const noexcept { return entries_; }

        [[nodiscard]] Tag*       get(std::string_view key) noexcept;
        [[nodiscard]] const Tag* get(std::string_view key) const noexcept;

        [[nodiscard]] bool contains(std::string_view key) const noexcept {
            return get(key) != nullptr;
        }

        // Overwrites an existing key in place (preserving its position) or
        // appends. Returns the stored tag pointer.
        Tag* put(std::string key, TagPtr tag);

        template <typename T, typename... A>
        T* putNew(std::string key, A&&... args) {
            auto t = std::make_unique<T>(std::forward<A>(args)...);
            T* raw = t.get();
            put(std::move(key), std::move(t));
            return raw;
        }

        bool erase(std::string_view key);
        void clear() noexcept { entries_.clear(); }

        // Typed accessors: return nullptr on missing key or wrong type.
        [[nodiscard]] ByteTag*   getByte(std::string_view k) noexcept;
        [[nodiscard]] ShortTag*  getShort(std::string_view k) noexcept;
        [[nodiscard]] IntTag*    getInt(std::string_view k) noexcept;
        [[nodiscard]] LongTag*   getLong(std::string_view k) noexcept;
        [[nodiscard]] FloatTag*  getFloat(std::string_view k) noexcept;
        [[nodiscard]] DoubleTag* getDouble(std::string_view k) noexcept;
        [[nodiscard]] StringTag* getString(std::string_view k) noexcept;
        [[nodiscard]] ListTag*     getList(std::string_view k) noexcept;
        [[nodiscard]] CompoundTag* getCompound(std::string_view k) noexcept;

        [[nodiscard]] const ByteTag*   getByte(std::string_view k) const noexcept;
        [[nodiscard]] const ShortTag*  getShort(std::string_view k) const noexcept;
        [[nodiscard]] const IntTag*    getInt(std::string_view k) const noexcept;
        [[nodiscard]] const LongTag*   getLong(std::string_view k) const noexcept;
        [[nodiscard]] const FloatTag*  getFloat(std::string_view k) const noexcept;
        [[nodiscard]] const DoubleTag* getDouble(std::string_view k) const noexcept;
        [[nodiscard]] const StringTag* getString(std::string_view k) const noexcept;
        [[nodiscard]] const ListTag*     getList(std::string_view k) const noexcept;
        [[nodiscard]] const CompoundTag* getCompound(std::string_view k) const noexcept;

        // Scalar convenience getters with defaults.
        [[nodiscard]] std::int8_t   getByteOr(std::string_view k, std::int8_t d = 0) const noexcept;
        [[nodiscard]] std::int32_t  getIntOr(std::string_view k, std::int32_t d = 0) const noexcept;
        [[nodiscard]] std::int64_t  getLongOr(std::string_view k, std::int64_t d = 0) const noexcept;
        [[nodiscard]] float         getFloatOr(std::string_view k, float d = 0.f) const noexcept;
        [[nodiscard]] double        getDoubleOr(std::string_view k, double d = 0.0) const noexcept;
        [[nodiscard]] std::string   getStringOr(std::string_view k, std::string d = {}) const;

        void print(std::string& out) const override;

    private:
        Storage entries_;
    };

    // ------------------------------------------------------------ factories
    [[nodiscard]] TagPtr makeTag(Type t);
    [[nodiscard]] TagPtr makeTagFromId(std::uint8_t id);

    // ------------------------------------------------------------- helpers
    // Escapes / unescapes a Mojangson string body (without the surrounding
    // quotes).
    [[nodiscard]] std::string escapeSnbtString(std::string_view s);
    [[nodiscard]] bool        needsQuotes(std::string_view s) noexcept;

    // Compares two tags structurally.
    [[nodiscard]] bool tagsEqual(const Tag& a, const Tag& b) noexcept;

} // namespace mc::nbt
