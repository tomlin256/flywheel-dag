// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_remote_wire.cpp — the bytes a value is written as to cross a link.
//
// The encoding is a contract between two builds that may differ, so the suite
// holds the bytes themselves as literals, beside the round trips, and holds
// every way a message can be malformed to a WireError that names its type.

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "allocation_counter.hpp"
#include "flywheel/dag_remote_wire.hpp"

namespace {

using dag::remote::Bytes;
using dag::remote::WireError;
using dag::remote::WireReader;
using dag::remote::WireWriter;

/// A type that travels by its nlohmann::json conversion: a name and no more.
struct Reading {
    std::string label;
    double level = 0.0;
    std::vector<int> marks;
    friend bool operator==(const Reading&, const Reading&) = default;
};

void to_json(nlohmann::json& j, const Reading& r) {
    j = nlohmann::json{{"label", r.label}, {"level", r.level}, {"marks", r.marks}};
}
void from_json(const nlohmann::json& j, Reading& r) {
    j.at("label").get_to(r.label);
    j.at("level").get_to(r.level);
    j.at("marks").get_to(r.marks);
}

/// A type that writes its own bytes.
struct Pair {
    std::uint16_t left = 0;
    double right = 0.0;
    friend bool operator==(const Pair&, const Pair&) = default;
};

/// A type with a json conversion and no name: it must not cross.
struct Unnamed {
    int x = 0;
};
// Found by name lookup inside a concept only, which is no use to the compiler.
[[maybe_unused]] void to_json(nlohmann::json& j, const Unnamed& u) { j = u.x; }
[[maybe_unused]] void from_json(const nlohmann::json& j, Unnamed& u) { u.x = j.get<int>(); }

/// A type with a name and nothing to travel by.
struct NameOnly {};

} // namespace

template<>
struct dag::remote::WireType<Reading> {
    static std::string name() { return "test.reading/1"; }
};

template<>
struct dag::remote::WireType<Pair> {
    static std::string name() { return "test.pair/1"; }
    static void encode(WireWriter& out, const Pair& value) {
        out.u16(value.left);
        dag::remote::encode(out, value.right);
    }
    static void decode(WireReader& in, Pair& value) {
        value.left = in.u16();
        dag::remote::decode(in, value.right);
    }
};

template<>
struct dag::remote::WireType<NameOnly> {
    static std::string name() { return "test.name-only/1"; }
};

namespace {

Bytes bytesOf(std::initializer_list<int> values) {
    Bytes out;
    for (const int v : values) out.push_back(static_cast<std::byte>(v));
    return out;
}

template<typename T>
Bytes encoded(const T& value) {
    Bytes out;
    WireWriter writer(out);
    dag::remote::encode(writer, value);
    return out;
}

template<typename T>
T roundTrip(const T& value) {
    const Bytes bytes = encoded(value);
    T back{};
    dag::remote::decodeWhole<T>(bytes, back);
    return back;
}

/// The message of the WireError that decoding `bytes` as a T throws.
template<typename T>
std::string decodeError(const Bytes& bytes) {
    T value{};
    try {
        dag::remote::decodeWhole<T>(bytes, value);
    } catch (const WireError& e) {
        return e.what();
    }
    return "no WireError";
}

// ── Which types cross ────────────────────────────────────────────────────────

static_assert(dag::remote::Wire<bool>);
static_assert(dag::remote::Wire<char>);
static_assert(dag::remote::Wire<std::int64_t>);
static_assert(dag::remote::Wire<std::size_t>);
static_assert(dag::remote::Wire<float>);
static_assert(dag::remote::Wire<double>);
static_assert(dag::remote::Wire<std::string>);
static_assert(dag::remote::Wire<std::vector<double>>);
static_assert(dag::remote::Wire<std::vector<std::vector<std::string>>>);
static_assert(dag::remote::Wire<std::optional<double>>);
static_assert(!dag::remote::Wire<std::optional<Unnamed>>);
static_assert(dag::remote::Wire<Reading>);
static_assert(dag::remote::Wire<Pair>);
static_assert(dag::remote::Wire<std::vector<Reading>>);
static_assert(!dag::remote::Wire<Unnamed>);
static_assert(!dag::remote::Wire<NameOnly>);
static_assert(!dag::remote::Wire<std::vector<Unnamed>>);
static_assert(!dag::remote::Wire<long double> || sizeof(long double) == 8);

TEST(RemoteWire, NamesAreFixedStrings) {
    EXPECT_EQ(dag::remote::wireName<bool>(), "bool");
    EXPECT_EQ(dag::remote::wireName<std::int8_t>(), "i8");
    EXPECT_EQ(dag::remote::wireName<std::uint16_t>(), "u16");
    EXPECT_EQ(dag::remote::wireName<std::int32_t>(), "i32");
    EXPECT_EQ(dag::remote::wireName<std::uint64_t>(), "u64");
    EXPECT_EQ(dag::remote::wireName<float>(), "f32");
    EXPECT_EQ(dag::remote::wireName<double>(), "f64");
    EXPECT_EQ(dag::remote::wireName<std::string>(), "str");
    EXPECT_EQ(dag::remote::wireName<std::vector<double>>(), "vec<f64>");
    EXPECT_EQ(dag::remote::wireName<std::vector<std::vector<bool>>>(), "vec<vec<bool>>");
    EXPECT_EQ(dag::remote::wireName<std::optional<double>>(), "opt<f64>");
    EXPECT_EQ(dag::remote::wireName<std::vector<std::optional<std::string>>>(), "vec<opt<str>>");
    EXPECT_EQ(dag::remote::wireName<Reading>(), "test.reading/1");
    EXPECT_EQ(dag::remote::wireName<std::vector<Pair>>(), "vec<test.pair/1>");
}

TEST(RemoteWire, AnIntegerIsNamedByItsWidthAndSignNotItsSpelling) {
    // long and long long are one type on the wire where they are one width, so
    // two builds that spell a 64-bit integer differently still attach.
    EXPECT_EQ(dag::remote::wireName<long long>(), "i64");
    EXPECT_EQ(dag::remote::wireName<unsigned long long>(), "u64");
    EXPECT_EQ(dag::remote::wireName<long>(), sizeof(long) == 8 ? "i64" : "i32");
}

// ── The bytes ────────────────────────────────────────────────────────────────

TEST(RemoteWire, TheBytesOfEachShippedTypeAreFixed) {
    EXPECT_EQ(encoded(true), bytesOf({1}));
    EXPECT_EQ(encoded(false), bytesOf({0}));
    EXPECT_EQ(encoded(std::uint8_t{0xAB}), bytesOf({0xAB}));
    EXPECT_EQ(encoded(std::uint16_t{0x0102}), bytesOf({0x02, 0x01}));
    EXPECT_EQ(encoded(std::uint32_t{0x01020304}), bytesOf({0x04, 0x03, 0x02, 0x01}));
    EXPECT_EQ(encoded(std::uint64_t{0x0102030405060708}),
              bytesOf({0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01}));
    EXPECT_EQ(encoded(std::int32_t{-2}), bytesOf({0xFE, 0xFF, 0xFF, 0xFF}));
    EXPECT_EQ(encoded(1.0), bytesOf({0, 0, 0, 0, 0, 0, 0xF0, 0x3F}));
    EXPECT_EQ(encoded(1.0F), bytesOf({0, 0, 0x80, 0x3F}));
    EXPECT_EQ(encoded(std::string("hi")), bytesOf({2, 0, 0, 0, 'h', 'i'}));
    EXPECT_EQ(encoded(std::vector<double>{1.0}), bytesOf({1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xF0, 0x3F}));
    EXPECT_EQ(encoded(std::vector<bool>{true, false}), bytesOf({2, 0, 0, 0, 1, 0}));
    EXPECT_EQ(encoded(std::optional<double>{}), bytesOf({0}));
    EXPECT_EQ(encoded(std::optional<std::uint16_t>{0x0102}), bytesOf({1, 0x02, 0x01}));
    EXPECT_EQ(encoded(Pair{0x0102, 1.0}), bytesOf({0x02, 0x01, 0, 0, 0, 0, 0, 0, 0xF0, 0x3F}));
}

// ── Round trips ──────────────────────────────────────────────────────────────

TEST(RemoteWire, IntegersRoundTripAtTheirLimits) {
    EXPECT_EQ(roundTrip(std::numeric_limits<std::int8_t>::min()), std::numeric_limits<std::int8_t>::min());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::int16_t>::min()), std::numeric_limits<std::int16_t>::min());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::int32_t>::max()), std::numeric_limits<std::int32_t>::max());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::int64_t>::min()), std::numeric_limits<std::int64_t>::min());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::int64_t>::max()), std::numeric_limits<std::int64_t>::max());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::uint64_t>::max()), std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(roundTrip(std::numeric_limits<std::size_t>::max()), std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(roundTrip('x'), 'x');
}

TEST(RemoteWire, DoublesRoundTripToTheBit) {
    const double values[] = {0.0, -0.0, 1.0, -1.5, std::numeric_limits<double>::min(),
                             std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max(),
                             std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
    for (const double v : values) {
        const double back = roundTrip(v);
        EXPECT_EQ(std::signbit(back), std::signbit(v));
        EXPECT_EQ(back, v);
    }
    EXPECT_TRUE(std::isnan(roundTrip(std::numeric_limits<double>::quiet_NaN())));
    EXPECT_TRUE(std::isinf(roundTrip(std::numeric_limits<float>::infinity())));
    EXPECT_EQ(roundTrip(0.1F), 0.1F);
}

TEST(RemoteWire, StringsAndVectorsRoundTrip) {
    EXPECT_EQ(roundTrip(std::string()), "");
    EXPECT_EQ(roundTrip(std::string("a\0b", 3)), std::string("a\0b", 3));
    EXPECT_EQ(roundTrip(std::vector<double>{}), std::vector<double>{});
    EXPECT_EQ(roundTrip(std::vector<double>{1.0, -2.5, 3.0}), (std::vector<double>{1.0, -2.5, 3.0}));
    EXPECT_EQ(roundTrip(std::vector<bool>{true, false, true}), (std::vector<bool>{true, false, true}));
    const std::vector<std::vector<std::string>> nested{{"a", "bc"}, {}, {"def"}};
    EXPECT_EQ(roundTrip(nested), nested);
}

TEST(RemoteWire, OptionalsRoundTripEmptyAndFull) {
    EXPECT_EQ(roundTrip(std::optional<double>{}), std::nullopt);
    EXPECT_EQ(roundTrip(std::optional<double>{2.5}), 2.5);
    EXPECT_EQ(roundTrip(std::optional<std::string>{"x"}), "x");
    const std::vector<std::optional<double>> several{1.0, std::nullopt, 3.0};
    EXPECT_EQ(roundTrip(several), several);

    // Into an optional that held something, either way.
    std::optional<double> value = 9.0;
    dag::remote::decodeWhole<std::optional<double>>(encoded(std::optional<double>{}), value);
    EXPECT_EQ(value, std::nullopt);
    dag::remote::decodeWhole<std::optional<double>>(encoded(std::optional<double>{4.0}), value);
    EXPECT_EQ(value, 4.0);
    EXPECT_EQ(decodeError<std::optional<double>>(bytesOf({2})),
              "dag::remote: opt<f64> holds 2 where a bool is 0 or 1");
}

TEST(RemoteWire, ADecodeOverwritesWhatTheValueHeld) {
    std::vector<double> value{9.0, 9.0, 9.0, 9.0};
    dag::remote::decodeWhole<std::vector<double>>(encoded(std::vector<double>{1.0}), value);
    EXPECT_EQ(value, std::vector<double>{1.0});
    std::string text = "something long";
    dag::remote::decodeWhole<std::string>(encoded(std::string("x")), text);
    EXPECT_EQ(text, "x");
}

TEST(RemoteWire, ATypeOfYourOwnRoundTripsByItsOwnBytesOrByJson) {
    EXPECT_EQ(roundTrip(Pair{7, 2.5}), (Pair{7, 2.5}));
    const Reading reading{"north", 12.5, {1, 2, 3}};
    EXPECT_EQ(roundTrip(reading), reading);
    const std::vector<Reading> several{reading, Reading{}, Reading{"south", -1.0, {}}};
    EXPECT_EQ(roundTrip(several), several);
}

TEST(RemoteWire, ValuesFollowOneAnotherInOneMessage) {
    Bytes bytes;
    WireWriter writer(bytes);
    dag::remote::encode(writer, 1.5);
    dag::remote::encode(writer, std::string("two"));
    dag::remote::encode(writer, Reading{"three", 3.0, {3}});
    dag::remote::encode(writer, true);

    WireReader reader(bytes, "a message");
    double first = 0.0;
    std::string second;
    Reading third;
    bool fourth = false;
    dag::remote::decode(reader, first);
    dag::remote::decode(reader, second);
    dag::remote::decode(reader, third);
    dag::remote::decode(reader, fourth);
    reader.expectDone();
    EXPECT_EQ(first, 1.5);
    EXPECT_EQ(second, "two");
    EXPECT_EQ(third, (Reading{"three", 3.0, {3}}));
    EXPECT_TRUE(fourth);
}

TEST(RemoteWire, ACountIsPatchedOnceItIsKnown) {
    Bytes bytes;
    WireWriter writer(bytes);
    writer.u8(7);
    const std::size_t at = writer.size();
    writer.u32(0);
    writer.patchU32(at, 0x01020304);
    EXPECT_EQ(bytes, bytesOf({7, 0x04, 0x03, 0x02, 0x01}));
}

// ── Malformed messages ───────────────────────────────────────────────────────

TEST(RemoteWire, AMessageCutShortThrowsNamingItsType) {
    EXPECT_EQ(decodeError<double>(bytesOf({0, 0, 0, 0})),
              "dag::remote: f64 is cut short: 8 bytes wanted, 4 left");
    EXPECT_EQ(decodeError<std::string>(bytesOf({2, 0, 0, 0, 'h'})),
              "dag::remote: str holds a count of 2 with 1 bytes left");
    EXPECT_EQ(decodeError<std::vector<double>>(bytesOf({1, 0, 0, 0, 0, 0})),
              "dag::remote: vec<f64> is cut short: 8 bytes wanted, 2 left");
    EXPECT_EQ(decodeError<bool>(bytesOf({})), "dag::remote: bool is cut short: 1 bytes wanted, 0 left");
}

TEST(RemoteWire, AMessageThatRunsOnThrowsNamingItsType) {
    EXPECT_EQ(decodeError<bool>(bytesOf({1, 0})), "dag::remote: bool has 1 bytes after its value");
    EXPECT_EQ(decodeError<double>(bytesOf({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})),
              "dag::remote: f64 has 3 bytes after its value");
}

TEST(RemoteWire, ACountTheMessageCannotHoldIsRefusedBeforeItIsASize) {
    // 0xFFFFFFFF elements: resized to, that is 32 GB of doubles.
    std::vector<double> value;
    EXPECT_EQ(decodeError<std::vector<double>>(bytesOf({0xFF, 0xFF, 0xFF, 0xFF, 0})),
              "dag::remote: vec<f64> holds a count of 4294967295 with 1 bytes left");
    EXPECT_TRUE(value.empty());
}

TEST(RemoteWire, ABoolThatIsNeitherZeroNorOneIsRefused) {
    EXPECT_EQ(decodeError<bool>(bytesOf({2})), "dag::remote: bool holds 2 where a bool is 0 or 1");
}

TEST(RemoteWire, JsonThatIsNotTheTypeIsRefusedNamingIt) {
    // CBOR for the integer 1, where a Reading is an object.
    const std::string error = decodeError<Reading>(bytesOf({1, 0, 0, 0, 0x01}));
    EXPECT_EQ(error.rfind("dag::remote: test.reading/1 does not hold its type: ", 0), 0u) << error;
    // Bytes that are not CBOR at all.
    const std::string garbage = decodeError<Reading>(bytesOf({1, 0, 0, 0, 0xFF}));
    EXPECT_EQ(garbage.rfind("dag::remote: test.reading/1 does not hold its type: ", 0), 0u) << garbage;
}

TEST(RemoteWire, ACountThatDoesNotFitThirtyTwoBitsIsRefused) {
    Bytes bytes;
    WireWriter writer(bytes);
    if (sizeof(std::size_t) > 4) {
        EXPECT_THROW(writer.count(WireWriter::kMaxCount + 1), WireError);
    }
    writer.count(WireWriter::kMaxCount);
    EXPECT_EQ(bytes, bytesOf({0xFF, 0xFF, 0xFF, 0xFF}));
}

// ── Allocation ───────────────────────────────────────────────────────────────

TEST(RemoteWire, AWarmEncodeAndDecodeOfTheShippedTypesAllocateNothing) {
    const std::vector<double> levels{1.0, 2.0, 3.0, 4.0};
    const std::string label = "a label long enough to be on the heap, not in the string";
    Bytes bytes;
    std::vector<double> levelsBack;
    std::string labelBack;
    double scalarBack = 0.0;
    // The reader's name is built once: a link keeps one per edge.
    const std::string what = "a message";

    const auto pass = [&] {
        bytes.clear();
        WireWriter writer(bytes);
        dag::remote::encode(writer, 2.5);
        dag::remote::encode(writer, levels);
        dag::remote::encode(writer, label);
    };
    pass();   // warms bytes

    {
        WireReader reader(bytes, what);
        dag::remote::decode(reader, scalarBack);
        dag::remote::decode(reader, levelsBack);
        dag::remote::decode(reader, labelBack);   // warms the values
    }

    EXPECT_EQ(allocation_counter::allocations_during(pass), 0);

    WireReader reader(bytes, what);
    const long decoding = allocation_counter::allocations_during([&] {
        dag::remote::decode(reader, scalarBack);
        dag::remote::decode(reader, levelsBack);
        dag::remote::decode(reader, labelBack);
    });
    EXPECT_EQ(decoding, 0);
    EXPECT_EQ(scalarBack, 2.5);
    EXPECT_EQ(levelsBack, levels);
    EXPECT_EQ(labelBack, label);
}

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
