//
// Moonlit NBT Client - in-memory NBT tag model
//
#include "tag.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

namespace mc::nbt {
    namespace {

        // ------------------------------------------------------- number fmt
        // Bedrock prints floats/doubles in a compact form that round-trips.
        // %.9g / %.17g is the shortest precision that guarantees round-trip.
        void appendFloat(std::string& out, float v, char suffix) {
            if (std::isnan(v)) {
                out += "NaN";
            } else if (std::isinf(v)) {
                out += v < 0 ? "-Infinity" : "Infinity";
            } else {
                char buf[40];
                const int n = std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(v));
                out.append(buf, static_cast<std::size_t>(n < 0 ? 0 : n));
            }
            out += suffix;
        }

        void appendDouble(std::string& out, double v, char suffix) {
            if (std::isnan(v)) {
                out += "NaN";
            } else if (std::isinf(v)) {
                out += v < 0 ? "-Infinity" : "Infinity";
            } else {
                char buf[40];
                const int n = std::snprintf(buf, sizeof(buf), "%.17g", v);
                out.append(buf, static_cast<std::size_t>(n < 0 ? 0 : n));
            }
            out += suffix;
        }

        void appendInt(std::string& out, std::int64_t v, char suffix) {
            char buf[24];
            const auto r = std::to_chars(buf, buf + sizeof(buf), v);
            out.append(buf, static_cast<std::size_t>(r.ptr - buf));
            if (suffix) out += suffix;
        }

        // A key token may be bare as long as it holds no grammar characters.
        // Keys are never ambiguous with numbers (they are always followed by
        // ':'), so no numeric/literal checks are applied here.
        bool isSimpleSnbtKey(std::string_view s) noexcept {
            if (s.empty()) return false;
            for (const char c : s) {
                const auto uc = static_cast<unsigned char>(c);
                if (uc < 0x20 || uc == 0x7F) return false;
                switch (c) {
                case '"': case '\'': case '\\': case '{': case '}':
                case '[': case ']':  case ':':  case ',':
                case ' ': case '\t': case '\n': case '\r': case '\f': case '\v':
                    return false;
                default:
                    break;
                }
            }
            return true;
        }

        // A bare string *value*. Values are ambiguous with numbers, booleans and
        // suffixes, so anything that could re-parse as one, or that contains a
        // delimiter/whitespace, must be quoted for print -> parse round-trip.
        bool isSimpleSnbtString(std::string_view s) noexcept {
            if (s.empty()) return false;

            for (const char c : s) {
                const auto uc = static_cast<unsigned char>(c);
                if (uc < 0x20 || uc == 0x7F) return false;
                switch (c) {
                case '"': case '\'': case '\\': case '{': case '}':
                case '[': case ']':  case ':':  case ',':
                case ' ': case '\t': case '\n': case '\r': case '\f': case '\v':
                    return false;
                default:
                    break;
                }
            }

            // Literals the parser would reinterpret.
            if (s == "true" || s == "false" || s == "TRUE" || s == "FALSE" ||
                s == "True" || s == "False" || s == "NaN" ||
                s == "Infinity" || s == "-Infinity") {
                return false;
            }

            // Leading digit/sign/dot => would parse as a number.
            const char f = s.front();
            if (f == '-' || f == '+' || f == '.' || (f >= '0' && f <= '9')) return false;

            // Trailing type suffix => would change the tag type.
            switch (s.back()) {
            case 'b': case 'B': case 's': case 'S': case 'l': case 'L':
            case 'f': case 'F': case 'd': case 'D':
                return false;
            default:
                break;
            }

            return true;
        }

        void printKey(std::string& out, std::string_view key) {
            if (isSimpleSnbtKey(key)) {
                out.append(key);
            } else {
                out += '"';
                out += escapeSnbtString(key);
                out += '"';
            }
        }

    } // namespace

    // ---------------------------------------------------------- type names
    std::string_view typeName(Type t) noexcept {
        switch (t) {
        case Type::End:       return "TAG_End";
        case Type::Byte:      return "TAG_Byte";
        case Type::Short:     return "TAG_Short";
        case Type::Int:       return "TAG_Int";
        case Type::Long:      return "TAG_Long";
        case Type::Float:     return "TAG_Float";
        case Type::Double:    return "TAG_Double";
        case Type::ByteArray: return "TAG_Byte_Array";
        case Type::String:    return "TAG_String";
        case Type::List:      return "TAG_List";
        case Type::Compound:  return "TAG_Compound";
        case Type::IntArray:  return "TAG_Int_Array";
        case Type::LongArray: return "TAG_Long_Array";
        case Type::Invalid:   return "TAG_Invalid";
        }
        return "TAG_Unknown";
    }

    Type typeFromId(std::uint8_t id) noexcept {
        return id <= 12 ? static_cast<Type>(id) : Type::Invalid;
    }

    bool isKnownType(std::uint8_t id) noexcept {
        return id <= 12;
    }

    // ------------------------------------------------------------ Tag base
    std::string Tag::toSnbt() const {
        std::string out;
        out.reserve(256);
        print(out);
        return out;
    }

    std::string Tag::describe() const {
        std::string out;
        out += typeName(type());
        if (const auto* l = as<ListTag>()) {
            out += "(";
            out += typeName(l->elementType());
            out += " x";
            out += std::to_string(l->size());
            out += ")";
        } else if (const auto* c = as<CompoundTag>()) {
            out += "(";
            out += std::to_string(c->size());
            out += " entries)";
        } else if (const auto* s = as<StringTag>()) {
            out += "(";
            out += std::to_string(s->value.size());
            out += " chars)";
        }
        return out;
    }

    template <typename T> T* Tag::as() noexcept {
        return dynamic_cast<T*>(this);
    }
    template <typename T> const T* Tag::as() const noexcept {
        return dynamic_cast<const T*>(this);
    }

    // Explicit instantiations so the template bodies can live in this TU.
#define ML_INSTANTIATE_AS(T)                                    \
    template T*       Tag::as<T>() noexcept;                    \
    template const T* Tag::as<T>() const noexcept;
    ML_INSTANTIATE_AS(ByteTag)
    ML_INSTANTIATE_AS(ShortTag)
    ML_INSTANTIATE_AS(IntTag)
    ML_INSTANTIATE_AS(LongTag)
    ML_INSTANTIATE_AS(FloatTag)
    ML_INSTANTIATE_AS(DoubleTag)
    ML_INSTANTIATE_AS(StringTag)
    ML_INSTANTIATE_AS(ByteArrayTag)
    ML_INSTANTIATE_AS(IntArrayTag)
    ML_INSTANTIATE_AS(LongArrayTag)
    ML_INSTANTIATE_AS(ListTag)
    ML_INSTANTIATE_AS(CompoundTag)
#undef ML_INSTANTIATE_AS

    // ------------------------------------------------------------ leaf tags
    void ByteTag::print(std::string& out) const {
        appendInt(out, value, 'b');
    }

    void ShortTag::print(std::string& out) const {
        appendInt(out, value, 's');
    }

    void IntTag::print(std::string& out) const {
        appendInt(out, value, '\0');
    }

    void LongTag::print(std::string& out) const {
        appendInt(out, value, 'L');
    }

    void FloatTag::print(std::string& out) const {
        appendFloat(out, value, 'f');
    }

    void DoubleTag::print(std::string& out) const {
        appendDouble(out, value, 'd');
    }

    // Vanilla always emits string values in quotes (Java's StringTag::toString
    // and Bedrock's StringTag::write both do), so we match that exactly.
    void StringTag::print(std::string& out) const {
        out += '"';
        out += escapeSnbtString(value);
        out += '"';
    }

    // ----------------------------------------------------------- array tags
    // Bedrock/Java print arrays as `[B;1b,2b]`, `[I;1,2]`, `[L;1L,2L]`.
    void ByteArrayTag::print(std::string& out) const {
        out += "[B;";
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i) out += ',';
            appendInt(out, value[i], 'b');
        }
        out += ']';
    }

    void IntArrayTag::print(std::string& out) const {
        out += "[I;";
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i) out += ',';
            appendInt(out, value[i], '\0');
        }
        out += ']';
    }

    void LongArrayTag::print(std::string& out) const {
        out += "[L;";
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (i) out += ',';
            appendInt(out, value[i], 'L');
        }
        out += ']';
    }

    // ------------------------------------------------------------- ListTag
    TagPtr ListTag::clone() const {
        auto out = std::make_unique<ListTag>(elementType_);
        out->items_.reserve(items_.size());
        for (const auto& it : items_) {
            out->items_.push_back(it ? it->clone() : nullptr);
        }
        return out;
    }

    Tag* ListTag::at(std::size_t i) noexcept {
        return i < items_.size() ? items_[i].get() : nullptr;
    }

    const Tag* ListTag::at(std::size_t i) const noexcept {
        return i < items_.size() ? items_[i].get() : nullptr;
    }

    void ListTag::clear() noexcept {
        items_.clear();
        elementType_ = Type::End;
    }

    bool ListTag::add(TagPtr tag) {
        return add(std::move(tag), /*coerce=*/false);
    }

    bool ListTag::add(TagPtr tag, bool coerce) {
        if (!tag) return false;

        if (items_.empty()) {
            elementType_ = tag->type();
            items_.push_back(std::move(tag));
            return true;
        }
        if (tag->type() != elementType_) {
            if (!coerce) return false;
            return false; // coercion between unrelated types is not attempted
        }
        items_.push_back(std::move(tag));
        return true;
    }

    void ListTag::print(std::string& out) const {
        out += '[';
        for (std::size_t i = 0; i < items_.size(); ++i) {
            if (i) out += ',';
            if (items_[i]) items_[i]->print(out);
        }
        out += ']';
    }

    namespace {

        std::optional<double> numericValueOf(const Tag* t) {
            if (!t) return std::nullopt;
            switch (t->type()) {
            case Type::Byte:   return static_cast<double>(static_cast<const ByteTag*>(t)->value);
            case Type::Short:  return static_cast<double>(static_cast<const ShortTag*>(t)->value);
            case Type::Int:    return static_cast<double>(static_cast<const IntTag*>(t)->value);
            case Type::Long:   return static_cast<double>(static_cast<const LongTag*>(t)->value);
            case Type::Float:  return static_cast<double>(static_cast<const FloatTag*>(t)->value);
            case Type::Double: return static_cast<const DoubleTag*>(t)->value;
            default:           return std::nullopt;
            }
        }

        bool isNumericType(Type t) noexcept {
            switch (t) {
            case Type::Byte: case Type::Short: case Type::Int:
            case Type::Long: case Type::Float: case Type::Double:
                return true;
            default:
                return false;
            }
        }

    } // namespace

    bool ListTag::retypeNumeric(Type to) {
        if (items_.empty()) {
            if (!isNumericType(to)) return false;
            elementType_ = to;
            return true;
        }
        if (!isNumericType(to)) return false;

        std::vector<TagPtr> rebuilt;
        rebuilt.reserve(items_.size());
        for (const auto& it : items_) {
            const auto v = numericValueOf(it.get());
            if (!v) return false;
            switch (to) {
            case Type::Byte:   rebuilt.push_back(std::make_unique<ByteTag>(static_cast<std::int8_t>(*v))); break;
            case Type::Short:  rebuilt.push_back(std::make_unique<ShortTag>(static_cast<std::int16_t>(*v))); break;
            case Type::Int:    rebuilt.push_back(std::make_unique<IntTag>(static_cast<std::int32_t>(*v))); break;
            case Type::Long:   rebuilt.push_back(std::make_unique<LongTag>(static_cast<std::int64_t>(*v))); break;
            case Type::Float:  rebuilt.push_back(std::make_unique<FloatTag>(static_cast<float>(*v))); break;
            case Type::Double: rebuilt.push_back(std::make_unique<DoubleTag>(*v)); break;
            default: return false;
            }
        }
        items_ = std::move(rebuilt);
        elementType_ = to;
        return true;
    }

    // --------------------------------------------------------- CompoundTag
    TagPtr CompoundTag::clone() const {
        auto out = std::make_unique<CompoundTag>();
        out->entries_.reserve(entries_.size());
        for (const auto& [k, v] : entries_) {
            out->entries_.emplace_back(k, v ? v->clone() : nullptr);
        }
        return out;
    }

    Tag* CompoundTag::get(std::string_view key) noexcept {
        for (auto& [k, v] : entries_) {
            if (k == key) return v.get();
        }
        return nullptr;
    }

    const Tag* CompoundTag::get(std::string_view key) const noexcept {
        for (const auto& [k, v] : entries_) {
            if (k == key) return v.get();
        }
        return nullptr;
    }

    Tag* CompoundTag::put(std::string key, TagPtr tag) {
        for (auto& [k, v] : entries_) {
            if (k == key) {
                v = std::move(tag);
                return v.get();
            }
        }
        entries_.emplace_back(std::move(key), std::move(tag));
        return entries_.back().second.get();
    }

    bool CompoundTag::erase(std::string_view key) {
        const auto it = std::find_if(entries_.begin(), entries_.end(),
                                     [&](const auto& p) { return p.first == key; });
        if (it == entries_.end()) return false;
        entries_.erase(it);
        return true;
    }

#define ML_COMPOUND_TYPED_GETTER(Fn, Cls)                          \
    Cls* CompoundTag::Fn(std::string_view k) noexcept {            \
        return dynamic_cast<Cls*>(get(k));                         \
    }                                                              \
    const Cls* CompoundTag::Fn(std::string_view k) const noexcept { \
        return dynamic_cast<const Cls*>(get(k));                   \
    }
    ML_COMPOUND_TYPED_GETTER(getByte, ByteTag)
    ML_COMPOUND_TYPED_GETTER(getShort, ShortTag)
    ML_COMPOUND_TYPED_GETTER(getInt, IntTag)
    ML_COMPOUND_TYPED_GETTER(getLong, LongTag)
    ML_COMPOUND_TYPED_GETTER(getFloat, FloatTag)
    ML_COMPOUND_TYPED_GETTER(getDouble, DoubleTag)
    ML_COMPOUND_TYPED_GETTER(getString, StringTag)
    ML_COMPOUND_TYPED_GETTER(getList, ListTag)
    ML_COMPOUND_TYPED_GETTER(getCompound, CompoundTag)
#undef ML_COMPOUND_TYPED_GETTER

    std::int8_t CompoundTag::getByteOr(std::string_view k, std::int8_t d) const noexcept {
        const auto* t = dynamic_cast<const ByteTag*>(get(k));
        return t ? t->value : d;
    }

    std::int32_t CompoundTag::getIntOr(std::string_view k, std::int32_t d) const noexcept {
        const auto* t = dynamic_cast<const IntTag*>(get(k));
        return t ? t->value : d;
    }

    std::int64_t CompoundTag::getLongOr(std::string_view k, std::int64_t d) const noexcept {
        const auto* t = dynamic_cast<const LongTag*>(get(k));
        return t ? t->value : d;
    }

    float CompoundTag::getFloatOr(std::string_view k, float d) const noexcept {
        const auto* t = dynamic_cast<const FloatTag*>(get(k));
        return t ? t->value : d;
    }

    double CompoundTag::getDoubleOr(std::string_view k, double d) const noexcept {
        const auto* t = dynamic_cast<const DoubleTag*>(get(k));
        return t ? t->value : d;
    }

    std::string CompoundTag::getStringOr(std::string_view k, std::string d) const {
        const auto* t = dynamic_cast<const StringTag*>(get(k));
        return t ? t->value : std::move(d);
    }

    void CompoundTag::print(std::string& out) const {
        out += '{';
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            if (i) out += ',';
            printKey(out, entries_[i].first);
            out += ':';
            if (entries_[i].second) {
                entries_[i].second->print(out);
            } else {
                out += "null";
            }
        }
        out += '}';
    }

    // ------------------------------------------------------------ factories
    TagPtr makeTag(Type t) {
        switch (t) {
        case Type::Byte:      return std::make_unique<ByteTag>();
        case Type::Short:     return std::make_unique<ShortTag>();
        case Type::Int:       return std::make_unique<IntTag>();
        case Type::Long:      return std::make_unique<LongTag>();
        case Type::Float:     return std::make_unique<FloatTag>();
        case Type::Double:    return std::make_unique<DoubleTag>();
        case Type::ByteArray: return std::make_unique<ByteArrayTag>();
        case Type::String:    return std::make_unique<StringTag>();
        case Type::List:      return std::make_unique<ListTag>();
        case Type::Compound:  return std::make_unique<CompoundTag>();
        case Type::IntArray:  return std::make_unique<IntArrayTag>();
        case Type::LongArray: return std::make_unique<LongArrayTag>();
        default:              return nullptr;
        }
    }

    TagPtr makeTagFromId(std::uint8_t id) {
        return isKnownType(id) ? makeTag(static_cast<Type>(id)) : nullptr;
    }

    // -------------------------------------------------------------- helpers
    std::string escapeSnbtString(std::string_view s) {
        std::string out;
        out.reserve(s.size() + 8);
        for (const char c : s) {
            switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    const int n = std::snprintf(buf, sizeof(buf), "\\u%04x",
                                                static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out.append(buf, static_cast<std::size_t>(n));
                } else {
                    out += c;
                }
                break;
            }
        }
        return out;
    }

    bool needsQuotes(std::string_view s) noexcept {
        return !isSimpleSnbtString(s);
    }

    bool tagsEqual(const Tag& a, const Tag& b) noexcept {
        if (a.type() != b.type()) return false;

        switch (a.type()) {
        case Type::Byte:  return static_cast<const ByteTag&>(a).value  == static_cast<const ByteTag&>(b).value;
        case Type::Short: return static_cast<const ShortTag&>(a).value == static_cast<const ShortTag&>(b).value;
        case Type::Int:   return static_cast<const IntTag&>(a).value   == static_cast<const IntTag&>(b).value;
        case Type::Long:  return static_cast<const LongTag&>(a).value  == static_cast<const LongTag&>(b).value;
        case Type::Float: {
            const float x = static_cast<const FloatTag&>(a).value;
            const float y = static_cast<const FloatTag&>(b).value;
            return std::bit_cast<std::uint32_t>(x) == std::bit_cast<std::uint32_t>(y) || x == y;
        }
        case Type::Double: {
            const double x = static_cast<const DoubleTag&>(a).value;
            const double y = static_cast<const DoubleTag&>(b).value;
            return std::bit_cast<std::uint64_t>(x) == std::bit_cast<std::uint64_t>(y) || x == y;
        }
        case Type::String:
            return static_cast<const StringTag&>(a).value == static_cast<const StringTag&>(b).value;
        case Type::ByteArray:
            return static_cast<const ByteArrayTag&>(a).value == static_cast<const ByteArrayTag&>(b).value;
        case Type::IntArray:
            return static_cast<const IntArrayTag&>(a).value == static_cast<const IntArrayTag&>(b).value;
        case Type::LongArray:
            return static_cast<const LongArrayTag&>(a).value == static_cast<const LongArrayTag&>(b).value;
        case Type::List: {
            const auto& la = static_cast<const ListTag&>(a);
            const auto& lb = static_cast<const ListTag&>(b);
            if (la.size() != lb.size()) return false;
            for (std::size_t i = 0; i < la.size(); ++i) {
                const Tag* x = la.at(i);
                const Tag* y = lb.at(i);
                if (!x || !y) { if (x != y) return false; continue; }
                if (!tagsEqual(*x, *y)) return false;
            }
            return true;
        }
        case Type::Compound: {
            const auto& ca = static_cast<const CompoundTag&>(a);
            const auto& cb = static_cast<const CompoundTag&>(b);
            if (ca.size() != cb.size()) return false;
            for (const auto& [k, v] : ca.entries()) {
                const Tag* y = cb.get(k);
                if (!y) return false;
                if (!v) return false;
                if (!tagsEqual(*v, *y)) return false;
            }
            return true;
        }
        default:
            return false;
        }
    }

} // namespace mc::nbt
