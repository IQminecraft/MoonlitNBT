//
// Moonlit NBT Client - Mojangson / Tag test suite
//
// Build:  pwsh -File build.ps1 -Target tests
// Run  :  build/Release/nbt_tests.exe
//
#include "nbt/binary_nbt.hpp"
#include "nbt/mojangson.hpp"
#include "nbt/tag.hpp"

#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

    int g_pass = 0;
    int g_fail = 0;

    void check(bool cond, std::string_view what, std::string_view detail = {}) {
        if (cond) {
            ++g_pass;
        } else {
            ++g_fail;
            std::printf("  FAIL  %.*s", static_cast<int>(what.size()), what.data());
            if (!detail.empty()) {
                std::printf("   [%.*s]", static_cast<int>(detail.size()), detail.data());
            }
            std::printf("\n");
        }
    }

    void checkEq(std::string_view got, std::string_view want, std::string_view what) {
        if (got == want) {
            ++g_pass;
        } else {
            ++g_fail;
            std::printf("  FAIL  %.*s\n        got  = '%.*s'\n        want = '%.*s'\n",
                        static_cast<int>(what.size()), what.data(),
                        static_cast<int>(got.size()), got.data(),
                        static_cast<int>(want.size()), want.data());
        }
    }

    using namespace mc::nbt;

    // Parses and expects success.
    TagPtr P(std::string_view s, const ParseOptions& o = {}) {
        auto r = parse(s, o, /*allowTrailing=*/true);
        if (!r.good()) {
            std::printf("  parse error for '%.*s': %s\n",
                        static_cast<int>(s.size()), s.data(), r.error.message.c_str());
            return nullptr;
        }
        return std::move(r.tag);
    }

    // ------------------------------------------------------------------ tests
    void testScalars() {
        std::puts("[scalars]");
        checkEq(P("1b")->toSnbt(),   "1b",   "byte");
        checkEq(P("1s")->toSnbt(),   "1s",   "short");
        checkEq(P("1")->toSnbt(),    "1",    "int");
        checkEq(P("1L")->toSnbt(),   "1L",   "long");
        checkEq(P("1.5f")->toSnbt(), "1.5f", "float");
        checkEq(P("1.5d")->toSnbt(), "1.5d", "double");
        checkEq(P("1.5")->toSnbt(),  "1.5d", "bare decimal becomes double");
        checkEq(P("hello")->toSnbt(), "\"hello\"", "bare string is re-emitted quoted");
        checkEq(P("\"hello world\"")->toSnbt(), "\"hello world\"", "quoted string");

        check(P("1b")->type() == Type::Byte,   "byte type");
        check(P("-128b")->type() == Type::Byte, "negative byte type");
        check(P("255")->type() == Type::Int,   "int type");
        check(P("1.5f")->type() == Type::Float, "float type");
    }

    void testCompound() {
        std::puts("[compound]");
        const char* src = R"({"display":{"Name":"hi"},"Count":1b})";
        auto t = P(src);
        check(t && t->isCompound(), "compound parsed");
        if (!t) return;

        const auto* c = t->as<CompoundTag>();
        // Simple keys are emitted bare; string values are always quoted.
        const char* canon = R"({display:{Name:"hi"},Count:1b})";
        checkEq(c->toSnbt(), canon, "compound round-trip");
        checkEq(P(canon)->toSnbt(), canon, "canonical form is stable");
        check(c->getByte("Count") != nullptr, "Count is byte");
        check(c->getByte("Count")->value == 1, "Count value");
        check(c->getCompound("display") != nullptr, "display is compound");
        checkEq(c->getCompound("display")->getString("Name")->value, "hi", "nested Name");
        check(c->getInt("Count") == nullptr, "Count is not an int");
        check(c->getString("missing") == nullptr, "missing key returns null");
    }

    void testWhitespaceAndTrailing() {
        std::puts("[whitespace / malformed-but-recoverable]");
        checkEq(P("{ a : 1b , b : 2b }")->toSnbt(), "{a:1b,b:2b}", "whitespace tolerated");
        checkEq(P("{a:1b,}")->toSnbt(),            "{a:1b}",      "trailing comma");
        checkEq(P("{a:1b")->toSnbt(),              "{a:1b}",      "auto-close brace");
        checkEq(P("[1,2,3]")->toSnbt(),            "[1,2,3]",     "list");
        checkEq(P("[]")->toSnbt(),                 "[]",          "empty list");
        checkEq(P("{}")->toSnbt(),                 "{}",          "empty compound");
        checkEq(P("{a:'single'}")->toSnbt(),       "{a:\"single\"}", "single quotes");
        checkEq(P("{a:true,b:false}")->toSnbt(),   "{a:1b,b:0b}", "booleans");
    }

    void testTypedArrays() {
        std::puts("[typed arrays]");
        checkEq(P("[B;1b,2b,3b]")->toSnbt(), "[B;1b,2b,3b]", "byte array");
        checkEq(P("[I;1,2,3]")->toSnbt(),    "[I;1,2,3]",    "int array");
        checkEq(P("[L;1L,2L]")->toSnbt(),    "[L;1L,2L]",    "long array");
        checkEq(P("[B;]")->toSnbt(),         "[B;]",         "empty byte array");
        // Suffix optional inside a typed array.
        checkEq(P("[I;1,2]")->toSnbt(),      "[I;1,2]",      "int array no suffix");
        checkEq(P("[L;5]")->toSnbt(),        "[L;5L]",       "long array implicit suffix");
        check(P("[B;1b,2b]")->type() == Type::ByteArray, "byte array type");
        check(P("[I;1,2]")->type()   == Type::IntArray,  "int array type");
    }

    void testListPromotion() {
        std::puts("[list numeric promotion]");
        // A list that mixes ints and bytes must widen to int.
        auto t = P("[1b,2,3]");
        check(t && t->isList(), "mixed numeric list parses");
        if (t) {
            const auto* l = t->as<ListTag>();
            check(l->elementType() == Type::Int, "widened to int");
            checkEq(l->toSnbt(), "[1,2,3]", "promoted output");
        }
        auto f = P("[1,2.5]");
        check(f && f->isList(), "int+double list");
        if (f) {
            check(f->as<ListTag>()->elementType() == Type::Double, "widened to double");
            checkEq(f->toSnbt(), "[1d,2.5d]", "double list output");
        }
        // Non-numeric mismatch must fail.
        auto bad = parse("[1b,\"x\"]", {}, true);
        check(!bad.good(), "mixed list rejected");
    }

    void testNumericSuffixes() {
        std::puts("[suffix edge cases]");
        checkEq(P("1e5")->toSnbt(),   "100000d", "exponent not treated as suffix");
        checkEq(P("1.0E2")->toSnbt(), "100d",    "uppercase exponent");
        checkEq(P("0x10")->toSnbt(),  "\"0x10\"", "hex is NOT a Mojangson number -> string");
        checkEq(P("0xFFb")->toSnbt(), "\"0xFFb\"", "hex byte is not a thing -> string");
        checkEq(P("-5b")->toSnbt(),   "-5b",     "negative byte");
        checkEq(P("2147483647")->toSnbt(), "2147483647", "int max");
        checkEq(P("9223372036854775807L")->toSnbt(), "9223372036854775807L", "long max");
    }

    void testEscapes() {
        std::puts("[string escapes]");
        auto t = P(R"({"n":"a\"b"})");
        check(t != nullptr, "escaped quote parses");
        if (t) {
            const auto* s = t->as<CompoundTag>()->getString("n");
            check(s && s->value == "a\"b", "escaped quote value");
        }
        checkEq(P(R"({"n":"line\nbreak"})")->as<CompoundTag>()->getString("n")->toSnbt().c_str(),
                "\"line\\nbreak\"", "newline escape");
        checkEq(P(R"({"n":"\u0041"})")->as<CompoundTag>()->getString("n")->value.c_str(),
                "A", "unicode escape");
        // A string needing quotes because it contains a colon.
        auto q = P(R"({"n":"a:b"})");
        checkEq(q->as<CompoundTag>()->getString("n")->toSnbt().c_str(), "\"a:b\"", "colon string quoted");
    }

    void testRealWorld() {
        std::puts("[real-world payloads]");
        // A typical Bedrock item NBT.
        const char* sword =
            R"({Count:1b,Damage:0s,Name:"minecraft:diamond_sword",WasPickedUp:0b,display:{Lore:["line one","line two"],Name:"{\"text\":\"Excalibur\",\"color\":\"gold\"}"},ench:[{id:9s,lvl:5s},{id:13s,lvl:2s}]})";
        auto t = P(sword, ParseOptions{});
        check(t != nullptr, "diamond sword NBT parses");
        if (t) {
            const auto* c = t->as<CompoundTag>();
            check(c->getByte("Count")->value == 1, "son: Count");
            check(c->getShort("Damage")->value == 0, "son: Damage short");
            const auto* disp = c->getCompound("display");
            check(disp != nullptr, "son: display compound");
            const auto* lore = disp->getList("Lore");
            check(lore && lore->size() == 2, "son: Lore list of 2");
            if (lore) {
                checkEq(lore->at(0)->toSnbt(), "\"line one\"", "son: lore[0]");
                checkEq(lore->at(1)->toSnbt(), "\"line two\"", "son: lore[1]");
            }
            const auto* ench = c->getList("ench");
            check(ench && ench->size() == 2, "son: ench list of 2");
            if (ench) {
                check(ench->elementType() == Type::Compound, "son: ench elements are compounds");
                const auto* e0 = ench->at(0)->as<CompoundTag>();
                check(e0->getShort("id")->value == 9, "son: ench[0].id");
                check(e0->getShort("lvl")->value == 5, "son: ench[0].lvl");
            }
            // Full round-trip.
            auto reparsed = P(c->toSnbt());
            check(reparsed != nullptr, "round-trip parses");
            if (reparsed) {
                check(tagsEqual(*t, *reparsed), "round-trip is structurally equal");
            }
        }
    }

    void testErrors() {
        std::puts("[errors]");
        check(!parse("").good(),             "empty input rejected");
        check(!parse("{a}").good(),          "missing colon rejected");
        check(!parse("{a:1b} junk").good(),  "trailing junk rejected");
        check(!parse("{a:[1,2}").good(),     "mismatched bracket rejected");
        check(parse("{").good(),             "bare '{' auto-closes to empty compound");

        // Depth guard.
        ParseOptions shallow;
        shallow.maxDepth = 4;
        std::string deep;
        for (int i = 0; i < 20; ++i) deep += "{a:";
        deep += "1b";
        for (int i = 0; i < 20; ++i) deep += "}";
        check(!parse(deep, shallow).good(), "depth limit enforced");
        check(parse(deep, ParseOptions{}).good(), "deep nesting ok with default limit");
    }

    void testHelpers() {
        std::puts("[helpers]");
        check(looksLikeCompound("{a:1b}"),      "looksLikeCompound true");
        check(looksLikeCompound("  {a:1b}  "),  "looksLikeCompound trims");
        check(!looksLikeCompound("[1,2]"),      "looksLikeCompound false for list");
        checkEq(trim("  x  "), "x", "trim");
        check(typeFromId(10) == Type::Compound, "typeFromId compound");
        check(typeFromId(99) == Type::Invalid,  "typeFromId invalid");

        // Compound put/erase.
        CompoundTag c;
        c.put("a", std::make_unique<IntTag>(1));
        c.put("a", std::make_unique<IntTag>(2));
        check(c.size() == 1, "put overwrites");
        check(c.getInt("a")->value == 2, "put value");
        check(c.erase("a"), "erase existing");
        check(!c.erase("a"), "erase missing");
    }

    void testClone() {
        std::puts("[clone]");
        auto t = P(R"({a:[1,2,3],b:{c:"x"},d:[B;1b]})");
        check(t != nullptr, "source parses");
        if (!t) return;
        auto c = t->clone();
        check(c && tagsEqual(*t, *c), "clone equals source");
        // Mutate the clone, source must be untouched.
        c->as<CompoundTag>()->put("e", std::make_unique<IntTag>(9));
        check(!tagsEqual(*t, *c), "clone is independent");
    }

    void testBinaryRoundTrip() {
        std::puts("[binary NBT]");
        const char* text =
            R"({Count:1b,Damage:0s,Id:-7,Big:9000000000L,F:1.5f,D:2.25d,S:"hello",Lore:["a","b"],Arr:[I;1,2,3],Ba:[B;1b,2b],Nested:{x:1b}})";
        auto t = P(text);
        check(t != nullptr, "binary source parses");
        if (!t) return;

        // ---- classic big-endian
        std::string bytes;
        writeClassic(*t, bytes, "root");
        check(!bytes.empty(), "classic write produced bytes");
        check(bytes[0] == 0x0A, "root tag is compound (0x0A)");

        auto r = readClassic(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
        check(r.good(), "classic read succeeds");
        if (r.good()) {
            check(tagsEqual(*t, *r.tag), "classic round-trip equal");
            check(r.consumed == bytes.size(), "classic consumed all bytes");
        }

        // ---- network little-endian
        std::string net;
        writeNetwork(*t, net, "root");
        check(!net.empty(), "network write produced bytes");
        auto rn = readNetwork(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(net.data()), net.size()));
        check(rn.good(), "network read succeeds");
        if (rn.good()) {
            check(tagsEqual(*t, *rn.tag), "network round-trip equal");
        }

        // Networks and classic differ for multi-byte scalars.
        check(bytes != net, "classic and network encodings differ");

        // ---- truncation must fail, not crash
        for (std::size_t cut : {std::size_t{1}, std::size_t{5}, bytes.size() / 2}) {
            auto bad = readClassic(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(bytes.data()), cut));
            check(!bad.good(), "truncated input rejected");
        }

        // ---- an empty compound round-trips
        auto empty = P("{}");
        std::string eb;
        writeClassic(*empty, eb, "");
        auto er = readClassic(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(eb.data()), eb.size()));
        check(er.good() && tagsEqual(*empty, *er.tag), "empty compound round-trip");
    }

} // namespace

int main() {
    std::puts("== Moonlit NBT tests ==\n");
    testScalars();
    testCompound();
    testWhitespaceAndTrailing();
    testTypedArrays();
    testListPromotion();
    testNumericSuffixes();
    testEscapes();
    testRealWorld();
    testErrors();
    testHelpers();
    testClone();
    testBinaryRoundTrip();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
