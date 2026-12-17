#include "check.h"

#include "core/json.h"

#include <string>

using tidy::json::Parse;
using tidy::json::ParseError;
using tidy::json::Serialize;
using tidy::json::Value;

namespace {

std::string Dump(const Value& v) {
    std::string out;
    Serialize(v, out, false);
    return out;
}

} // namespace

TIDY_TEST(Json_ParsesAllValueTypes) {
    Value v;
    const std::string_view text =
        R"({"n":null,"t":true,"f":false,"i":-42,"d":1.5,"e":2e3,"s":"x","a":[1,[2]],"o":{}})";
    REQUIRE(Parse(text, v));
    REQUIRE(v.IsObject());
    CHECK(v.Find(L"n")->IsNull());
    CHECK(v.Find(L"t")->AsBool());
    CHECK(!v.Find(L"f")->AsBool(true));
    CHECK(v.Find(L"i")->AsInt() == -42);
    CHECK(v.Find(L"d")->AsDouble() == 1.5);
    CHECK(v.Find(L"e")->AsInt() == 2000);
    CHECK(v.Find(L"s")->AsString() == L"x");
    CHECK(v.Find(L"a")->Items().size() == 2);
    CHECK(v.Find(L"a")->Items()[1].Items()[0].AsInt() == 2);
    CHECK(v.Find(L"o")->IsObject());
    CHECK(v.Find(L"missing") == nullptr);
}

TIDY_TEST(Json_KeepsKeyOrderAndRoundTrips) {
    const std::string text = R"({"zeta":1,"alpha":{"unknown":[true,null]},"mid":"v"})";
    Value v;
    REQUIRE(Parse(text, v));
    CHECK(Dump(v) == text);
    CHECK(v.KeyAt(0) == L"zeta");
    CHECK(v.KeyAt(2) == L"mid");
}

TIDY_TEST(Json_StringsAndEscapes) {
    Value v;
    // Raw strings stay outside CHECK/REQUIRE: MSVC's traditional preprocessor
    // mis-tokenizes \" inside a raw string that is a macro argument.
    const std::string_view text =
        R"(["a\"b\\c\/d\n\t", "\u00e9", "caf\u00c3\u00a9", "C:\\Users\\x"])";
    REQUIRE(Parse(text, v));
    CHECK(v.Items()[0].AsString() == L"a\"b\\c/d\n\t");
    CHECK(v.Items()[1].AsString() == L"\u00e9");
    CHECK(v.Items()[3].AsString() == L"C:\\Users\\x");

    Value utf8;
    REQUIRE(Parse("\"caf\xC3\xA9 \xF0\x9F\x98\x80\"", utf8));
    CHECK(utf8.AsString() == L"caf\u00e9 \U0001F600");
    CHECK(Dump(utf8) == "\"caf\xC3\xA9 \xF0\x9F\x98\x80\"");
}

TIDY_TEST(Json_LoneSurrogateSurvivesRoundTrip) {
    std::wstring name = L"a";
    name.push_back(static_cast<wchar_t>(0xD800));
    name += L"b.txt";
    const std::string text = Dump(Value(name));
    CHECK(text == "\"a\\ud800b.txt\"");
    Value back;
    REQUIRE(Parse(text, back));
    CHECK(back.AsString() == name);
}

TIDY_TEST(Json_ControlCharactersAreEscaped) {
    CHECK(Dump(Value(std::wstring(L"x\x01y"))) == "\"x\\u0001y\"");
}

TIDY_TEST(Json_Numbers) {
    Value v;
    REQUIRE(Parse("[0, 9007199254740993, -9223372036854775807, 3.25, -0.5, 1e2]", v));
    CHECK(v.Items()[1].AsInt() == 9007199254740993ll);
    CHECK(v.Items()[2].AsInt() == -9223372036854775807ll);
    CHECK(v.Items()[3].AsDouble() == 3.25);
    CHECK(Dump(v.Items()[3]) == "3.25");
    CHECK(Dump(v.Items()[4]) == "-0.5");
    CHECK(Dump(v.Items()[5]) == "100");
    CHECK(Dump(Value(static_cast<std::int64_t>(-7))) == "-7");
}

TIDY_TEST(Json_RejectsMalformedInput) {
    Value v;
    ParseError error;
    CHECK(!Parse("", v, &error));
    CHECK(!Parse("{", v, &error));
    CHECK(!Parse("{\"a\" 1}", v, &error));
    CHECK(!Parse("[1,]", v, &error));
    CHECK(!Parse("\"unterminated", v, &error));
    CHECK(!Parse("tru", v, &error));
    CHECK(!Parse("{} extra", v, &error));
    CHECK(!Parse("\"bad \\x escape\"", v, &error));
    CHECK(!Parse("01", v, &error) || v.AsInt() == 1); // leniency is acceptable here
    CHECK(!error.message.empty());

    std::string deep(100, '[');
    deep += std::string(100, ']');
    CHECK(!Parse(deep, v, &error));
}

TIDY_TEST(Json_AcceptsByteOrderMarkAndWhitespace) {
    Value v;
    REQUIRE(Parse("\xEF\xBB\xBF \r\n { \"a\" : [ 1 , 2 ] } \n", v));
    CHECK(v.Find(L"a")->Items().size() == 2);
}

TIDY_TEST(Json_PrettyOutputParsesBack) {
    Value v = Value::MakeObject();
    v.Set(L"version", 1);
    Value list = Value::MakeArray();
    list.Push(Value(L"one"));
    list.Push(Value(true));
    v.Set(L"list", std::move(list));
    v.Set(L"version", 2); // replace keeps position
    std::string text;
    Serialize(v, text, true);
    CHECK(text == "{\n  \"version\": 2,\n  \"list\": [\n    \"one\",\n    true\n  ]\n}\n");
    Value back;
    REQUIRE(Parse(text, back));
    CHECK(Dump(back) == Dump(v));
    CHECK(back.Remove(L"version"));
    CHECK(back.MemberCount() == 1);
}
