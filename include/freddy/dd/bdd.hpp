#pragma once

// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/config.hpp"                     // config
#include "freddy/detail/manager.hpp"             // detail::manager
#include "freddy/detail/node.hpp"                // detail::edge_ptr
#include "freddy/detail/operation/sharpsat.hpp"  // detail::sharpsat
#include "freddy/expansion.hpp"                  // expansion::S

#include <algorithm>    // std::ranges::transform
#include <array>        // std::array
#include <bit>          // std::bit_cast
#include <cassert>      // assert
#include <cstdint>      // std::int32_t
#include <iostream>     // std::cout
#include <ostream>      // std::ostream
#include <string>       // std::string
#include <string_view>  // std::string_view
#include <utility>      // std::forward
#include <vector>       // std::vector

// *********************************************************************************************************************
// Namespaces
// *********************************************************************************************************************

namespace freddy
{

// =====================================================================================================================
// Forwards
// =====================================================================================================================

class bdd_manager;

// =====================================================================================================================
// Types
// =====================================================================================================================

class bdd final  // binary decision diagram
{
  public:
    bdd() noexcept = default;  // enable default BDD construction for compatibility with standard containers

    auto operator~() const;

    auto operator&=(bdd const&) -> bdd&;

    auto operator|=(bdd const&) -> bdd&;

    auto operator^=(bdd const&) -> bdd&;

    friend auto operator&(bdd lhs, bdd const& rhs)
    {
        lhs &= rhs;
        return lhs;
    }

    friend auto operator|(bdd lhs, bdd const& rhs)
    {
        lhs |= rhs;
        return lhs;
    }

    friend auto operator^(bdd lhs, bdd const& rhs)
    {
        lhs ^= rhs;
        return lhs;
    }

    friend auto operator==(bdd const& lhs, bdd const& rhs) noexcept
    {
        assert(lhs.mgr == rhs.mgr);  // check for the same BDD manager

        return lhs.f == rhs.f;
    }

    friend auto operator!=(bdd const& lhs, bdd const& rhs) noexcept
    {
        return !(lhs == rhs);
    }

    friend auto operator<<(std::ostream& os, bdd const& g) -> std::ostream&
    {
        os << "BDD handle: " << g.f << '\n';
        os << "BDD manager: " << g.mgr;
        return os;
    }

    [[nodiscard]] auto same_node(bdd const& g) const noexcept
    {
        assert(f);
        assert(mgr == g.mgr);  // BDD g is valid in any case

        return f->ch() == g.f->ch();
    }

    [[nodiscard]] auto is_complemented() const noexcept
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

        return bdd{f->ch()->br().hi, mgr};
    }

    [[nodiscard]] auto low() const noexcept
    {
        assert(mgr);
        assert(!is_const());

        return bdd{f->ch()->br().lo, mgr};
    }

    [[nodiscard]] auto is_zero() const noexcept;

    [[nodiscard]] auto is_one() const noexcept;

    template <typename TruthValue, typename... TruthValues>
    auto fn(TruthValue, TruthValues...) const;

    [[nodiscard]] auto eval(std::vector<bool> const&) const noexcept;

    [[nodiscard]] auto ite(bdd const&, bdd const&) const;

    [[nodiscard]] auto size() const;

    [[nodiscard]] auto depth() const;

    [[nodiscard]] auto path_count() const noexcept;

    [[nodiscard]] auto is_essential(var_index) const noexcept;

    [[nodiscard]] auto compose(var_index, bdd const&) const;

    [[nodiscard]] auto compose(std::vector<std::pair<var_index, bdd>> const&) const;

    [[nodiscard]] auto restr(var_index, bool) const;

    [[nodiscard]] auto restr(std::vector<std::pair<var_index, bool>> const&) const;

    [[nodiscard]] auto exist(var_index) const;

    [[nodiscard]] auto exist(std::vector<var_index> const&) const;

    [[nodiscard]] auto forall(var_index) const;

    [[nodiscard]] auto forall(std::vector<var_index> const&) const;

    [[nodiscard]] auto sharpsat() const;

    auto dump_dot(std::ostream& = std::cout) const;

  private:
    friend bdd_manager;

    // wrapper is controlled by its BDD manager
    bdd(detail::edge_ptr<bool, bool> f, bdd_manager* const mgr) :
            f{std::move(f)},
            mgr{mgr}
    {
        assert(this->f);
        assert(this->mgr);
    }

    detail::edge_ptr<bool, bool> f;  // BDD handle

    bdd_manager* mgr{};  // must be destroyed after this BDD wrapper
};

class bdd_manager final : public detail::manager<bool, bool>
{
  public:
    explicit bdd_manager(struct config const cfg = {}) :
            // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks) because BDD terminals are intrusive
            manager{tmls(), cfg}
    {}

    auto var(std::string_view lbl = {})
    {
        return bdd{manager::var(expansion::S, lbl), this};
    }

    auto var(var_index const x) noexcept
    {
        return bdd{manager::var(x), this};
    }

    auto zero() noexcept
    {
        return bdd{constant(0), this};
    }

    auto one() noexcept
    {
        return bdd{constant(1), this};
    }

    [[nodiscard]] auto size(std::vector<bdd> const& fs) const
    {
        return manager::size(transform(fs));
    }

    [[nodiscard]] auto depth(std::vector<bdd> const& fs) const
    {
        assert(!fs.empty());

        return manager::depth(transform(fs));
    }

    auto dump_dot(std::vector<bdd> const& fs, std::vector<std::string> const& outputs = {},
                  std::ostream& os = std::cout) const
    {
        assert(outputs.empty() ? true : outputs.size() == fs.size());

        manager::dump_dot(transform(fs), outputs, os);
    }

  private:
    friend bdd;

    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
    static auto tmls() -> std::array<edge_ptr, 2>
    {
        node_ptr const leaf{new node{false}};  // use the 0-leaf to support complemented edges and ensure canonicity
        return {edge_ptr{new edge{false, leaf}}, edge_ptr{new edge{true, leaf}}};
    }
    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)

    static auto transform(std::vector<bdd> const& gs) -> std::vector<edge_ptr>
    {
        std::vector<edge_ptr> fs(gs.size());
        std::ranges::transform(gs, fs.begin(), [](auto const& g) -> edge_ptr { return g.f; });
        return fs;
    }

    static auto ptr_key(node const* const n, bool const neg = false) noexcept -> std::uintptr_t
    {
        return std::bit_cast<std::uintptr_t>(n) | static_cast<std::uintptr_t>(neg);
    }

    auto antiv_rec(node* const fn, node* const gn) -> edge_ptr
    {
        if (fn == gn)
        {
            return constant(0);
        }
        if (fn->is_const())
        {
            return uedge(false, node_ptr{gn});
        }
        if (gn->is_const())
        {
            return uedge(false, node_ptr{fn});
        }

        auto kf = ptr_key(fn);
        auto kg = ptr_key(gn);
        if (kf > kg)
        {
            std::swap(kf, kg);
        }

        if (auto* const hit = cached_bin(detail::op_kind::ANTIV, kf, kg))
        {
            return edge_ptr{hit};
        }

        auto const fx = fn->br().x;
        auto const gx = gn->br().x;
        auto const x = var_level(fx) <= var_level(gx) ? fx : gx;
        bool const f_at_x = (fx == x);
        bool const g_at_x = (gx == x);

        auto* const f_hi_node = f_at_x ? fn->br().hi->ch().get() : fn;
        auto* const g_hi_node = g_at_x ? gn->br().hi->ch().get() : gn;
        bool const f_hi_w = f_at_x ? fn->br().hi->weight() : false;
        bool const g_hi_w = g_at_x ? gn->br().hi->weight() : false;

        auto hi = antiv_rec(f_hi_node, g_hi_node);
        if (f_hi_w != g_hi_w)
        {
            hi = complement(hi);
        }

        // Normalized BDD low edges are always uncomplemented.
        auto lo = antiv_rec(f_at_x ? fn->br().lo->ch().get() : fn, g_at_x ? gn->br().lo->ch().get() : gn);

        auto res = branch(x, std::move(hi), std::move(lo));
        cache_bin(detail::op_kind::ANTIV, kf, kg, res.get());
        return res;
    }

    auto antiv(edge_ptr const& f, edge_ptr const& g) -> edge_ptr
    {
        assert(f);
        assert(g);

        auto* const fn = f->ch().get();
        auto* const gn = g->ch().get();
        if (fn == gn)
        {
            return constant(f->weight() != g->weight() ? 1 : 0);
        }
        if (fn->is_const())
        {
            return f->weight() ? complement(g) : g;
        }
        if (gn->is_const())
        {
            return g->weight() ? complement(f) : f;
        }

        auto res = antiv_rec(fn, gn);
        return (f->weight() != g->weight()) ? complement(res) : res;
    }

    auto sharpsat(edge_ptr const& f)
    {
        assert(f);

        if (f->is_const())
        {
            return f == constant(0) ? 0 : static_cast<double>(1uz << var_count());  // 2^var_count()
        }

        detail::sharpsat op{f};
        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        auto count = (sharpsat(f->ch()->br().hi) + sharpsat(f->ch()->br().lo)) / 2;
        if (f->weight())
        {  // complemented edge
            count = static_cast<double>(1uz << var_count()) - count;
        }

        op.set_result(count);
        return cache(std::move(op))->get_result();
    }

    [[nodiscard]] auto agg(bool const& w, bool const& val) const noexcept -> bool override
    {
        return w != val;  // XOR
    }

    [[nodiscard]] auto comb(bool const& w1, bool const& w2) const noexcept -> bool override
    {
        return w1 != w2;
    }

    auto complement(edge_ptr const& f) -> edge_ptr override  // O(1) instead of O(n) where n is the number of nodes
    {
        assert(f);

        return f->weight() ? uedge(false, f->ch()) : uedge(true, f->ch());
    }

    auto apply(bool const& w, edge_ptr const& f) -> edge_ptr override
    {
        assert(f);

        return w ? uedge(!f->weight(), f->ch()) : f;
    }

    auto conj_rec(edge* const fe, bool const fflip, edge* const ge, bool const gflip) -> edge_ptr
    {
        bool const fneg = (fe->weight() != fflip);
        bool const gneg = (ge->weight() != gflip);
        auto* const fn = fe->ch().get();
        auto* const gn = ge->ch().get();

        if (fn->is_const())
        {
            if (!fneg)
            {
                return constant(0);
            }
            return gflip ? uedge(gneg, ge->ch()) : edge_ptr{ge};
        }
        if (gn->is_const())
        {
            if (!gneg)
            {
                return constant(0);
            }
            return fflip ? uedge(fneg, fe->ch()) : edge_ptr{fe};
        }
        if (fn == gn)
        {
            if (fneg != gneg)
            {
                return constant(0);
            }
            return fflip ? uedge(fneg, fe->ch()) : edge_ptr{fe};
        }

        auto kf = ptr_key(fn, fneg);
        auto kg = ptr_key(gn, gneg);
        if (kf > kg)
        {
            std::swap(kf, kg);
        }

        if (auto* const hit = cached_bin(detail::op_kind::CONJ, kf, kg))
        {
            return edge_ptr{hit};
        }

        auto const fx = fn->br().x;
        auto const gx = gn->br().x;
        auto const x = var_level(fx) <= var_level(gx) ? fx : gx;
        bool const f_at_x = (fx == x);
        bool const g_at_x = (gx == x);

        auto* const f_hi = f_at_x ? fn->br().hi.get() : fe;
        auto* const f_lo = f_at_x ? fn->br().lo.get() : fe;
        bool const f_cflip = f_at_x ? fneg : fflip;

        auto* const g_hi = g_at_x ? gn->br().hi.get() : ge;
        auto* const g_lo = g_at_x ? gn->br().lo.get() : ge;
        bool const g_cflip = g_at_x ? gneg : gflip;

        auto hi = conj_rec(f_hi, f_cflip, g_hi, g_cflip);
        auto lo = conj_rec(f_lo, f_cflip, g_lo, g_cflip);

        auto res = branch(x, std::move(hi), std::move(lo));
        cache_bin(detail::op_kind::CONJ, kf, kg, res.get());
        return res;
    }

    auto conj(edge_ptr const& f, edge_ptr const& g) -> edge_ptr override
    {
        assert(f);
        assert(g);

        return conj_rec(f.get(), false, g.get(), false);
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

        return complement(conj_rec(f.get(), true, g.get(), true));
    }

    auto materialize(edge* const e, bool const flip, bool const neg) -> edge_ptr
    {
        return flip ? uedge(neg, e->ch()) : edge_ptr{e};
    }

    [[nodiscard]] auto ite_top_var(var_index const fx, var_index const gx, var_index const hx) const noexcept
        -> var_index
    {
        auto x = fx;
        auto xl = var_level(fx);
        if (auto const gl = var_level(gx); gl < xl)
        {
            x = gx;
            xl = gl;
        }
        if (var_level(hx) < xl)
        {
            x = hx;
        }
        return x;
    }

    auto ite_terminal(edge* const fe, bool const fflip, edge* const ge, bool const gflip, edge* const he,
                      bool const hflip) -> edge_ptr
    {
        bool const fneg = (fe->weight() != fflip);
        bool const gneg = (ge->weight() != gflip);
        bool const hneg = (he->weight() != hflip);
        auto const* const fn = fe->ch().get();
        auto const* const gn = ge->ch().get();
        auto const* const hn = he->ch().get();

        if (fn->is_const())
        {
            return fneg ? materialize(ge, gflip, gneg) : materialize(he, hflip, hneg);
        }
        if (gn == hn && gneg == hneg)
        {
            return materialize(ge, gflip, gneg);
        }
        if (gn->is_const() && hn->is_const())
        {
            return gneg ? materialize(fe, fflip, fneg) : materialize(fe, !fflip, !fneg);
        }
        return {};
    }

    auto ite_binary_case(edge* const fe, bool const fflip, edge* const ge, bool const gflip, edge* const he,
                         bool const hflip) -> edge_ptr
    {
        auto* const fn = fe->ch().get();
        auto* const gn = ge->ch().get();
        auto* const hn = he->ch().get();
        bool const gneg = (ge->weight() != gflip);
        bool const hneg = (he->weight() != hflip);

        if (gn == fn || gn->is_const())
        {
            bool const g_is_one = (gn == fn) ? !gneg : gneg;
            return g_is_one ? complement(conj_rec(fe, !fflip, he, !hflip)) : conj_rec(fe, !fflip, he, hflip);
        }
        if (hn == fn || hn->is_const())
        {
            return hneg ? complement(conj_rec(fe, fflip, ge, !gflip)) : conj_rec(fe, fflip, ge, gflip);
        }
        if (gn == hn)
        {
            // h == ~g => ite(f, g, ~g) == (fn ^ gn) ^ !gneg
            auto res = antiv_rec(fn, gn);
            return !gneg ? complement(res) : res;
        }
        return {};
    }

    auto ite_rec(edge* const fe, bool fflip, edge* ge, bool gflip, edge* he, bool hflip) -> edge_ptr
    {
        if (auto term = ite_terminal(fe, fflip, ge, gflip, he, hflip))
        {
            return term;
        }

        // Canonicalize f to regular: ite(~f, g, h) == ite(f, h, g).
        if (fe->weight() != fflip)
        {
            std::swap(ge, he);
            std::swap(gflip, hflip);
            fflip = fe->weight();
        }

        if (auto bin = ite_binary_case(fe, fflip, ge, gflip, he, hflip))
        {
            return bin;
        }

        // Pull complement out of g: ite(f, ~g, h) == ~ite(f, g, ~h).
        bool const out_neg = (ge->weight() != gflip);
        if (out_neg)
        {
            gflip = !gflip;
            hflip = !hflip;
        }

        auto* const fn = fe->ch().get();
        auto* const gn = ge->ch().get();
        auto* const hn = he->ch().get();
        bool const hneg = (he->weight() != hflip);

        auto const kf = ptr_key(fn);
        auto const kg = ptr_key(gn);
        auto const kh = ptr_key(hn, hneg);

        if (auto* const hit = cached_tern(detail::op_kind::ITE, kf, kg, kh))
        {
            return out_neg ? complement(edge_ptr{hit}) : edge_ptr{hit};
        }

        auto const fx = fn->br().x;
        auto const gx = gn->br().x;
        auto const hx = hn->br().x;
        auto const x = ite_top_var(fx, gx, hx);

        bool const f_at_x = (fx == x);
        bool const g_at_x = (gx == x);
        bool const h_at_x = (hx == x);

        auto hi = ite_rec(f_at_x ? fn->br().hi.get() : fe, f_at_x ? false : fflip, g_at_x ? gn->br().hi.get() : ge,
                          g_at_x ? false : gflip, h_at_x ? hn->br().hi.get() : he, h_at_x ? hneg : hflip);
        auto lo = ite_rec(f_at_x ? fn->br().lo.get() : fe, f_at_x ? false : fflip, g_at_x ? gn->br().lo.get() : ge,
                          g_at_x ? false : gflip, h_at_x ? hn->br().lo.get() : he, h_at_x ? hneg : hflip);

        auto res = branch(x, std::move(hi), std::move(lo));
        cache_tern(detail::op_kind::ITE, kf, kg, kh, res.get());
        return out_neg ? complement(res) : res;
    }

    [[nodiscard]] auto expanded(edge_ptr const& f, bool, expansion) const noexcept -> edge_ptr override
    {
        return f;
    }

    auto ite(edge_ptr f, edge_ptr g, edge_ptr h) -> edge_ptr override
    {
        assert(f);
        assert(g);
        assert(h);

        return ite_rec(f.get(), false, g.get(), false, h.get(), false);
    }

    [[nodiscard]] auto merge(bool const& val1, bool const& val2) const noexcept -> bool override
    {
        return val1 != val2;
    }

    auto mul(edge_ptr f, edge_ptr g) -> edge_ptr override
    {
        return conj(f, g);
    }

    [[nodiscard]] auto norm_high(edge_ptr const& hi, bool const w, expansion) -> edge_ptr override
    {
        return apply(w, hi);
    }

    [[nodiscard]] auto norm_is_needed(edge_ptr const&, edge_ptr const& lo) const noexcept -> bool override
    {
        return lo->weight();
    }

    [[nodiscard]] auto norm_low(edge_ptr const& lo, bool const w, expansion) -> edge_ptr override
    {
        return apply(w, lo);
    }

    [[nodiscard]] auto norm_weight(edge_ptr const&, edge_ptr const& lo) const noexcept -> bool override
    {
        return lo->weight();
    }

    auto plus(edge_ptr f, edge_ptr g) -> edge_ptr override
    {
        return antiv(f, g);
    }

    [[nodiscard]] auto reduced(edge_ptr const& hi, edge_ptr const&, expansion) noexcept -> edge_ptr override
    {
        return hi;  // without limitation of generality
    }

    [[nodiscard]] auto reducible(edge_ptr const& hi, edge_ptr const& lo, expansion) const noexcept -> bool override
    {  // redundancy rule
        return hi == lo;
    }

    [[nodiscard]] auto regw() const noexcept -> bool override
    {
        return false;  // means a regular (non-complemented) edge
    }
};

inline auto bdd::operator~() const
{
    assert(mgr);

    return bdd{mgr->complement(f), mgr};
}

inline auto bdd::operator&=(bdd const& rhs) -> bdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->conj(f, rhs.f);

    return *this;
}

inline auto bdd::operator|=(bdd const& rhs) -> bdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->disj(f, rhs.f);

    return *this;
}

inline auto bdd::operator^=(bdd const& rhs) -> bdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->antiv(f, rhs.f);

    return *this;
}

inline auto bdd::is_zero() const noexcept
{
    assert(mgr);

    return *this == mgr->zero();
}

inline auto bdd::is_one() const noexcept
{
    assert(mgr);

    return *this == mgr->one();
}

template <typename TruthValue, typename... TruthValues>
inline auto bdd::fn(TruthValue const a, TruthValues... as) const
{
    assert(mgr);

    return bdd{mgr->fn(f, a, std::forward<TruthValues>(as)...), mgr};
}

inline auto bdd::eval(std::vector<bool> const& as) const noexcept
{
    assert(mgr);

    return mgr->eval(f, as);
}

inline auto bdd::ite(bdd const& g, bdd const& h) const
{
    assert(mgr);
    assert(mgr == g.mgr);
    assert(g.mgr == h.mgr);  // transitive property

    return bdd{mgr->ite(f, g.f, h.f), mgr};
}

inline auto bdd::size() const
{
    assert(mgr);

    return mgr->size({*this});
}

inline auto bdd::depth() const
{
    assert(mgr);

    return mgr->depth({*this});
}

inline auto bdd::path_count() const noexcept
{
    assert(mgr);

    return mgr->path_count(f);
}

inline auto bdd::is_essential(var_index const x) const noexcept
{
    assert(mgr);

    return mgr->is_essential(f, x);
}

inline auto bdd::compose(var_index const x, bdd const& g) const
{
    assert(mgr);
    assert(mgr == g.mgr);

    return bdd{mgr->compose(f, x, g.f), mgr};
}

inline auto bdd::compose(std::vector<std::pair<var_index, bdd>> const& subst) const
{
    assert(mgr);

    std::vector<std::pair<var_index, detail::edge_ptr<bool, bool>>> edges;
    edges.reserve(subst.size());
    for (auto const& [x, g] : subst)
    {
        assert(mgr == g.mgr);

        edges.emplace_back(x, g.f);
    }
    return bdd{mgr->compose(f, edges), mgr};
}

inline auto bdd::restr(var_index const x, bool const a) const
{
    assert(mgr);

    return bdd{mgr->restr(f, x, a), mgr};
}

inline auto bdd::restr(std::vector<std::pair<var_index, bool>> const& assign) const
{
    assert(mgr);

    return bdd{mgr->restr(f, assign), mgr};
}

inline auto bdd::exist(var_index const x) const
{
    assert(mgr);

    return bdd{mgr->exist(f, x), mgr};
}

inline auto bdd::exist(std::vector<var_index> const& xs) const
{
    assert(mgr);

    return bdd{mgr->exist(f, xs), mgr};
}

inline auto bdd::forall(var_index const x) const
{
    assert(mgr);

    return bdd{mgr->forall(f, x), mgr};
}

inline auto bdd::forall(std::vector<var_index> const& xs) const
{
    assert(mgr);

    return bdd{mgr->forall(f, xs), mgr};
}

inline auto bdd::sharpsat() const
{
    assert(mgr);

    return mgr->sharpsat(f);
}

inline auto bdd::dump_dot(std::ostream& os) const
{
    assert(mgr);

    mgr->dump_dot({*this}, {}, os);
}

}  // namespace freddy
