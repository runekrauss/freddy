#ifndef FREDDY_DETAIL_WIDE_HPP
#define FREDDY_DETAIL_WIDE_HPP
// Fixed-width integers with wrap-around as *BMD weights, i.e. arithmetic modulo 2^bits on signed residues:
//   wide         128 bits, on __int128
//   wide_int<N>  N * 64 bits, N >= 3
// Both provide the same functions, so basic_bmd_manager works with either.
// operator/ is only for exact divisions: normalization divides by a common divisor.
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <ostream>

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"  // __int128
#endif

namespace freddy
{

// ---- 128 bits -------------------------------------------------------------------------------------------------------

struct wide
{
    using raw_type = __int128;
    static constexpr int bits = 128;

    __int128 v{};

    constexpr wide() noexcept = default;
    template <std::integral T> constexpr wide(T x) noexcept : v{x} {}
    static constexpr auto raw(__int128 x) noexcept { wide r; r.v = x; return r; }
    static constexpr auto from_int128(__int128 x) noexcept { return raw(x); }
    [[nodiscard]] constexpr auto get() const noexcept -> raw_type { return v; }
    explicit constexpr operator __int128() const noexcept { return v; }

    friend constexpr auto operator*(wide a, wide b) noexcept { return raw((__int128)((unsigned __int128)a.v * (unsigned __int128)b.v)); }
    friend constexpr auto operator+(wide a, wide b) noexcept { return raw((__int128)((unsigned __int128)a.v + (unsigned __int128)b.v)); }
    friend constexpr auto operator/(wide a, wide b) noexcept {
        if (b.v == 1) return a;
        if (b.v == -1) return raw((__int128)(-(unsigned __int128)a.v));
        return raw(a.v / b.v); }
    friend constexpr auto operator<<(wide a, int s) noexcept { return raw((__int128)((unsigned __int128)a.v << s)); }  // s < bits
    friend constexpr bool operator!(wide a) noexcept { return a.v == 0; }
    friend constexpr auto operator-(wide a) noexcept { return raw((__int128)(-(unsigned __int128)a.v)); }
    friend constexpr bool operator==(wide a, wide b) noexcept { return a.v == b.v; }
    friend constexpr bool operator<(wide a, wide b) noexcept { return a.v < b.v; }
    friend std::ostream& operator<<(std::ostream& os, wide a) { return os << (double)a.v; }
};

constexpr auto umag(__int128 x) noexcept -> unsigned __int128 { return x < 0 ? -(unsigned __int128)x : (unsigned __int128)x; }
constexpr int uctz(unsigned __int128 x) noexcept { return (std::uint64_t)x ? __builtin_ctzll((std::uint64_t)x) : 64 + __builtin_ctzll((std::uint64_t)(x >> 64)); }
constexpr auto ugcd(unsigned __int128 x, unsigned __int128 y) noexcept -> unsigned __int128
{
    if (x == 0) return y;
    if (y == 0) return x;
    if (x == 1 || y == 1) return 1;
    int const s = uctz(x | y);
    x >>= uctz(x); y >>= uctz(y);
    while (x != y && x != 1 && y != 1) { if (x > y) { x -= y; x >>= uctz(x); } else { y -= x; y >>= uctz(y); } }
    return (x == y ? x : (unsigned __int128)1) << s;
}

// |a| <= |b|
constexpr auto magnitude_le(wide a, wide b) noexcept -> bool { return umag(a.v) <= umag(b.v); }
// a != 0
constexpr auto trailing_zeros(wide a) noexcept -> int { return uctz((unsigned __int128)a.v); }
// signed residue modulo 2^k, k >= 1
constexpr auto signed_residue(wide a, int k) noexcept -> wide
{
    return k < 128 ? wide::raw((__int128)((unsigned __int128)a.v << (128 - k)) >> (128 - k)) : a;
}
// greatest common divisor with the sign that makes lo, or hi if lo is 0, positive after the division
constexpr auto signed_gcd(wide hi, wide lo) noexcept -> wide
{
    auto const g = ugcd(umag(hi.v), umag(lo.v));
    return wide::raw((__int128)(lo.v < 0 || (hi.v < 0 && lo.v == 0) ? -g : g));
}

// ---- N * 64 bits ----------------------------------------------------------------------------------------------------

template <std::size_t N>
    requires(N >= 3)
struct wide_int
{
    using raw_type = wide_int;
    using u128 = unsigned __int128;
    static constexpr int bits = static_cast<int>(N) * 64;

    std::array<std::uint64_t, N> v{};  // two's complement, lowest limb first

    constexpr wide_int() noexcept = default;
    template <std::integral T> constexpr wide_int(T x) noexcept
    {
        static_assert(sizeof(T) <= 8);
        v.fill(x < T{} ? ~std::uint64_t{0} : 0);
        v[0] = static_cast<std::uint64_t>(x);
    }
    static constexpr auto raw(wide_int const& x) noexcept { return x; }
    static constexpr auto from_int128(__int128 x) noexcept
    {
        wide_int r;
        r.v.fill(x < 0 ? ~std::uint64_t{0} : 0);
        r.v[0] = static_cast<std::uint64_t>(x);
        r.v[1] = static_cast<std::uint64_t>(static_cast<u128>(x) >> 64);
        return r;
    }
    [[nodiscard]] constexpr auto get() const noexcept -> raw_type const& { return *this; }
    [[nodiscard]] constexpr auto negative() const noexcept -> bool { return (v[N - 1] >> 63) != 0; }

    friend constexpr auto operator*(wide_int const& a, wide_int const& b) noexcept
    {
        wide_int r;
        for (std::size_t i = 0; i < N; ++i)
        {
            if (a.v[i] == 0) continue;  // most weights are +-2^k
            std::uint64_t carry = 0;
            for (std::size_t j = 0; i + j < N; ++j)
            {
                u128 const t = static_cast<u128>(a.v[i]) * b.v[j] + r.v[i + j] + carry;
                r.v[i + j] = static_cast<std::uint64_t>(t);
                carry = static_cast<std::uint64_t>(t >> 64);
            }
        }
        return r;
    }
    friend constexpr auto operator+(wide_int const& a, wide_int const& b) noexcept
    {
        wide_int r;
        u128 t = 0;
        for (std::size_t i = 0; i < N; ++i)
        {
            t += static_cast<u128>(a.v[i]) + b.v[i];
            r.v[i] = static_cast<std::uint64_t>(t);
            t >>= 64;
        }
        return r;
    }
    friend constexpr auto operator-(wide_int const& a) noexcept
    {
        wide_int r;
        std::uint64_t carry = 1;
        for (std::size_t i = 0; i < N; ++i)
        {
            r.v[i] = ~a.v[i] + carry;
            carry = carry != 0 && r.v[i] == 0 ? 1 : 0;
        }
        return r;
    }
    friend constexpr auto operator<<(wide_int const& a, int const s) noexcept  // 0 <= s < bits
    {
        wide_int r;
        std::size_t const limbs = static_cast<std::size_t>(s) / 64;
        int const rest = s % 64;
        for (std::size_t i = N; i-- > limbs;)
        {
            r.v[i] = a.v[i - limbs] << rest;
            if (rest != 0 && i > limbs) r.v[i] |= a.v[i - limbs - 1] >> (64 - rest);
        }
        return r;
    }
    [[nodiscard]] constexpr auto shift_right(int const s, bool const arithmetic) const noexcept  // 0 <= s < bits
    {
        std::uint64_t const fill = arithmetic && negative() ? ~std::uint64_t{0} : 0;
        auto const limb = [&](std::size_t const i) { return i < N ? v[i] : fill; };
        wide_int r;
        std::size_t const limbs = static_cast<std::size_t>(s) / 64;
        int const rest = s % 64;
        for (std::size_t i = 0; i < N; ++i)
            r.v[i] = rest == 0 ? limb(i + limbs) : limb(i + limbs) >> rest | limb(i + limbs + 1) << (64 - rest);
        return r;
    }
    // b divides a: remove the power of two, then multiply with the inverse of the odd part modulo 2^bits
    friend constexpr auto operator/(wide_int const& a, wide_int const& b) noexcept
    {
        assert(!!b);
        if (b == wide_int{1}) return a;
        bool const minus = b.negative();
        auto d = minus ? -b : b;
        int const s = trailing_zeros(d);
        d = d.shift_right(s, false);
        auto q = a.shift_right(s, true);
        if (d != wide_int{1})
        {
            auto inverse = d;  // correct modulo 2^3, every step doubles the number of correct bits
            for (int correct = 3; correct < bits; correct *= 2) inverse = inverse * (wide_int{2} + -(d * inverse));
            q = q * inverse;
        }
        return minus ? -q : q;
    }
    friend constexpr bool operator!(wide_int const& a) noexcept
    {
        std::uint64_t any = 0;
        for (auto const x : a.v) any |= x;
        return any == 0;
    }
    friend constexpr bool operator==(wide_int const& a, wide_int const& b) noexcept = default;
    [[nodiscard]] static constexpr auto unsigned_less(wide_int const& a, wide_int const& b) noexcept -> bool
    {
        for (std::size_t i = N; i-- > 0;)
            if (a.v[i] != b.v[i]) return a.v[i] < b.v[i];
        return false;
    }
    friend constexpr bool operator<(wide_int const& a, wide_int const& b) noexcept
    {
        return a.negative() != b.negative() ? a.negative() : unsigned_less(a, b);
    }
    friend constexpr auto trailing_zeros(wide_int const& a) noexcept -> int  // a != 0
    {
        std::size_t i = 0;
        while (a.v[i] == 0) ++i;
        return static_cast<int>(i) * 64 + std::countr_zero(a.v[i]);
    }
    friend constexpr auto magnitude_le(wide_int const& a, wide_int const& b) noexcept -> bool
    {
        return !unsigned_less(b.negative() ? -b : b, a.negative() ? -a : a);
    }
    friend constexpr auto signed_residue(wide_int const& a, int const k) noexcept -> wide_int
    {
        return k < bits ? (a << (bits - k)).shift_right(bits - k, true) : a;
    }
    friend constexpr auto signed_gcd(wide_int const& hi, wide_int const& lo) noexcept -> wide_int
    {
        auto const g = gcd(hi.negative() ? -hi : hi, lo.negative() ? -lo : lo);
        return lo.negative() || (hi.negative() && !lo) ? -g : g;
    }
    friend std::ostream& operator<<(std::ostream& os, wide_int const& a)
    {
        auto const m = a.negative() ? -a : a;
        double d = 0;
        for (std::size_t i = N; i-- > 0;) d = std::ldexp(d, 64) + static_cast<double>(m.v[i]);
        return os << (a.negative() ? -d : d);
    }

  private:
    [[nodiscard]] constexpr auto fits_128() const noexcept -> bool
    {
        for (std::size_t i = 2; i < N; ++i) if (v[i] != 0) return false;
        return true;
    }
    static constexpr auto gcd(wide_int x, wide_int y) noexcept -> wide_int  // unsigned
    {
        if (!x) return y;
        if (!y) return x;
        int const zx = trailing_zeros(x), zy = trailing_zeros(y);
        x = x.shift_right(zx, false);
        y = y.shift_right(zy, false);
        wide_int const one{1};
        while (!(x.fits_128() && y.fits_128()))
        {
            if (x == y || x == one || y == one) break;
            auto& larger = unsigned_less(x, y) ? y : x;
            larger = larger + -(unsigned_less(x, y) ? x : y);
            larger = larger.shift_right(trailing_zeros(larger), false);
        }
        wide_int g = one;
        if (x == y) g = x;
        else if (x != one && y != one)
        {
            auto const low = [](wide_int const& a) { return static_cast<u128>(a.v[1]) << 64 | a.v[0]; };
            auto const r = ugcd(low(x), low(y));
            g = wide_int{};
            g.v[0] = static_cast<std::uint64_t>(r);
            g.v[1] = static_cast<std::uint64_t>(r >> 64);
        }
        return g << (zx < zy ? zx : zy);
    }
};

}  // namespace freddy

namespace std
{

template <> struct hash<freddy::wide> final
{
    auto operator()(freddy::wide const& a) const noexcept -> size_t { return (size_t)(uint64_t)a.v * 0x9E3779B97F4A7C15ull ^ (size_t)(uint64_t)(a.v >> 64) * 0xC2B2AE3D27D4EB4Full; }
};
template <> struct numeric_limits<freddy::wide> { static constexpr int digits = 127; };

template <size_t N> struct hash<freddy::wide_int<N>> final
{
    auto operator()(freddy::wide_int<N> const& a) const noexcept -> size_t
    {
        uint64_t h = 0;
        for (auto const x : a.v) h = std::rotl(h, 23) * 0xC2B2AE3D27D4EB4Full ^ x * 0x9E3779B97F4A7C15ull;
        return static_cast<size_t>(h);
    }
};
template <size_t N> struct numeric_limits<freddy::wide_int<N>> { static constexpr int digits = freddy::wide_int<N>::bits - 1; };

}  // namespace std

#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

#endif  // FREDDY_DETAIL_WIDE_HPP
