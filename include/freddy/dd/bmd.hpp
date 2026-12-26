#pragma once

// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/config.hpp"                 // config
#include "freddy/detail/manager.hpp"         // detail::manager
#include "freddy/detail/node.hpp"            // detail::edge_ptr
#include "freddy/detail/operation/mul.hpp"   // detail::mul
#include "freddy/detail/operation/plus.hpp"  // detail::plus
#include "freddy/detail/wide.hpp"            // wide, wide_int
#include "freddy/expansion.hpp"              // expansion::pD

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4702)
#endif
#include <boost/safe_numerics/safe_integer.hpp>  // boost::safe_numerics::safe
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>    // std::ranges::transform
#include <array>        // std::array
#include <cassert>      // assert
#include <cmath>        // std::abs
#include <concepts>     // std::integral
#include <cstdint>      // std::int64_t
#include <iostream>     // std::cout
#include <limits>       // std::numeric_limits
#include <numeric>      // std::gcd
#include <ostream>      // std::ostream
#include <ranges>       // std::views::iota
#include <string>       // std::string
#include <string_view>  // hash
#include <type_traits>  // std::is_signed_v
#include <utility>      // std::move
#include <vector>       // std::vector

// *********************************************************************************************************************
// Namespaces
// *********************************************************************************************************************

namespace std
{

// add a specialization of the standard library's hash function now to enable hashing of safe weight and node values
template <std::integral RawInt>
struct hash<boost::safe_numerics::safe<RawInt>> final
{
    auto operator()(boost::safe_numerics::safe<RawInt> const& val) const noexcept
    {
        return hash<RawInt>{}(val);
    }
};

}  // namespace std

namespace freddy
{

// =====================================================================================================================
// Forwards
// =====================================================================================================================

template <class Weight>
class basic_bmd_manager;

// =====================================================================================================================
// Aliases
// =====================================================================================================================

// used as weight and node value due to numerical interpretations and evaluations
using bmd_int = boost::safe_numerics::safe<std::int64_t>;  // of the default BMDs below, detects overflows

// no alias for the underlying type here to avoid "polluting" the namespace
static_assert(std::is_integral_v<boost::safe_numerics::base_type<bmd_int>::type> &&
                  std::is_signed_v<boost::safe_numerics::base_type<bmd_int>::type>,
              "bmd_int must be signed");

// the functions of wide.hpp that a weight has to provide

// |a| <= |b|
inline auto magnitude_le(bmd_int const& a, bmd_int const& b) noexcept -> bool
{
    using raw_int = boost::safe_numerics::base_type<bmd_int>::type;
    return std::abs(static_cast<raw_int>(a)) <= std::abs(static_cast<raw_int>(b));
}

// greatest common divisor with the sign that makes lo, or hi if lo is 0, positive after the division
inline auto signed_gcd(bmd_int const& hi, bmd_int const& lo) noexcept -> bmd_int
{
    using raw_int = boost::safe_numerics::base_type<bmd_int>::type;
    // as there is no risk of overflow in this operation
    auto const hiw = static_cast<raw_int>(hi);
    auto const low = static_cast<raw_int>(lo);
    return low < 0 || (hiw < 0 && low == 0) ? -std::gcd(hiw, low) : std::gcd(hiw, low);
}

// =====================================================================================================================
// Types
// =====================================================================================================================

template <class Weight>  // bmd_int, wide or wide_int<N>
class basic_bmd final    // (multiplicative) binary moment diagram
{
    using bmd = basic_bmd;
    using bmd_int = Weight;
    using bmd_manager = basic_bmd_manager<Weight>;

  public:
    basic_bmd() noexcept = default;  // enable default BMD construction for compatibility with standard containers

    auto operator-() const;

    auto operator*=(bmd const&) -> bmd&;

    auto operator+=(bmd const&) -> bmd&;

    auto operator-=(bmd const&) -> bmd&;

    auto operator~() const;

    auto operator&=(bmd const&) -> bmd&;

    auto operator|=(bmd const&) -> bmd&;

    auto operator^=(bmd const&) -> bmd&;

    friend auto operator*(bmd lhs, bmd const& rhs)
    {
        lhs *= rhs;
        return lhs;
    }

    friend auto operator+(bmd lhs, bmd const& rhs)
    {
        lhs += rhs;
        return lhs;
    }

    friend auto operator-(bmd lhs, bmd const& rhs)
    {
        lhs -= rhs;
        return lhs;
    }

    friend auto operator&(bmd lhs, bmd const& rhs)
    {
        lhs &= rhs;
        return lhs;
    }

    friend auto operator|(bmd lhs, bmd const& rhs)
    {
        lhs |= rhs;
        return lhs;
    }

    friend auto operator^(bmd lhs, bmd const& rhs)
    {
        lhs ^= rhs;
        return lhs;
    }

    friend auto operator==(bmd const& lhs, bmd const& rhs) noexcept
    {
        assert(lhs.mgr == rhs.mgr);  // check for the same BMD manager

        return lhs.f == rhs.f;
    }

    friend auto operator!=(bmd const& lhs, bmd const& rhs) noexcept
    {
        return !(lhs == rhs);
    }

    friend auto operator<<(std::ostream& os, bmd const& g) -> std::ostream&
    {
        os << "BMD handle: " << g.f << '\n';
        os << "BMD manager: " << g.mgr;
        return os;
    }

    [[nodiscard]] auto same_node(bmd const& g) const noexcept
    {
        assert(f);
        assert(mgr == g.mgr);  // BMD g is valid in any case

        return f->ch() == g.f->ch();
    }

    [[nodiscard]] auto weight() const noexcept
    {
        assert(f);

        return f->weight();
    }

    [[nodiscard]] auto is_const() const noexcept
    {
        assert(f);

        return f->is_const();
    }

    [[nodiscard]] auto var() const noexcept
    {
        assert(!is_const());

        return f->ch()->br().x;
    }

    [[nodiscard]] auto high() const noexcept
    {
        assert(mgr);
        assert(!is_const());

        return bmd{f->ch()->br().hi, mgr};
    }

    [[nodiscard]] auto low() const noexcept
    {
        assert(mgr);
        assert(!is_const());

        return bmd{f->ch()->br().lo, mgr};
    }

    [[nodiscard]] auto is_zero() const noexcept;

    [[nodiscard]] auto is_one() const noexcept;

    [[nodiscard]] auto is_two() const noexcept;

    template <typename TruthValue, typename... TruthValues>
    auto fn(TruthValue, TruthValues...) const;

    [[nodiscard]] auto eval(std::vector<bool> const&) const;

    [[nodiscard]] auto ite(bmd const&, bmd const&) const;

    [[nodiscard]] auto size() const;

    [[nodiscard]] auto depth() const;

    [[nodiscard]] auto path_count() const noexcept;

    [[nodiscard]] auto is_essential(var_index) const noexcept;

    [[nodiscard]] auto compose(var_index, bmd const&) const;

    [[nodiscard]] auto restr(var_index, bool) const;

    [[nodiscard]] auto exist(var_index) const;

    [[nodiscard]] auto forall(var_index) const;

    auto dump_dot(std::ostream& = std::cout) const;

  private:
    friend bmd_manager;

    // wrapper is controlled by its BMD manager
    basic_bmd(detail::edge_ptr<bmd_int, bmd_int> f, bmd_manager* const mgr) :
            f{std::move(f)},
            mgr{mgr}
    {
        assert(this->f);
        assert(this->mgr);
    }

    detail::edge_ptr<bmd_int, bmd_int> f;  // BMD handle

    bmd_manager* mgr{};  // must be destroyed after this BMD wrapper
};

template <class Weight>
class basic_bmd_manager final : public detail::manager<Weight, Weight>
{
    using bmd = basic_bmd<Weight>;
    using bmd_int = Weight;
    using manager = detail::manager<Weight, Weight>;
    using typename manager::edge;
    using typename manager::edge_ptr;
    using typename manager::node;
    using typename manager::node_ptr;
    using manager::branch;
    using manager::cache;
    using manager::cached;
    using manager::cof;
    using manager::top_var;
    using manager::uedge;

  public:
    using manager::var_level;

    explicit basic_bmd_manager(struct config const cfg = {}) :
            // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks) because BMD terminals are intrusive
            manager{tmls(), cfg}
    {
        // constants with eternal lifetime
        manager::constant(2, 1, true);
        manager::constant(-1, 1, true);
    }

    auto var(std::string_view lbl = {})
    {
        return bmd{manager::var(expansion::pD, lbl), this};
    }

    auto var(var_index const x) noexcept
    {
        return bmd{manager::var(x), this};
    }

    auto constant(bmd_int const w, bool const keep_alive = false)
    {
        return bmd{manager::constant(w, 1, keep_alive), this};
    }

    auto zero() noexcept
    {
        return bmd{manager::constant(0), this};
    }

    auto one() noexcept
    {
        return bmd{manager::constant(1), this};
    }

    auto two() noexcept
    {
        return bmd{manager::constant(2), this};
    }

    [[nodiscard]] auto size(std::vector<bmd> const& fs) const
    {
        return manager::size(transform(fs));
    }

    [[nodiscard]] auto depth(std::vector<bmd> const& fs) const
    {
        assert(!fs.empty());

        return manager::depth(transform(fs));
    }

    auto unsigned_bin(std::vector<bmd> const& fs)  // unsigned binary encoding
    {
        assert(fs.size() < std::numeric_limits<bmd_int>::digits);  // since weights are represented by bmd_int

        auto sum = manager::constant(0);
        for (auto const i : std::views::iota(0uz, fs.size()))  // LSB...MSB
        {
            auto const w = bmd_int{1} << static_cast<int>(i);  // 2^i
            sum = plus(sum, mul(fs[i].f, manager::constant(w, 1, false)));
        }
        return bmd{sum, this};  // sum of weighted bits
    }

    auto twos_complement(std::vector<bmd> const& fs)
    {
        assert(!fs.empty());
        assert(fs.size() <= std::numeric_limits<bmd_int>::digits);

        auto const w = -(bmd_int{1} << static_cast<int>(fs.size() - 1));
        return bmd{plus(apply(w, fs.back().f), unsigned_bin({fs.begin(), fs.end() - 1}).f), this};
    }

    auto dump_dot(std::vector<bmd> const& fs, std::vector<std::string> const& outputs = {},
                  std::ostream& os = std::cout) const
    {
        assert(outputs.empty() ? true : outputs.size() == fs.size());

        manager::dump_dot(transform(fs), outputs, os);
    }


    // ---- added for backward rewriting -------------------------------------------------------------------------------
    // removes all monomials that contain x together with some y for which clash(y) holds
    template <class Clash> auto drop(bmd const& f, var_index const x, Clash&& clash)
    {
        boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo;
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e, int st) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& b = e->ch()->br();
            auto const l = var_level(b.x);
            if (st != 1 && l > lx) return e;
            auto const key = reinterpret_cast<std::uintptr_t>(e->ch().get()) | (unsigned)st;
            if (auto it = memo.find(key); it != memo.end()) return apply(e->weight(), it->second);
            edge_ptr r;
            if (b.x == x) r = st == 2 ? b.lo : branch(b.x, self(self, b.hi, 1), edge_ptr{b.lo});
            else if (st == 1) { if (clash(b.x)) r = self(self, b.lo, 1); else r = branch(b.x, self(self, b.hi, 1), self(self, b.lo, 1)); }
            else r = branch(b.x, self(self, b.hi, st == 2 || clash(b.x) ? 2 : 0), self(self, b.lo, st));
            memo.emplace(key, r);
            return apply(e->weight(), r);
        };
        return bmd{rec(rec, f.f, 0), this};
    }
    // number of monomials; finished nodes are remembered between calls until forget()
    auto monomials(bmd const& f)
    {
        auto& memo = cmemo;
        auto rec = [&](auto const& self, edge_ptr const& e) -> double {
            if (e->weight() == 0) return 0;
            if (e->is_const()) return 1;
            if (auto it = memo.find(e->ch().get()); it != memo.end()) return it->second;
            double const r = self(self, e->ch()->br().hi) + self(self, e->ch()->br().lo);
            memo.emplace(e->ch().get(), r);
            return r;
        };
        return rec(rec, f.f);
    }

    // coefficients modulo 2^k as signed residues
    auto reduce(bmd const& f, int const k)
    {
        struct key { void const* p; int k; bool operator==(key const&) const = default; };
        struct kh { auto operator()(key const& a) const noexcept { return detail::mix_hash((std::size_t)a.p * 131 + (std::size_t)a.k); } };
        boost::unordered_flat_map<key, edge_ptr, kh> memo;
        auto rec = [&](auto const& self, edge_ptr const& e, int k) -> edge_ptr {
            auto const w = signed_residue(e->weight(), k);
            if (!w) return manager::constant(0);
            if (e->is_const()) return w == e->weight() ? e : manager::constant(w, 1, false);
            int const kk = k - trailing_zeros(w);
            key const id{e->ch().get(), kk};
            edge_ptr r;
            if (auto it = memo.find(id); it != memo.end()) r = it->second;
            else { auto const& b = e->ch()->br(); r = branch(b.x, self(self, b.hi, kk), self(self, b.lo, kk)); memo.emplace(id, r); }
            return apply(w, r);
        };
        return bmd{rec(rec, f.f, k), this};
    }

    // single-variable substitution x <- g without per-call tables over all variables
    auto subst1(bmd const& f, var_index const x, bmd const& g)
    {
        return local(f, x, [&](edge_ptr const& hi, edge_ptr const& lo) { return plus(mul(hi, g.f), lo); });
    }
    // phase flip x <- 1 - x, done directly on the x-nodes
    auto flip1(bmd const& f, var_index const x)
    {
        return local(f, x, [&](edge_ptr const& hi, edge_ptr const& lo) { return branch(x, apply(Weight{-1}, hi), plus(hi, lo)); });
    }
    // reduction that remembers finished nodes between calls, like monomials(); forget() must be called before gc()
    auto reduce_new(bmd const& f, int const k)
    {
        auto rec = [&](auto const& self, edge_ptr const& e, int k) -> edge_ptr {
            auto const w = signed_residue(e->weight(), k);
            if (!w) return manager::constant(0);
            if (e->is_const()) return w == e->weight() ? e : manager::constant(w, 1, false);
            int const kk = k - trailing_zeros(w);
            rkey const id{e->ch().get(), kk};
            edge_ptr r;
            if (auto it = rmemo.find(id); it != rmemo.end()) r = it->second;
            else
            {
                auto const& b = e->ch()->br();
                auto h = self(self, b.hi, kk); auto l = self(self, b.lo, kk);
                if (h != b.hi || l != b.lo) r = branch(b.x, std::move(h), std::move(l));
                rmemo.emplace(id, r);
                if (r && !r->is_const() && r->weight() == 1) rmemo.emplace(rkey{r->ch().get(), kk}, edge_ptr{});
            }
            if (!r) return w == e->weight() ? e : uedge(w, e->ch());
            return apply(w, r);
        };
        return bmd{rec(rec, f.f, k), this};
    }
    // f = c + sum x_i * h_i, grouped by highest variable: calls part(x_i, h_i) and returns c
    template <class Part> auto split(bmd const& f, Part&& part) -> bmd
    {
        edge_ptr e = f.f;
        while (!e->is_const())
        {
            auto const& b = e->ch()->br();
            part(b.x, bmd{apply(e->weight(), b.hi), this});
            e = apply(e->weight(), b.lo);
        }
        return bmd{e, this};
    }
    template <class Fn> void support(bmd const& f, Fn&& fn)
    {
        boost::unordered_flat_set<void const*> seen; boost::unordered_flat_set<var_index> vs;
        auto rec = [&](auto const& self, edge_ptr const& e) -> void {
            if (e->is_const() || !seen.insert(e->ch().get()).second) return;
            auto const& b = e->ch()->br();
            if (vs.insert(b.x).second) fn(b.x);
            self(self, b.hi); self(self, b.lo);
        };
        rec(rec, f.f);
    }
    // like drop(); st = 1: x already on the path, st = 2: a variable clashing with x already on the path
    // removes conflicts of a and b in one pass; top is the variable all monomials of f are multiplied with
    template <class CA, class CB> auto drop2(bmd const& f, var_index const top, var_index const a, var_index const b, CA&& cla, CB&& clb) -> bmd
    {
        boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo;
        auto const la = var_level(a), lb = var_level(b);
        // bits: 1 = a on path, 2 = conflict of a on path, 4 / 8 = same for b; -1 = monomial is 0
        auto next = [&](var_index const y, int st) -> int {
            bool const ya = cla(y), yb = clb(y);
            if (((st & 1) && ya) || ((st & 4) && yb) || (y == a && (st & 2)) || (y == b && (st & 8))) return -1;
            if (y == a) st |= 1;
            if (y == b) st |= 4;
            if (ya) st |= 2;
            if (yb) st |= 8;
            return st;
        };
        auto rec = [&](auto const& self, edge_ptr const& e, int st) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if ((st & 1) || l > la) st &= ~2;
            if ((st & 4) || l > lb) st &= ~8;
            if (!(st & 1) && l > la && !(st & 4) && l > lb) return e;
            auto const key = (reinterpret_cast<std::uintptr_t>(e->ch().get()) << 4u) | (unsigned)st;
            if (auto it = memo.find(key); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
            int const sh = next(n.x, st);
            auto h = sh < 0 ? manager::constant(0) : self(self, n.hi, sh);
            auto o = self(self, n.lo, st);
            if (h == n.hi && o == n.lo) { memo.emplace(key, edge_ptr{}); return e; }
            edge_ptr r = branch(n.x, std::move(h), std::move(o));
            memo.emplace(key, r);
            return apply(e->weight(), r);
        };
        int const s0 = next(top, 0);
        return s0 < 0 ? zero() : bmd{rec(rec, f.f, s0), this};
    }
    // phase flip of x that directly leaves out monomials conflicting with the flipped x; bad: conflict with x above f
    template <class Clash> auto flip_drop(bmd const& f, var_index const x, bool const bad, Clash&& clash) -> bmd
    {
        boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo; auto kill = killer(clash);
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e, bool const c) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if (l > lx) return e;
            auto const key = reinterpret_cast<std::uintptr_t>(e->ch().get()) | (unsigned)c;
            if (auto it = memo.find(key); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
            edge_ptr r;
            if (l == lx) r = branch(x, c ? manager::constant(0) : apply(Weight{-1}, kill(n.hi)), plus(n.hi, n.lo));
            else
            {
                auto h = self(self, n.hi, c || clash(n.x)); auto o = self(self, n.lo, c);
                if (h == n.hi && o == n.lo) { memo.emplace(key, edge_ptr{}); return e; }
                r = branch(n.x, std::move(h), std::move(o));
            }
            memo.emplace(key, r);
            return apply(e->weight(), r);
        };
        return bmd{rec(rec, f.f, bad), this};
    }
    // number of monomials of reduce_new(flip_drop(f, x, bad, clash), k) without building it; f must be reduced modulo 2^k.
    // Only the sums at the x-nodes are built: above them no monomials can meet, below nothing changes.
    // -1 if f does not contain x
    template <class Clash> auto flip_monomials(bmd const& f, var_index const x, bool const bad, Clash&& clash, int const k) -> double
    {
        struct key { std::uintptr_t p; int k; bool operator==(key const&) const = default; };
        struct kh { auto operator()(key const& a) const noexcept { return detail::mix_hash(a.p * 131 + (std::size_t)a.k); } };
        boost::unordered_flat_map<key, double, kh> memo; auto kill = killer(clash);
        auto const lx = var_level(x);
        bool found = false;
        auto rec = [&](auto const& self, edge_ptr const& e, bool const c, int const above) -> double {
            if (e->is_const()) return e->weight() == 0 ? 0 : 1;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if (l > lx) return monomials(bmd{e, this});
            int const kk = above - trailing_zeros(e->weight());
            key const id{reinterpret_cast<std::uintptr_t>(e->ch().get()) | (unsigned)c, kk};
            if (auto it = memo.find(id); it != memo.end()) return it->second;
            double r;
            if (l == lx)
            {
                found = true;
                r = (c ? 0 : monomials(bmd{kill(n.hi), this})) + monomials(reduce_new(bmd{plus(n.hi, n.lo), this}, kk));
            }
            else r = self(self, n.hi, c || clash(n.x), kk) + self(self, n.lo, c, kk);
            memo.emplace(id, r);
            return r;
        };
        double const r = rec(rec, f.f, bad, k);
        return found ? r : -1;
    }
    // moves monomials m * x to m if m contains a variable with clash(y); bad: such a variable is above f
    template <class Clash> auto absorb(bmd const& f, var_index const x, bool const bad, Clash&& clash) -> bmd
    {
        boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo; auto kill = killer(clash);
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e, bool const c) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if (l > lx) return e;
            auto const key = reinterpret_cast<std::uintptr_t>(e->ch().get()) | (unsigned)c;
            if (auto it = memo.find(key); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
            edge_ptr h, o;
            if (l == lx)
            {
                h = c ? manager::constant(0) : kill(n.hi);
                o = h == n.hi ? n.lo : plus(n.lo, plus(n.hi, apply(Weight{-1}, h)));
            }
            else { h = self(self, n.hi, c || clash(n.x)); o = self(self, n.lo, c); }
            if (h == n.hi && o == n.lo) { memo.emplace(key, edge_ptr{}); return e; }
            edge_ptr r = branch(n.x, std::move(h), std::move(o));
            memo.emplace(key, r);
            return apply(e->weight(), r);
        };
        return bmd{rec(rec, f.f, bad), this};
    }
    // number of monomials of f that contain x
    auto monomials_with(bmd const& f, var_index const x) -> double
    {
        boost::unordered_flat_map<void const*, double> memo;
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e) -> double {
            if (e->is_const()) return 0;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if (l > lx) return 0;
            if (l == lx) return monomials(bmd{n.hi, this});
            if (auto it = memo.find(e->ch().get()); it != memo.end()) return it->second;
            double const r = self(self, n.hi) + self(self, n.lo);
            memo.emplace(e->ch().get(), r);
            return r;
        };
        return rec(rec, f.f);
    }
    auto contains(bmd const& f, var_index const x) -> bool
    {
        boost::unordered_flat_set<void const*> seen;
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e) -> bool {
            if (e->is_const()) return false;
            auto const& n = e->ch()->br();
            auto const l = var_level(n.x);
            if (l >= lx) return l == lx;
            if (!seen.insert(e->ch().get()).second) return false;
            return self(self, n.hi) || self(self, n.lo);
        };
        return rec(rec, f.f);
    }
    template <class Clash> auto kill_vars(bmd const& f, Clash&& clash) -> bmd { auto k = killer(clash); return bmd{k(f.f), this}; }
    template <class Clash> auto killer(Clash& clash)  // sets all variables with clash(y) to 0
    {
        return [this, &clash, memo = boost::unordered_flat_map<void const*, edge_ptr>{}](edge_ptr const& f) mutable {
            auto rec = [&](auto const& self, edge_ptr const& e) -> edge_ptr {
                if (e->is_const()) return e;
                if (auto it = memo.find(e->ch().get()); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
                auto const& n = e->ch()->br();
                auto h = clash(n.x) ? manager::constant(0) : self(self, n.hi); auto o = self(self, n.lo);
                if (h == n.hi && o == n.lo) { memo.emplace(e->ch().get(), edge_ptr{}); return e; }
                edge_ptr r = branch(n.x, std::move(h), std::move(o));
                memo.emplace(e->ch().get(), r);
                return apply(e->weight(), r);
            };
            return rec(rec, f);
        };
    }
    template <class Clash> auto drop_part(bmd const& f, var_index const x, int const st0, Clash&& clash) -> bmd
    {
        boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo;
        auto const lx = var_level(x);
        auto rec = [&](auto const& self, edge_ptr const& e, int st) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& b = e->ch()->br();
            auto const l = var_level(b.x);
            if (st != 1 && l > lx) return e;
            auto const key = reinterpret_cast<std::uintptr_t>(e->ch().get()) | (unsigned)st;
            if (auto it = memo.find(key); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
            edge_ptr h, o;
            if (b.x == x) { if (st == 2) { h = manager::constant(0); } else h = self(self, b.hi, 1); o = b.lo; }
            else if (st == 1) { h = clash(b.x) ? manager::constant(0) : self(self, b.hi, 1); o = self(self, b.lo, 1); }
            else { h = self(self, b.hi, st == 2 || clash(b.x) ? 2 : 0); o = self(self, b.lo, st); }
            if (h == b.hi && o == b.lo) { memo.emplace(key, edge_ptr{}); return e; }
            edge_ptr r = branch(b.x, std::move(h), std::move(o));
            memo.emplace(key, r);
            return apply(e->weight(), r);
        };
        return bmd{rec(rec, f.f, st0), this};
    }
    auto forget() { rmemo.clear(); cmemo.clear(); }

    struct part_stats { std::size_t parts{}, above{}, touched{}, nodes{}, now{}, split{}, affected{}; };
    // splits f by highest variable (low chain of the root) and counts what a substitution of x has to visit
    auto measure_parts(bmd const& f, var_index const x)
    {
        part_stats r; auto const lx = var_level(x);
        boost::unordered_flat_map<void const*, bool> has; boost::unordered_flat_set<void const*> all, vis, spl;
        auto lvl = [&](edge_ptr const& e) { return var_level(e->ch()->br().x); };
        auto contains = [&](auto const& self, edge_ptr const& e) -> bool {
            if (e->is_const() || lvl(e) > lx) return false;
            if (lvl(e) == lx) { has.emplace(e->ch().get(), true); return true; }
            if (auto it = has.find(e->ch().get()); it != has.end()) return it->second;
            bool const h = self(self, e->ch()->br().hi), l = self(self, e->ch()->br().lo);
            has.emplace(e->ch().get(), h || l); return h || l;
        };
        auto walk = [&](auto const& self, edge_ptr const& e, auto& set, bool cut) -> void {
            if (e->is_const() || (cut && lvl(e) > lx)) return;
            if (!set.insert(e->ch().get()).second) return;
            self(self, e->ch()->br().hi, set, cut); self(self, e->ch()->br().lo, set, cut);
        };
        walk(walk, f.f, all, false); walk(walk, f.f, vis, true);
        for (edge_ptr e = f.f; !e->is_const(); e = e->ch()->br().lo)
        {
            ++r.parts;
            if (lvl(e) > lx) continue;
            ++r.above;
            if (lvl(e) == lx) { ++r.touched; spl.insert(e->ch().get()); }
            else if (contains(contains, e->ch()->br().hi)) { ++r.touched; walk(walk, e->ch()->br().hi, spl, true); }
        }
        contains(contains, f.f);
        for (auto const& [k, b] : has) r.affected += b;
        r.nodes = all.size(); r.now = vis.size(); r.split = spl.size();
        return r;
    }

  private:
    struct rkey { void const* p; int k; bool operator==(rkey const&) const = default; };
    struct rhash { auto operator()(rkey const& a) const noexcept { return detail::mix_hash((std::size_t)a.p * 131 + (std::size_t)a.k); } };
    boost::unordered_flat_map<rkey, edge_ptr, rhash> rmemo;
    boost::unordered_flat_map<void const*, double> cmemo;  // number of monomials of a node
    template <class At> auto local(bmd const& f, var_index const x, At&& at) -> bmd
    {
        boost::unordered_flat_map<void const*, edge_ptr> memo;
        auto const lx = var_level(x);
        auto below = [&](edge_ptr const& e, auto l) { return e->is_const() || var_level(e->ch()->br().x) > l; };
        auto rec = [&](auto const& self, edge_ptr const& e) -> edge_ptr {
            if (e->is_const()) return e;
            auto const& b = e->ch()->br();
            auto const l = var_level(b.x);
            if (l > lx) return e;
            if (auto it = memo.find(e->ch().get()); it != memo.end()) return it->second ? apply(e->weight(), it->second) : e;
            edge_ptr r;
            if (l == lx) r = at(b.hi, b.lo);
            else
            {
                auto h = self(self, b.hi); auto o = self(self, b.lo);
                if (h == b.hi && o == b.lo) { memo.emplace(e->ch().get(), edge_ptr{}); return e; }
                if (below(h, l) && below(o, l)) r = branch(b.x, std::move(h), std::move(o));
                else r = plus(mul(h, manager::var(b.x)), o);
            }
            memo.emplace(e->ch().get(), r);
            return apply(e->weight(), r);
        };
        return bmd{rec(rec, f.f), this};
    }
  public:

  private:
    friend bmd;

    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
    static auto tmls() -> std::array<edge_ptr, 2>
    {
        node_ptr const leaf{new node{1}};
        return {edge_ptr{new edge{0, leaf}}, edge_ptr{new edge{1, leaf}}};
    }
    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)

    static auto transform(std::vector<bmd> const& gs) -> std::vector<edge_ptr>
    {
        std::vector<edge_ptr> fs(gs.size());
        std::ranges::transform(gs, fs.begin(), [](auto const& g) { return g.f; });
        return fs;
    }

    auto neg(edge_ptr const& f)
    {
        assert(f);

        return f == manager::constant(0) ? f : mul(manager::constant(3), f);  // -1f
    }

    auto sub(edge_ptr const& f, edge_ptr const& g)
    {
        return plus(f, neg(g));
    }

    auto antiv(edge_ptr const& f, edge_ptr const& g)
    {
        return sub(plus(f, g), mul(manager::constant(2), mul(f, g)));
    }

    [[nodiscard]] auto agg(bmd_int const& w, bmd_int const& val) const -> bmd_int override
    {
        return w * val;
    }

    auto apply(bmd_int const& w, edge_ptr const& f) -> edge_ptr override
    {
        assert(f);

        if (w == 1)
        {
            return f;
        }
        if (w == 0 || f->weight() == 0)
        {
            return manager::constant(0);
        }
        auto const c = comb(w, f->weight());
        return c == 0 ? manager::constant(0) : uedge(c, f->ch());
    }

    [[nodiscard]] auto comb(bmd_int const& w1, bmd_int const& w2) const -> bmd_int override
    {
        return w1 * w2;
    }

    auto complement(edge_ptr const& f) -> edge_ptr override
    {
        return sub(manager::constant(1), f);
    }

    auto conj(edge_ptr const& f, edge_ptr const& g) -> edge_ptr override
    {
        return mul(f, g);
    }

    auto denorm_high(edge_ptr const& f) -> edge_ptr override
    {
        return apply(f->weight(), f->ch()->br().hi);
    }

    auto denorm_low(edge_ptr const& f) -> edge_ptr override
    {
        return apply(f->weight(), f->ch()->br().lo);
    }

    auto disj(edge_ptr const& f, edge_ptr const& g) -> edge_ptr override
    {
        assert(f);
        assert(g);

        if (f == manager::constant(0))
        {
            return g;
        }
        if (g == manager::constant(0))
        {
            return f;
        }
        return sub(plus(f, g), mul(f, g));
    }

    [[nodiscard]] auto expanded(edge_ptr const& f, bool const a, expansion) const noexcept -> edge_ptr override
    {
        return a ? manager::constant(0) : f;
    }

    [[nodiscard]] auto merge(bmd_int const& val1, bmd_int const& val2) const -> bmd_int override
    {
        return val1 + val2;
    }

    auto mul(edge_ptr f, edge_ptr g) -> edge_ptr override  // defined over "words"
    {
        assert(f);
        assert(g);

        // base case checks
        if (f == manager::constant(0) || g == manager::constant(0))
        {
            return manager::constant(0);
        }
        if (f->is_const())
        {
            return apply(f->weight(), g);
        }
        if (g->is_const())
        {
            return apply(g->weight(), f);
        }

        // increase chances of reusing previously computed results (rearrange)
        auto const w = f->weight() * g->weight();
        if ((*f->ch())() <= (*g->ch())())  // comparison of hash values
        {
            std::swap(f, g);
        }
        f = uedge(1, f->ch());
        g = uedge(1, g->ch());

        detail::mul op{f, g};
        if (auto const* const entry = cached(op))
        {
            return apply(w, entry->get_result());
        }

        auto const x = top_var(f, g);
        auto hi = plus(mul(cof(f, x, true), cof(g, x, true)),
                       plus(mul(cof(f, x, true), cof(g, x, false)), mul(cof(f, x, false), cof(g, x, true))));
        auto const res = branch(x, std::move(hi), mul(cof(f, x, false), cof(g, x, false)));

        op.set_result(res);
        cache(std::move(op));

        return apply(w, res);
    }

    [[nodiscard]] auto norm_high(edge_ptr const& hi, bmd_int const w, expansion) -> edge_ptr override
    {
        return uedge(hi->weight() / w, hi->ch());
    }

    [[nodiscard]] auto norm_is_needed(edge_ptr const& hi, edge_ptr const& lo) const noexcept -> bool override
    {
        return norm_weight(hi, lo) != 1;
    }

    [[nodiscard]] auto norm_low(edge_ptr const& lo, bmd_int const w, expansion) -> edge_ptr override
    {
        return uedge(lo->weight() / w, lo->ch());
    }

    [[nodiscard]] auto norm_weight(edge_ptr const& hi, edge_ptr const& lo) const noexcept -> bmd_int override
    {
        return signed_gcd(hi->weight(), lo->weight());
    }

    auto plus(edge_ptr f, edge_ptr g) -> edge_ptr override  // word-level addition
    {
        assert(f);
        assert(g);

        if (f == manager::constant(0))
        {
            return g;
        }
        if (g == manager::constant(0))
        {
            return f;
        }
        if (f->ch() == g->ch())
        {
            auto const sum = f->weight() + g->weight();
            return sum == 0 ? manager::constant(0) : uedge(sum, f->ch());
        }

        // rearrange
        bmd_int w;
        if (magnitude_le(f->weight(), g->weight()))
        {
            std::swap(f, g);
            w = norm_weight(f, g);
        }
        else
        {
            w = norm_weight(g, f);
        }
        f = uedge(f->weight() / w, f->ch());
        g = uedge(g->weight() / w, g->ch());

        detail::plus op{f, g};
        if (auto const* const entry = cached(op))
        {
            return apply(w, entry->get_result());
        }

        auto const x = top_var(f, g);
        auto const res = branch(x, plus(cof(f, x, true), cof(g, x, true)), plus(cof(f, x, false), cof(g, x, false)));

        op.set_result(res);
        cache(std::move(op));

        return apply(w, res);
    }

    [[nodiscard]] auto reduced(edge_ptr const&, edge_ptr const& lo, expansion) noexcept -> edge_ptr override
    {
        return lo;
    }

    [[nodiscard]] auto reducible(edge_ptr const& hi, edge_ptr const&, expansion) const noexcept -> bool override
    {
        return hi == manager::constant(0);
    }

    [[nodiscard]] auto regw() const noexcept -> bmd_int override
    {
        return 1;
    }
};

template <class Weight>
inline auto basic_bmd<Weight>::operator-() const
{
    assert(mgr);

    return bmd{mgr->neg(f), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::operator*=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->mul(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::operator+=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->plus(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::operator-=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->sub(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::operator~() const
{
    assert(mgr);

    return bmd{mgr->complement(f), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::operator&=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->conj(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::operator|=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->disj(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::operator^=(bmd const& rhs) -> bmd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->antiv(f, rhs.f);

    return *this;
}

template <class Weight>
inline auto basic_bmd<Weight>::is_zero() const noexcept
{
    assert(mgr);

    return *this == mgr->zero();
}

template <class Weight>
inline auto basic_bmd<Weight>::is_one() const noexcept
{
    assert(mgr);

    return *this == mgr->one();
}

template <class Weight>
inline auto basic_bmd<Weight>::is_two() const noexcept
{
    assert(mgr);

    return *this == mgr->two();
}

template <class Weight>
template <typename TruthValue, typename... TruthValues>
inline auto basic_bmd<Weight>::fn(TruthValue const a, TruthValues... as) const
{
    assert(mgr);

    return bmd{mgr->fn(f, a, std::forward<TruthValues>(as)...), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::eval(std::vector<bool> const& as) const
{
    assert(mgr);

    return mgr->eval(f, as);
}

template <class Weight>
inline auto basic_bmd<Weight>::ite(bmd const& g, bmd const& h) const
{
    assert(mgr);
    assert(mgr == g.mgr);
    assert(g.mgr == h.mgr);

    return bmd{mgr->ite(f, g.f, h.f), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::size() const
{
    assert(mgr);

    return mgr->size({*this});
}

template <class Weight>
inline auto basic_bmd<Weight>::depth() const
{
    assert(mgr);

    return mgr->depth({*this});
}

template <class Weight>
inline auto basic_bmd<Weight>::path_count() const noexcept
{
    assert(mgr);

    return mgr->path_count(f);
}

template <class Weight>
inline auto basic_bmd<Weight>::is_essential(var_index const x) const noexcept
{
    assert(mgr);

    return mgr->is_essential(f, x);
}

template <class Weight>
inline auto basic_bmd<Weight>::compose(var_index const x, bmd const& g) const
{
    assert(mgr);
    assert(mgr == g.mgr);

    return bmd{mgr->compose(f, x, g.f), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::restr(var_index const x, bool const a) const
{
    assert(mgr);

    return bmd{mgr->restr(f, x, a), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::exist(var_index const x) const
{
    assert(mgr);

    return bmd{mgr->exist(f, x), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::forall(var_index const x) const
{
    assert(mgr);

    return bmd{mgr->forall(f, x), mgr};
}

template <class Weight>
inline auto basic_bmd<Weight>::dump_dot(std::ostream& os) const
{
    assert(mgr);

    mgr->dump_dot({*this}, {}, os);
}

// =====================================================================================================================
// Default: checked weights with 64 bits
// =====================================================================================================================

using bmd = basic_bmd<bmd_int>;

using bmd_manager = basic_bmd_manager<bmd_int>;

}  // namespace freddy
