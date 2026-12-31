// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_remote_wire.inl — implementation of dag_remote_wire.hpp declarations.
// Included at the bottom of dag_remote_wire.hpp; never include this file directly.

#pragma once

namespace dag::remote {

// ─────────────────────────────────────────────────────────────────────────────
// WireWriter
// ─────────────────────────────────────────────────────────────────────────────

inline void WireWriter::count(const std::size_t n) {
    if (n > kMaxCount) throw WireError("dag::remote: a count of " + std::to_string(n) + " does not fit 32 bits");
    u32(static_cast<std::uint32_t>(n));
}

inline void WireWriter::text(const std::string_view s) {
    count(s.size());
    raw(std::as_bytes(std::span<const char>(s.data(), s.size())));
}

inline void WireWriter::patchU32(const std::size_t offset, const std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) out_.at(offset + i) = static_cast<std::byte>((v >> (8 * i)) & 0xFFu);
}

template<std::unsigned_integral U>
void WireWriter::unsignedOf(const U v) {
    // Shifted as 64 bits: a narrower integer is promoted to int by a shift.
    const std::uint64_t wide = v;
    for (std::size_t i = 0; i < sizeof(U); ++i)
        out_.push_back(static_cast<std::byte>((wide >> (8 * i)) & 0xFFu));
}

// ─────────────────────────────────────────────────────────────────────────────
// WireReader
// ─────────────────────────────────────────────────────────────────────────────

inline std::size_t WireReader::count(const std::size_t least) {
    const std::size_t n = u32();
    if (least != 0 && n > remaining() / least)
        fail("holds a count of " + std::to_string(n) + " with " + std::to_string(remaining()) + " bytes left");
    return n;
}

inline void WireReader::text(std::string& into) {
    const std::size_t n = count();
    const ByteSpan bytes = take(n);
    into.resize(n);
    if (n != 0) std::memcpy(into.data(), bytes.data(), n);
}

inline std::string WireReader::text() {
    std::string out;
    text(out);
    return out;
}

inline void WireReader::expectDone() const {
    if (!done()) fail("has " + std::to_string(remaining()) + " bytes after its value");
}

inline void WireReader::fail(const std::string_view problem) const {
    throw WireError(std::string("dag::remote: ").append(what_).append(" ").append(problem));
}

inline ByteSpan WireReader::take(const std::size_t n) {
    if (n > remaining())
        fail("is cut short: " + std::to_string(n) + " bytes wanted, " + std::to_string(remaining()) + " left");
    const ByteSpan out = in_.subspan(at_, n);
    at_ += n;
    return out;
}

template<std::unsigned_integral U>
U WireReader::unsignedOf() {
    const ByteSpan bytes = take(sizeof(U));
    // Gathered as 64 bits: a narrower integer is promoted to int by a shift.
    std::uint64_t wide = 0;
    for (std::size_t i = 0; i < sizeof(U); ++i)
        wide |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
    return static_cast<U>(wide);
}

// ─────────────────────────────────────────────────────────────────────────────
// The shipped types
// ─────────────────────────────────────────────────────────────────────────────

inline void WireType<bool>::decode(WireReader& in, bool& value) {
    const std::uint8_t byte = in.u8();
    if (byte > 1) in.fail("holds " + std::to_string(byte) + " where a bool is 0 or 1");
    value = byte == 1;
}

namespace detail {

/// The unsigned integer as wide as T, which is how an integer or a float is
/// written.
template<typename T>
using WireBits = std::conditional_t<sizeof(T) == 1, std::uint8_t,
                 std::conditional_t<sizeof(T) == 2, std::uint16_t,
                 std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint64_t>>>;

template<typename Bits>
void writeBits(WireWriter& out, const Bits bits) {
    if constexpr (sizeof(Bits) == 1) out.u8(bits);
    else if constexpr (sizeof(Bits) == 2) out.u16(bits);
    else if constexpr (sizeof(Bits) == 4) out.u32(bits);
    else out.u64(bits);
}

template<typename Bits>
Bits readBits(WireReader& in) {
    if constexpr (sizeof(Bits) == 1) return in.u8();
    else if constexpr (sizeof(Bits) == 2) return in.u16();
    else if constexpr (sizeof(Bits) == 4) return in.u32();
    else return in.u64();
}

} // namespace detail

// ── Integers ─────────────────────────────────────────────────────────────────

template<detail::WireInteger T>
std::string WireType<T>::name() {
    return std::string(std::is_signed_v<T> ? "i" : "u").append(std::to_string(8 * sizeof(T)));
}

template<detail::WireInteger T>
void WireType<T>::encode(WireWriter& out, const T value) {
    detail::writeBits(out, static_cast<detail::WireBits<T>>(value));
}

template<detail::WireInteger T>
void WireType<T>::decode(WireReader& in, T& value) {
    value = static_cast<T>(detail::readBits<detail::WireBits<T>>(in));
}

// ── Floats ───────────────────────────────────────────────────────────────────

template<std::floating_point T>
    requires(sizeof(T) == 4 || sizeof(T) == 8)
void WireType<T>::encode(WireWriter& out, const T value) {
    detail::writeBits(out, std::bit_cast<detail::WireBits<T>>(value));
}

template<std::floating_point T>
    requires(sizeof(T) == 4 || sizeof(T) == 8)
void WireType<T>::decode(WireReader& in, T& value) {
    value = std::bit_cast<T>(detail::readBits<detail::WireBits<T>>(in));
}

// ── Vectors ──────────────────────────────────────────────────────────────────

template<Wire T>
std::string WireType<std::vector<T>>::name() {
    return std::string("vec<").append(wireName<T>()).append(">");
}

template<Wire T>
void WireType<std::vector<T>>::encode(WireWriter& out, const std::vector<T>& value) {
    out.count(value.size());
    for (const auto& element : value) remote::encode<T>(out, element);
}

template<Wire T>
void WireType<std::vector<T>>::decode(WireReader& in, std::vector<T>& value) {
    // Every encoding is at least a byte an element, so a count the message
    // cannot hold is refused before it is a size.
    const std::size_t n = in.count();
    value.resize(n);
    if constexpr (std::same_as<T, bool>) {
        // vector<bool> hands out proxies, not references.
        for (std::size_t i = 0; i < n; ++i) {
            bool element = false;
            remote::decode<bool>(in, element);
            value[i] = element;
        }
    } else {
        for (auto& element : value) remote::decode<T>(in, element);
    }
}

// ── Optionals ────────────────────────────────────────────────────────────────

template<Wire T>
std::string WireType<std::optional<T>>::name() {
    return std::string("opt<").append(wireName<T>()).append(">");
}

template<Wire T>
void WireType<std::optional<T>>::encode(WireWriter& out, const std::optional<T>& value) {
    remote::encode<bool>(out, value.has_value());
    if (value) remote::encode<T>(out, *value);
}

template<Wire T>
void WireType<std::optional<T>>::decode(WireReader& in, std::optional<T>& value) {
    bool has = false;
    remote::decode<bool>(in, has);
    if (!has) {
        value.reset();
        return;
    }
    // Into the value it holds, which keeps its storage, or into a new one.
    if (!value) value.emplace();
    remote::decode<T>(in, *value);
}

// ── The entry points ─────────────────────────────────────────────────────────

template<typename T>
std::string wireName() {
    static_assert(detail::WireNamed<T>,
        "dag::remote: this type has no name on the wire. Specialise dag::remote::WireType<T> with "
        "static std::string name(), and either encode() and decode() or an nlohmann::json conversion "
        "(dag_remote_wire.hpp)");
    return WireType<T>::name();
}

template<typename T>
void encode(WireWriter& out, const T& value) {
    static_assert(detail::WireNamed<T>,
        "dag::remote: this type has no name on the wire. Specialise dag::remote::WireType<T> with "
        "static std::string name(), and either encode() and decode() or an nlohmann::json conversion "
        "(dag_remote_wire.hpp)");
    if constexpr (detail::WireCoded<T>) {
        WireType<T>::encode(out, value);
    } else {
        static_assert(detail::JsonConvertible<T>,
            "dag::remote: WireType<T> gives a name and no encode() and decode(), and the type has no "
            "nlohmann::json conversion to travel by. Give it one or the other (dag_remote_wire.hpp)");
        const std::vector<std::uint8_t> cbor = nlohmann::json::to_cbor(nlohmann::json(value));
        out.count(cbor.size());
        out.raw(std::as_bytes(std::span<const std::uint8_t>(cbor)));
    }
}

template<typename T>
void decode(WireReader& in, T& value) {
    static_assert(detail::WireNamed<T>,
        "dag::remote: this type has no name on the wire. Specialise dag::remote::WireType<T> with "
        "static std::string name(), and either encode() and decode() or an nlohmann::json conversion "
        "(dag_remote_wire.hpp)");
    if constexpr (detail::WireCoded<T>) {
        WireType<T>::decode(in, value);
    } else {
        static_assert(detail::JsonConvertible<T>,
            "dag::remote: WireType<T> gives a name and no encode() and decode(), and the type has no "
            "nlohmann::json conversion to travel by. Give it one or the other (dag_remote_wire.hpp)");
        const ByteSpan bytes = in.raw(in.count());
        std::vector<std::uint8_t> cbor(bytes.size());
        if (!bytes.empty()) std::memcpy(cbor.data(), bytes.data(), bytes.size());
        try {
            value = nlohmann::json::from_cbor(cbor).template get<T>();
        } catch (const nlohmann::json::exception& e) {
            in.fail(std::string("does not hold its type: ").append(e.what()));
        }
    }
}

template<typename T>
void decodeWhole(const ByteSpan message, T& value) {
    const std::string name = wireName<T>();
    WireReader in(message, name);
    decode<T>(in, value);
    in.expectDone();
}

} // namespace dag::remote
