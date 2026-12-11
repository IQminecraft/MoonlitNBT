//
// Moonlit NBT Client - Mojangson (SNBT) parser
//
#include "mojangson.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <format>

namespace mc::nbt {
    namespace {

        bool isSpace(char c) noexcept {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        }

        // Characters that may appear in a bare (unquoted) token.
        bool isBareChar(char c) noexcept {
            switch (c) {
            case '{': case '}': case '[': case ']':
            case ':': case ',': case '"': case '\'':
                return false;
            default:
                return !isSpace(c);
            }
        }

        class Parser {
        public:
            Parser(std::string_view text, const ParseOptions& opts)
                : s_(text), opts_(opts) {}

            ParseResult run(bool allowTrailing) {
                ParseResult res;
                skipSpace();

                if (pos_ >= s_.size()) {
                    return fail("空の入力です (empty input)");
                }

                res.tag = parseValue(0);
                if (!res.tag) {
                    res.error = error_;
                    return res;
                }

                if (!allowTrailing) {
                    skipSpace();
                    if (pos_ < s_.size()) {
                        return fail(std::format(
                            "タグの後に余分な文字があります (trailing data at offset {}): '{}'",
                            pos_, preview()));
                    }
                }
                res.error.ok = true;
                res.error.offset = pos_;
                return res;
            }

        private:
            // ---------------------------------------------------------- util
            void skipSpace() noexcept {
                while (pos_ < s_.size() && isSpace(s_[pos_])) ++pos_;
            }

            char peek() const noexcept { return pos_ < s_.size() ? s_[pos_] : '\0'; }

            char peekAt(std::size_t off) const noexcept {
                return (pos_ + off) < s_.size() ? s_[pos_ + off] : '\0';
            }

            std::string preview() const {
                const std::size_t start = pos_;
                const std::size_t end = std::min(s_.size(), start + 24);
                return std::string(s_.substr(start, end - start));
            }

            ParseResult fail(std::string msg) {
                ParseResult r;
                r.tag = nullptr;
                r.error.ok = false;
                r.error.message = std::move(msg);
                r.error.offset = pos_;
                return r;
            }

            TagPtr errorTag() { return nullptr; }

            bool countOk() noexcept {
                if (++elements_ > opts_.maxElements) {
                    if (!error_.ok) { /* keep first error */ }
                    error_.ok = false;
                    error_.message = "要素数が多すぎます (too many elements)";
                    error_.offset = pos_;
                    return false;
                }
                return true;
            }

            // ------------------------------------------------------- values
            TagPtr parseValue(int depth) {
                if (depth > opts_.maxDepth) {
                    setError("ネストが深すぎます (nesting too deep)");
                    return nullptr;
                }
                if (!countOk()) return nullptr;

                skipSpace();
                const char c = peek();

                switch (c) {
                case '{': return parseCompound(depth);
                case '[': return parseListOrArray(depth);
                case '"': return parseQuotedString('"');
                case '\'':
                    if (opts_.allowSingleQuotes) return parseQuotedString('\'');
                    break;
                default:
                    break;
                }

                if (c == '\0') {
                    setError("値が必要ですが入力が終わりました (unexpected end of input)");
                    return nullptr;
                }

                return parseBareValue(depth);
            }

            TagPtr parseCompound(int depth) {
                ++pos_; // consume '{'
                auto out = std::make_unique<CompoundTag>();

                skipSpace();
                if (peek() == '}') {
                    ++pos_;
                    return out;
                }

                while (true) {
                    skipSpace();
                    if (pos_ >= s_.size()) {
                        if (opts_.autoClose) return out;
                        setError("'}' がありません (missing '}')");
                        return nullptr;
                    }
                    if (peek() == '}') {
                        ++pos_;
                        return out;
                    }

                    // ---- key
                    std::string key;
                    if (peek() == '"' || (peek() == '\'' && opts_.allowSingleQuotes)) {
                        const char q = peek();
                        auto kt = parseQuotedString(q);
                        if (!kt) return nullptr;
                        key = static_cast<StringTag*>(kt.get())->value;
                    } else {
                        key = parseBareToken();
                        if (key.empty()) {
                            setError(std::format(
                                "キー名が必要です (expected key at offset {})", pos_));
                            return nullptr;
                        }
                    }

                    skipSpace();
                    if (peek() != ':') {
                        setError(std::format(
                            "キー '{}' の後に ':' がありません (expected ':' at offset {})",
                            key, pos_));
                        return nullptr;
                    }
                    ++pos_; // consume ':'

                    skipSpace();
                    TagPtr value = parseValue(depth + 1);
                    if (!value) return nullptr;

                    out->put(std::move(key), std::move(value));

                    skipSpace();
                    const char sep = peek();
                    if (sep == ',') {
                        ++pos_;
                        skipSpace();
                        if (peek() == '}' && opts_.allowTrailingCommas) {
                            ++pos_;
                            return out;
                        }
                        continue;
                    }
                    if (sep == '}') {
                        ++pos_;
                        return out;
                    }
                    if (sep == '\0' && opts_.autoClose) {
                        return out;
                    }
                    setError(std::format(
                        "',' か '}}' が必要です (expected ',' or '}}' at offset {})", pos_));
                    return nullptr;
                }
            }

            TagPtr parseListOrArray(int depth) {
                const std::size_t open = pos_;
                ++pos_; // consume '['

                // Typed array prefix: [B;  [I;  [L;
                Type arrayType = Type::Invalid;
                skipSpace();
                const char t = peek();
                if ((t == 'B' || t == 'b' || t == 'I' || t == 'i' ||
                     t == 'L' || t == 'l') && peekAt(1) == ';') {
                    switch (t) {
                    case 'B': case 'b': arrayType = Type::ByteArray; break;
                    case 'I': case 'i': arrayType = Type::IntArray;  break;
                    case 'L': case 'l': arrayType = Type::LongArray; break;
                    default: break;
                    }
                    pos_ += 2; // consume e.g. "B;"
                }

                if (arrayType != Type::Invalid) {
                    return parseTypedArray(arrayType);
                }

                auto out = std::make_unique<ListTag>();

                skipSpace();
                if (peek() == ']') {
                    ++pos_;
                    return out;
                }

                while (true) {
                    skipSpace();
                    if (pos_ >= s_.size()) {
                        if (opts_.autoClose) return out;
                        setError(std::format(
                            "']' がありません (missing ']' for '[' at offset {})", open));
                        return nullptr;
                    }
                    if (peek() == ']') {
                        ++pos_;
                        return out;
                    }

                    TagPtr item = parseValue(depth + 1);
                    if (!item) return nullptr;

                    const Type it = item->type();
                    if (out->empty()) {
                        out->add(std::move(item));
                    } else if (it == out->elementType()) {
                        out->add(std::move(item));
                    } else if (isNumeric(it) && isNumeric(out->elementType())) {
                        // Bedrock lists are homogeneous; promote the whole list
                        // to the widest numeric type seen so far.
                        const Type promoted = promoteNumeric(out->elementType(), it);
                        if (promoted == Type::Invalid) {
                            setError(std::format(
                                "リストの要素型が一致しません (list mixes {} and {})",
                                typeName(out->elementType()), typeName(it)));
                            return nullptr;
                        }
                        if (promoted != out->elementType() && !out->retypeNumeric(promoted)) {
                            setError(std::format(
                                "リストの数値型を {} に昇格できません (cannot promote list to {})",
                                typeName(promoted), typeName(promoted)));
                            return nullptr;
                        }
                        if (it != out->elementType()) {
                            // Coerce the incoming element to the list type.
                            const auto v = numericTagOf(item.get());
                            if (!v) {
                                setError("数値要素の変換に失敗しました (numeric coercion failed)");
                                return nullptr;
                            }
                            item = makeNumeric(promoted, *v);
                            if (!item) return nullptr;
                        }
                        out->add(std::move(item));
                    } else {
                        setError(std::format(
                            "リストの要素型が一致しません (list mixes {} and {})",
                            typeName(out->elementType()), typeName(it)));
                        return nullptr;
                    }

                    skipSpace();
                    const char sep = peek();
                    if (sep == ',') {
                        ++pos_;
                        skipSpace();
                        if (peek() == ']' && opts_.allowTrailingCommas) {
                            ++pos_;
                            return out;
                        }
                        continue;
                    }
                    if (sep == ']') {
                        ++pos_;
                        return out;
                    }
                    if (sep == '\0' && opts_.autoClose) return out;
                    setError(std::format(
                        "',' か ']' が必要です (expected ',' or ']' at offset {})", pos_));
                    return nullptr;
                }
            }

            TagPtr parseTypedArray(Type arrayType) {
                auto byteArr = std::make_unique<ByteArrayTag>();
                auto intArr  = std::make_unique<IntArrayTag>();
                auto longArr = std::make_unique<LongArrayTag>();

                skipSpace();
                if (peek() == ']') {
                    ++pos_;
                    return finishArray(arrayType, std::move(byteArr),
                                       std::move(intArr), std::move(longArr));
                }

                while (true) {
                    skipSpace();
                    if (pos_ >= s_.size()) {
                        if (opts_.autoClose) {
                            return finishArray(arrayType, std::move(byteArr),
                                               std::move(intArr), std::move(longArr));
                        }
                        setError("']' がありません (missing ']' in typed array)");
                        return nullptr;
                    }
                    if (peek() == ']') {
                        ++pos_;
                        return finishArray(arrayType, std::move(byteArr),
                                           std::move(intArr), std::move(longArr));
                    }
                    if (!countOk()) return nullptr;

                    const std::size_t tokStart = pos_;
                    const std::string tok = parseBareToken();
                    if (tok.empty()) {
                        setError(std::format(
                            "配列要素が必要です (expected array element at offset {})", tokStart));
                        return nullptr;
                    }

                    // Trailing type suffix is optional inside a typed array.
                    std::string num = stripNumericSuffix(tok);
                    switch (arrayType) {
                    case Type::ByteArray: {
                        auto v = toInt64(num);
                        if (!v) { setError(badNumber(tok)); return nullptr; }
                        byteArr->value.push_back(static_cast<std::int8_t>(*v));
                        break;
                    }
                    case Type::IntArray: {
                        auto v = toInt64(num);
                        if (!v) { setError(badNumber(tok)); return nullptr; }
                        intArr->value.push_back(static_cast<std::int32_t>(*v));
                        break;
                    }
                    case Type::LongArray: {
                        auto v = toInt64(num);
                        if (!v) { setError(badNumber(tok)); return nullptr; }
                        longArr->value.push_back(*v);
                        break;
                    }
                    default:
                        break;
                    }

                    skipSpace();
                    const char sep = peek();
                    if (sep == ',') {
                        ++pos_;
                        skipSpace();
                        if (peek() == ']' && opts_.allowTrailingCommas) {
                            ++pos_;
                            return finishArray(arrayType, std::move(byteArr),
                                               std::move(intArr), std::move(longArr));
                        }
                        continue;
                    }
                    if (sep == ']') {
                        ++pos_;
                        return finishArray(arrayType, std::move(byteArr),
                                           std::move(intArr), std::move(longArr));
                    }
                    if (sep == '\0' && opts_.autoClose) {
                        return finishArray(arrayType, std::move(byteArr),
                                           std::move(intArr), std::move(longArr));
                    }
                    setError(std::format(
                        "配列内に ',' か ']' が必要です (expected ',' or ']' at offset {})", pos_));
                    return nullptr;
                }
            }

            TagPtr finishArray(Type arrayType, std::unique_ptr<ByteArrayTag> b,
                               std::unique_ptr<IntArrayTag> i, std::unique_ptr<LongArrayTag> l) {
                switch (arrayType) {
                case Type::ByteArray: return b;
                case Type::IntArray:  return i;
                case Type::LongArray: return l;
                default:              return nullptr;
                }
            }

            TagPtr parseQuotedString(char quote) {
                ++pos_; // opening quote
                std::string out;
                out.reserve(32);

                while (true) {
                    if (pos_ >= s_.size()) {
                        setError(std::format(
                            "閉じ引用符 '{}' がありません (unterminated string)", quote));
                        return nullptr;
                    }
                    const char c = s_[pos_];

                    if (c == quote) {
                        // Doubled quote is an escaped quote (Bedrock/Java allow
                        // `""` inside `"..."` only when the string is unquoted;
                        // treat it as an escape here since it is unambiguous).
                        if (peekAt(1) == quote) {
                            out += quote;
                            pos_ += 2;
                            continue;
                        }
                        ++pos_;
                        return std::make_unique<StringTag>(std::move(out));
                    }

                    if (c == '\\') {
                        ++pos_;
                        if (pos_ >= s_.size()) {
                            setError("文字列が '\\' で終わっています (dangling escape)");
                            return nullptr;
                        }
                        const char e = s_[pos_++];
                        switch (e) {
                        case 'n':  out += '\n'; break;
                        case 'r':  out += '\r'; break;
                        case 't':  out += '\t'; break;
                        case 'b':  out += '\b'; break;
                        case 'f':  out += '\f'; break;
                        case '0':  out += '\0'; break;
                        case '\\': out += '\\'; break;
                        case '/':  out += '/';  break;
                        case '"':  out += '"';  break;
                        case '\'': out += '\''; break;
                        case 'u': case 'U': {
                            const int digits = (e == 'u') ? 4 : 8;
                            if (pos_ + static_cast<std::size_t>(digits) > s_.size()) {
                                setError("\\u エスケープが短すぎます (short \\u escape)");
                                return nullptr;
                            }
                            std::uint32_t cp = 0;
                            bool okHex = true;
                            for (int k = 0; k < digits; ++k) {
                                const char h = s_[pos_ + static_cast<std::size_t>(k)];
                                cp <<= 4;
                                if (h >= '0' && h <= '9')      cp |= static_cast<std::uint32_t>(h - '0');
                                else if (h >= 'a' && h <= 'f') cp |= static_cast<std::uint32_t>(h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F') cp |= static_cast<std::uint32_t>(h - 'A' + 10);
                                else { okHex = false; break; }
                            }
                            if (!okHex) {
                                setError("\\u エスケープが不正です (invalid \\u escape)");
                                return nullptr;
                            }
                            pos_ += static_cast<std::size_t>(digits);
                            appendUtf8(out, cp);
                            break;
                        }
                        default:
                            // Unknown escape: keep the character verbatim.
                            out += e;
                            break;
                        }
                        continue;
                    }

                    out += c;
                    ++pos_;
                }
            }

            // A bare value is either a number, a boolean, or (optionally) a
            // plain string. Numbers are detected by parsing the token.
            TagPtr parseBareValue(int /*depth*/) {
                const std::size_t start = pos_;
                const std::string tok = parseBareToken();
                if (tok.empty()) {
                    setError(std::format(
                        "値が必要です (expected value at offset {})", start));
                    return nullptr;
                }

                if (auto t = numericTag(tok)) return t;

                if (opts_.allowBooleans) {
                    if (tok == "true"  || tok == "TRUE"  || tok == "True")  return std::make_unique<ByteTag>(1);
                    if (tok == "false" || tok == "FALSE" || tok == "False") return std::make_unique<ByteTag>(0);
                }

                if (opts_.allowBareStrings) {
                    return std::make_unique<StringTag>(tok);
                }

                setError(std::format(
                    "数値として解釈できません (not a number: '{}')", tok));
                return nullptr;
            }

            std::string parseBareToken() {
                const std::size_t start = pos_;
                while (pos_ < s_.size() && isBareChar(s_[pos_])) ++pos_;
                return std::string(s_.substr(start, pos_ - start));
            }

            // ------------------------------------------------------ numbers
            static bool isNumeric(Type t) noexcept {
                switch (t) {
                case Type::Byte: case Type::Short: case Type::Int:
                case Type::Long: case Type::Float: case Type::Double:
                    return true;
                default:
                    return false;
                }
            }

            // Widest type that can hold both.
            static Type promoteNumeric(Type a, Type b) noexcept {
                auto rank = [](Type t) {
                    switch (t) {
                    case Type::Byte:   return 0;
                    case Type::Short:  return 1;
                    case Type::Int:    return 2;
                    case Type::Long:   return 3;
                    case Type::Float:  return 4;
                    case Type::Double: return 5;
                    default:           return -1;
                    }
                };
                const int ra = rank(a), rb = rank(b);
                if (ra < 0 || rb < 0) return Type::Invalid;
                return static_cast<Type>(ra > rb ? a : b);
            }

            // Extracts the numeric value of any numeric tag.
            static std::optional<double> numericTagOf(const Tag* t) {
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

            static TagPtr makeNumeric(Type to, double v) {
                switch (to) {
                case Type::Byte:   return std::make_unique<ByteTag>(static_cast<std::int8_t>(v));
                case Type::Short:  return std::make_unique<ShortTag>(static_cast<std::int16_t>(v));
                case Type::Int:    return std::make_unique<IntTag>(static_cast<std::int32_t>(v));
                case Type::Long:   return std::make_unique<LongTag>(static_cast<std::int64_t>(v));
                case Type::Float:  return std::make_unique<FloatTag>(static_cast<float>(v));
                case Type::Double: return std::make_unique<DoubleTag>(v);
                default:           return nullptr;
                }
            }

            // Strips a Mojangson numeric suffix. Hex literals are not part of the
            // Mojangson grammar (the vanilla reader is decimal only), so a token
            // ending in a suffix letter is always decimal-with-suffix here.
            static std::string stripNumericSuffix(const std::string& tok) {
                if (tok.size() < 2) return tok;
                switch (tok.back()) {
                case 'b': case 'B': case 's': case 'S':
                case 'l': case 'L': case 'f': case 'F':
                case 'd': case 'D': {
                    const char prev = tok[tok.size() - 2];
                    if (prev == 'e' || prev == 'E') return tok; // "1e5" exponent
                    return tok.substr(0, tok.size() - 1);
                }
                default:
                    return tok;
                }
            }

            std::string badNumber(const std::string& tok) const {
                return std::format("数値として解釈できません (invalid number: '{}')", tok);
            }

            // Tries to build a numeric tag from a bare token, honouring the
            // Mojangson type suffixes.
            TagPtr numericTag(const std::string& tok) {
                if (tok.empty()) return nullptr;

                const char last = tok.back();
                const bool hasSuffix =
                    tok.size() > 1 &&
                    (last == 'b' || last == 'B' || last == 's' || last == 'S' ||
                     last == 'l' || last == 'L' || last == 'f' || last == 'F' ||
                     last == 'd' || last == 'D');

                // `1e5` is never a suffix (the suffix letter follows an exponent
                // marker) - guard before stripping.
                bool suffixUsable = hasSuffix;
                if (suffixUsable && tok.size() >= 2) {
                    const char prev = tok[tok.size() - 2];
                    if (prev == 'e' || prev == 'E') suffixUsable = false;
                }

                const std::string body = suffixUsable ? tok.substr(0, tok.size() - 1) : tok;

                if (body.empty()) {
                    // Bare "b"/"s"/... is not a number.
                    return nullptr;
                }

                const bool looksFloat = body.find('.') != std::string::npos ||
                                        body.find('e') != std::string::npos ||
                                        body.find('E') != std::string::npos;

                if (suffixUsable) {
                    switch (last) {
                    case 'b': case 'B': {
                        auto v = toInt64(body);
                        if (!v) return nullptr;
                        return std::make_unique<ByteTag>(static_cast<std::int8_t>(*v));
                    }
                    case 's': case 'S': {
                        auto v = toInt64(body);
                        if (!v) return nullptr;
                        return std::make_unique<ShortTag>(static_cast<std::int16_t>(*v));
                    }
                    case 'l': case 'L': {
                        auto v = toInt64(body);
                        if (!v) return nullptr;
                        return std::make_unique<LongTag>(*v);
                    }
                    case 'f': case 'F': {
                        auto v = toDouble(body);
                        if (!v) return nullptr;
                        return std::make_unique<FloatTag>(static_cast<float>(*v));
                    }
                    case 'd': case 'D': {
                        auto v = toDouble(body);
                        if (!v) return nullptr;
                        return std::make_unique<DoubleTag>(*v);
                    }
                    default: break;
                    }
                }

                if (looksFloat) {
                    auto v = toDouble(body);
                    if (!v) return nullptr;
                    if (opts_.dotImpliesDouble) {
                        return std::make_unique<DoubleTag>(*v);
                    }
                    return std::make_unique<FloatTag>(static_cast<float>(*v));
                }

                auto v = toInt64(body);
                if (!v) {
                    // Bedrock falls back to a double for huge integers.
                    auto d = toDouble(body);
                    if (!d) return nullptr;
                    return std::make_unique<DoubleTag>(*d);
                }
                return std::make_unique<IntTag>(static_cast<std::int32_t>(*v));
            }

            static std::optional<std::int64_t> toInt64(const std::string& body) {
                if (body.empty()) return std::nullopt;

                std::string_view sv(body);
                bool neg = false;
                if (sv.front() == '+' || sv.front() == '-') {
                    neg = sv.front() == '-';
                    sv.remove_prefix(1);
                }
                if (sv.empty()) return std::nullopt;

                std::int64_t value = 0;
                const auto* first = sv.data();
                const auto* last = sv.data() + sv.size();
                const auto r = std::from_chars(first, last, value, 10);
                if (r.ec != std::errc{} || r.ptr != last) return std::nullopt;
                return neg ? -value : value;
            }

            static std::optional<double> toDouble(const std::string& body) {
                if (body.empty()) return std::nullopt;

                std::string_view sv(body);
                bool neg = false;
                if (sv.front() == '+' || sv.front() == '-') {
                    neg = sv.front() == '-';
                    sv.remove_prefix(1);
                }
                if (sv.empty()) return std::nullopt;

                double value = 0.0;
                const auto* first = sv.data();
                const auto* last = sv.data() + sv.size();
                const auto r = std::from_chars(first, last, value);
                if (r.ec == std::errc::result_out_of_range) {
                    value = std::numeric_limits<double>::infinity();
                } else if (r.ec != std::errc{} || r.ptr != last) {
                    return std::nullopt;
                }
                return neg ? -value : value;
            }

            // ------------------------------------------------------ utf8
            static void appendUtf8(std::string& out, std::uint32_t cp) {
                if (cp <= 0x7F) {
                    out += static_cast<char>(cp);
                } else if (cp <= 0x7FF) {
                    out += static_cast<char>(0xC0 | (cp >> 6));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                } else if (cp <= 0xFFFF) {
                    out += static_cast<char>(0xE0 | (cp >> 12));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                } else {
                    out += static_cast<char>(0xF0 | (cp >> 18));
                    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
            }

            void setError(std::string msg) {
                if (error_.ok) {
                    error_.ok = false;
                    error_.message = std::move(msg);
                    error_.offset = pos_;
                }
            }

            std::string_view    s_;
            std::size_t         pos_{0};
            const ParseOptions& opts_;
            ParseError          error_{};
            std::size_t         elements_{0};
        };

    } // namespace

    ParseResult parse(std::string_view text, const ParseOptions& opts, bool allowTrailing) {
        Parser p(text, opts);
        return p.run(allowTrailing);
    }

    ParseResult parseCompound(std::string_view text, const ParseOptions& opts) {
        const auto t = trim(text);
        if (t.empty() || t.front() != '{') {
            ParseResult r;
            r.error.ok = false;
            r.error.message = "入力が '{' で始まっていません (input does not start with '{')";
            r.error.offset = 0;
            return r;
        }
        auto res = parse(t, opts, /*allowTrailing=*/false);
        if (!res.tag) return res;
        if (!res.tag->isCompound()) {
            ParseResult r;
            r.error.ok = false;
            r.error.message = std::format(
                "CompoundTag が必要ですが {} でした (expected compound, got {})",
                typeName(res.tag->type()), typeName(res.tag->type()));
            r.error.offset = 0;
            return r;
        }
        return res;
    }

    std::string_view trim(std::string_view s) noexcept {
        std::size_t b = 0;
        std::size_t e = s.size();
        while (b < e && isSpace(s[b])) ++b;
        while (e > b && isSpace(s[e - 1])) --e;
        return s.substr(b, e - b);
    }

    bool looksLikeCompound(std::string_view text) noexcept {
        const auto t = trim(text);
        return t.size() >= 2 && t.front() == '{' && t.back() == '}';
    }

} // namespace mc::nbt
