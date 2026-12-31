// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once

// The C++23 guard of dag.hpp, which this header does not reach.
#if __cplusplus <= 202002L
#error "flywheel-dag requires C++23: compile with -std=c++23, or link flywheel::dag from CMake, which asks for it"
#endif

// dag_remote_wire.hpp — how a value is written as bytes to cross a link
//
// A value crosses between two engines as bytes, and the two may be different
// builds on different hosts. So the encoding is fixed and belongs to no host:
// every integer is little-endian, a double or a float is its IEEE 754 bits as an
// integer of the same width, a bool is one byte (0 or 1), and a string or a
// vector is a 32-bit count followed by its elements.
//
// Which types cross
// ─────────────────
// A type crosses when WireType<T> names it. The name is what the two ends
// compare when they attach, so it is a string the type's author chooses and
// keeps, never one a compiler makes up: typeid's differs between compilers, and
// two builds of one program would refuse each other.
//
// Shipped here: bool ("bool"), the integers by width and sign ("i8" to "i64",
// "u8" to "u64": long and long long are both "i64"), float ("f32"), double
// ("f64"), std::string ("str"), and std::vector and std::optional of any type
// that crosses ("vec<f64>", "opt<f64>").
//
// A type of your own specialises WireType in namespace dag::remote. With a name
// alone it travels as CBOR through its nlohmann::json conversion, which
// allocates on both ends:
//
//   template<> struct dag::remote::WireType<Summary> {
//       static std::string name() { return "summary/1"; }
//   };
//
// With encode() and decode() beside the name it travels as they write it:
//
//       static void encode(WireWriter& out, const Summary& value);
//       static void decode(WireReader& in, Summary& value);
//
// decode() is given a value that holds what the last decode left, so a type that
// owns heap can reuse it, and must overwrite every member. Change the name when
// the bytes change ("summary/2"): the name is all that tells an old peer from a
// new one.
//
// The shipped encodings allocate nothing once the buffers are warm: a writer
// appends to a vector its caller keeps, and a decode assigns into a value its
// caller keeps.
//
// Contents
// ────────
//  WireError    — what every malformed message throws
//  WireWriter   — appends the fixed-width pieces to a byte vector
//  WireReader   — reads them back from a span, and names what it was reading
//  WireType<T>  — a type's name on the wire, and optionally its bytes
//  Wire<T>      — the concept: T can cross
//  wireName(), encode(), decode(), decodeWhole()

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <nlohmann/json.hpp>

namespace dag::remote {

using Bytes = std::vector<std::byte>;
using ByteSpan = std::span<const std::byte>;

/// A message that cannot be read: it ends early, runs on past its value, or
/// holds a count or a byte its type does not allow.
class WireError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// ─────────────────────────────────────────────────────────────────────────────
// WireWriter — appends to a byte vector its caller owns.
//
// It never clears or shrinks the vector, so a caller that clears it between
// messages keeps its capacity and a warm write allocates nothing.
// ─────────────────────────────────────────────────────────────────────────────
class WireWriter {
public:
    explicit WireWriter(Bytes& out) noexcept : out_(out) {}

    void u8(const std::uint8_t v) { out_.push_back(static_cast<std::byte>(v)); }
    void u16(const std::uint16_t v) { unsignedOf(v); }
    void u32(const std::uint32_t v) { unsignedOf(v); }
    void u64(const std::uint64_t v) { unsignedOf(v); }

    /// The bytes as they are, with no count before them.
    void raw(const ByteSpan bytes) { out_.insert(out_.end(), bytes.begin(), bytes.end()); }

    /// A count of elements or bytes, as 32 bits. Throws WireError for one that
    /// does not fit.
    void count(const std::size_t n) {
        if (n > kMaxCount) throw WireError("dag::remote: a count of " + std::to_string(n) + " does not fit 32 bits");
        u32(static_cast<std::uint32_t>(n));
    }

    /// A count and then the characters.
    void text(const std::string_view s) {
        count(s.size());
        raw(std::as_bytes(std::span<const char>(s.data(), s.size())));
    }

    /// The bytes written so far, by this writer and before it.
    std::size_t size() const noexcept { return out_.size(); }

    /// Overwrites the 32 bits at `offset`, which an earlier u32() wrote: for a
    /// count that is known only once what it counts has been written.
    void patchU32(const std::size_t offset, const std::uint32_t v) {
        for (std::size_t i = 0; i < 4; ++i) out_.at(offset + i) = static_cast<std::byte>((v >> (8 * i)) & 0xFFu);
    }

    static constexpr std::size_t kMaxCount = 0xFFFF'FFFFu;

private:
    template<std::unsigned_integral U>
    void unsignedOf(const U v) {
        // Shifted as 64 bits: a narrower integer is promoted to int by a shift.
        const std::uint64_t wide = v;
        for (std::size_t i = 0; i < sizeof(U); ++i)
            out_.push_back(static_cast<std::byte>((wide >> (8 * i)) & 0xFFu));
    }

    Bytes& out_;
};

// ─────────────────────────────────────────────────────────────────────────────
// WireReader — reads from a span it does not own.
//
// `what` names the thing being read, in every WireError the reader throws: a
// wire type's name, or the kind of message. The reader keeps a view of it and
// not a copy, so that reading a message allocates nothing: the caller keeps the
// text alive for as long as the reader. A span the reader returns points into
// the message and is good for as long as the message is.
// ─────────────────────────────────────────────────────────────────────────────
class WireReader {
public:
    WireReader(const ByteSpan in, const std::string_view what) noexcept : in_(in), what_(what) {}

    std::uint8_t u8() { return static_cast<std::uint8_t>(take(1)[0]); }
    std::uint16_t u16() { return unsignedOf<std::uint16_t>(); }
    std::uint32_t u32() { return unsignedOf<std::uint32_t>(); }
    std::uint64_t u64() { return unsignedOf<std::uint64_t>(); }

    /// The next n bytes.
    ByteSpan raw(const std::size_t n) { return take(n); }

    /// A count written by WireWriter::count(), of things that take at least
    /// `least` bytes each. Throws WireError for a count the rest of the message
    /// cannot hold, so that a corrupt count is never a size to allocate.
    std::size_t count(const std::size_t least = 1) {
        const std::size_t n = u32();
        if (least != 0 && n > remaining() / least)
            fail("holds a count of " + std::to_string(n) + " with " + std::to_string(remaining()) + " bytes left");
        return n;
    }

    /// A count and then the characters, into a string that keeps its storage.
    void text(std::string& into) {
        const std::size_t n = count();
        const ByteSpan bytes = take(n);
        into.resize(n);
        if (n != 0) std::memcpy(into.data(), bytes.data(), n);
    }

    std::string text() {
        std::string out;
        text(out);
        return out;
    }

    std::size_t remaining() const noexcept { return in_.size() - at_; }
    bool done() const noexcept { return remaining() == 0; }

    /// Throws WireError when bytes are left over.
    void expectDone() const {
        if (!done()) fail("has " + std::to_string(remaining()) + " bytes after its value");
    }

    /// Throws WireError: "dag::remote: <what> <problem>".
    [[noreturn]] void fail(const std::string_view problem) const {
        throw WireError(std::string("dag::remote: ").append(what_).append(" ").append(problem));
    }

    std::string_view what() const noexcept { return what_; }

private:
    ByteSpan take(const std::size_t n) {
        if (n > remaining())
            fail("is cut short: " + std::to_string(n) + " bytes wanted, " + std::to_string(remaining()) + " left");
        const ByteSpan out = in_.subspan(at_, n);
        at_ += n;
        return out;
    }

    template<std::unsigned_integral U>
    U unsignedOf() {
        const ByteSpan bytes = take(sizeof(U));
        // Gathered as 64 bits: a narrower integer is promoted to int by a shift.
        std::uint64_t wide = 0;
        for (std::size_t i = 0; i < sizeof(U); ++i)
            wide |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
        return static_cast<U>(wide);
    }

    ByteSpan in_;
    std::size_t at_ = 0;
    std::string_view what_;
};

// ─────────────────────────────────────────────────────────────────────────────
// WireType<T> — specialise it to let T cross (the block at the top of the file).
// The primary template is empty, which is how a type that has no name is told
// from one that has.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
struct WireType {};

namespace detail {

template<typename T>
concept WireNamed = requires {
    { WireType<T>::name() } -> std::convertible_to<std::string>;
};

template<typename T>
concept WireCoded = requires(WireWriter& out, WireReader& in, const T& read, T& written) {
    WireType<T>::encode(out, read);
    WireType<T>::decode(in, written);
};

template<typename T>
concept JsonConvertible = requires(const T& read, const nlohmann::json& j) {
    nlohmann::json(read);
    j.get<T>();
};

template<typename T>
concept WireInteger = std::integral<T> && !std::same_as<T, bool>;

} // namespace detail

/// T can cross a link: WireType<T> names it, and either writes its bytes or
/// leaves them to T's nlohmann::json conversion.
template<typename T>
concept Wire = detail::WireNamed<T> && (detail::WireCoded<T> || detail::JsonConvertible<T>);

/// T's name on the wire.
template<typename T>
std::string wireName();

/// Appends value to the writer's bytes.
template<typename T>
void encode(WireWriter& out, const T& value);

/// Reads one T from the reader into value, which keeps its storage.
template<typename T>
void decode(WireReader& in, T& value);

/// Reads a message that is one T and nothing else. Throws WireError, naming
/// T's wire name, for one that ends early or runs on.
template<typename T>
void decodeWhole(ByteSpan message, T& value);

// ── The shipped types ────────────────────────────────────────────────────────

template<>
struct WireType<bool> {
    static std::string name() { return "bool"; }
    static void encode(WireWriter& out, const bool value) { out.u8(value ? 1 : 0); }
    static void decode(WireReader& in, bool& value) {
        const std::uint8_t byte = in.u8();
        if (byte > 1) in.fail("holds " + std::to_string(byte) + " where a bool is 0 or 1");
        value = byte == 1;
    }
};

template<detail::WireInteger T>
struct WireType<T> {
    static std::string name();
    static void encode(WireWriter& out, T value);
    static void decode(WireReader& in, T& value);
};

template<std::floating_point T>
    requires(sizeof(T) == 4 || sizeof(T) == 8)
struct WireType<T> {
    static std::string name() { return sizeof(T) == 4 ? "f32" : "f64"; }
    static void encode(WireWriter& out, T value);
    static void decode(WireReader& in, T& value);
};

template<>
struct WireType<std::string> {
    static std::string name() { return "str"; }
    static void encode(WireWriter& out, const std::string& value) { out.text(value); }
    static void decode(WireReader& in, std::string& value) { in.text(value); }
};

template<Wire T>
struct WireType<std::vector<T>> {
    static std::string name();
    static void encode(WireWriter& out, const std::vector<T>& value);
    static void decode(WireReader& in, std::vector<T>& value);
};

/// One byte, 0 or 1, and then the value when it is 1. T is default-constructible:
/// an empty optional that receives a value is given one to decode into.
template<Wire T>
struct WireType<std::optional<T>> {
    static std::string name();
    static void encode(WireWriter& out, const std::optional<T>& value);
    static void decode(WireReader& in, std::optional<T>& value);
};

} // namespace dag::remote

#include "dag_remote_wire.inl"
