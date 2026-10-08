#pragma once

// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/config.hpp"                  // config
#include "freddy/detail/manager.hpp"          // detail::manager
#include "freddy/detail/operation/conj.hpp"   // detail::conj
#include "freddy/detail/operation/ite.hpp"    // detail::ite (cache key for diff)
#include "freddy/detail/operation/mul.hpp"    // detail::mul
#include "freddy/detail/operation/plus.hpp"   // detail::plus
#include "freddy/expansion.hpp"               // expansion::S

#include <algorithm>      // std::ranges::count, std::ranges::transform
#include <array>          // std::array
#include <cassert>        // assert
#include <iostream>       // std::cout
#include <numeric>        // std::iota
#include <string>         // std::string
#include <string_view>    // std::string_view
#include <utility>        // std::forward
#include <vector>         // std::vector


namespace freddy
{

// =====================================================================================================================
// Forwards
// =====================================================================================================================

class zdd_manager;

// =====================================================================================================================
// ZDD wrapper (handle class)
// =====================================================================================================================

class zdd final
{
  public:
    zdd() noexcept = default;

    auto operator&=(zdd const&) -> zdd&;
    auto operator|=(zdd const&) -> zdd&;

    // negation (Complement)
    auto operator~() const -> zdd;

    // Produkt P * Q = {p u q | p in P, q in Q}
    auto operator*=(zdd const&) -> zdd&;
    friend auto operator*(zdd lhs, zdd const& rhs)
    {
        lhs *= rhs;
        return lhs;
    }

    friend auto operator&(zdd lhs, zdd const& rhs)
    {
        lhs &= rhs;
        return lhs;
    }

    friend auto operator|(zdd lhs, zdd const& rhs)
    {
        lhs |= rhs;
        return lhs;
    }

    friend auto operator==(zdd const& lhs, zdd const& rhs) noexcept
    {
        assert(lhs.mgr == rhs.mgr);
        return lhs.f == rhs.f;
    }

    friend auto operator!=(zdd const& lhs, zdd const& rhs) noexcept
    {
        return !(lhs == rhs);
    }

    [[nodiscard]] auto same_node(zdd const& g) const noexcept
    {
        assert(f);
        assert(mgr == g.mgr);

        return f->ch() == g.f->ch();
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
        return zdd{f->ch()->br().hi, mgr};
    }

    [[nodiscard]] auto low() const noexcept
    {
        assert(mgr);
        assert(!is_const());
        return zdd{f->ch()->br().lo, mgr};
    }

    [[nodiscard]] auto is_zero() const noexcept;
    [[nodiscard]] auto is_one() const noexcept;

    [[nodiscard]] auto eval(std::vector<bool> const&) const noexcept;

    [[nodiscard]] auto size() const;
    [[nodiscard]] auto depth() const;

    [[nodiscard]] auto path_count() const noexcept;

    [[nodiscard]] auto is_essential(var_index) const noexcept;

    [[nodiscard]] auto compose(var_index, zdd const&) const;

    [[nodiscard]] auto restr(var_index, bool) const;

    [[nodiscard]] auto exist(var_index) const;

    [[nodiscard]] auto forall(var_index) const;

    auto dump_dot(std::ostream& = std::cout) const;

  private:
    friend zdd_manager;

    zdd(detail::edge_ptr<bool, bool> f, zdd_manager* const mgr) :
            f{std::move(f)},
            mgr{mgr}
    {
        assert(this->f);
        assert(this->mgr);
    }

    detail::edge_ptr<bool, bool> f;
    zdd_manager* mgr{};
};

// =====================================================================================================================
// ZDD manager
// =====================================================================================================================

class zdd_manager final : public detail::manager<bool, bool>
{
  public:
    // the variable space is fixed on construction: no variables can be added afterwards
    explicit zdd_manager(std::vector<std::string> const& space, struct config const cfg = {}) :
            manager{tmls(), cfg}  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)
    {
        for (auto const& lbl : space)
        {
            manager::var(expansion::S, lbl);
        }
    }

    auto var(var_index const x) noexcept
    {
        return zdd{manager::var(x), this};
    }

    // Universalmenge: U = prod_j (x_j + 1), alle Kombinationen des Variablenraums
    auto universe()
    {
        auto result = constant(1);

        for (var_index j = 0; j < var_count(); ++j)
        {
            result = mul(result, disj(manager::var(j), constant(1)));  // * (x_j + 1)
        }

        return zdd{std::move(result), this};
    }

    // One-Set: x * U, alle Kombinationen, die x enthalten
    auto one_set(var_index const x)
    {
        assert(x < var_count());

        return zdd{mul(manager::var(x), universe().f), this};
    }

    auto zero() noexcept
    {
        return zdd{constant(0), this};
    }

    auto one() noexcept
    {
        return zdd{constant(1), this};
    }

    [[nodiscard]] auto size(std::vector<zdd> const& fs) const
    {
        return manager::size(transform(fs));
    }

    [[nodiscard]] auto depth(std::vector<zdd> const& fs) const
    {
        assert(!fs.empty());
        return manager::depth(transform(fs));
    }

    auto dump_dot(std::vector<zdd> const& fs, std::vector<std::string> const& outputs = {},
                  std::ostream& os = std::cout) const
    {
        assert(outputs.empty() ? true : outputs.size() == fs.size());
        manager::dump_dot(transform(fs), outputs, os);
    }

  private:
    friend zdd;

    // Terminal nodes: {} (empty family) and {{}} (family containing empty set)
    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
    static auto tmls() -> std::array<edge_ptr, 2>
    {
        node_ptr const leaf0{new node{false}};
        node_ptr const leaf1{new node{true}};

        return {
            edge_ptr{new edge{false, leaf0}},
            edge_ptr{new edge{false, leaf1}}
        };
    }

    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
    static auto transform(std::vector<zdd> const& gs) -> std::vector<edge_ptr>
    {
        std::vector<edge_ptr> fs(gs.size());
        std::ranges::transform(gs, fs.begin(), [](auto const& g) { return g.f; });
        return fs;
    }

    auto conj(edge_ptr const& f, edge_ptr const& g) -> edge_ptr override
    {
        assert(f);
        assert(g);

        if (f == constant(0) || g == constant(0))
        {
            return constant(0);
        }
        if (f == g)
        {
            return f;
        }

        detail::conj op{f, g};
        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        auto const x = top_var(f, g);
        // P.top == x / Q.top == x (terminals lie below all variables, as in the paper)
        auto const ftop = !f->is_const() && f->ch()->br().x == x;
        auto const gtop = !g->is_const() && g->ch()->br().x == x;

        // if (P.top < Q.top) R <- P0 n Q;
        if (ftop && !gtop)
            op.set_result(conj(cof(f,x,false),g));

        // if (P.top > Q.top) R <- P n Q0;
        if (!ftop && gtop)
            op.set_result(conj(f,cof(g,x,false)));

        // if (P.top = Q.top) R <- Getnode(P.top, P0 n Q0, P1 n Q1);
        if (ftop && gtop)
        {
            auto hi = conj(cof(f, x, true), cof(g, x, true));
            auto lo = conj(cof(f, x, false), cof(g, x, false));
            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        return cache(std::move(op))->get_result();
    }

    auto disj(edge_ptr const& f, edge_ptr const& g) -> edge_ptr override
    {
        assert(f);
        assert(g);

        // ∅ ∪ G = G
        if (f == constant(0))
        {
            return g;
        }

        // F ∪ ∅ = F || F ∪ F = F
        if (g == constant(0) || f == g)
        {
            return f;
        }

        detail::plus op{f, g};

        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        auto const x = top_var(f, g);
        // P.top == x / Q.top == x
        auto const ftop = !f->is_const() && f->ch()->br().x == x;
        auto const gtop = !g->is_const() && g->ch()->br().x == x;

        // if (P.top < Q.top)
        // R <- Getnode(P.top, P0 ∪ Q, P1);
        if (ftop && !gtop)
        {
            auto hi = cof(f, x, true);               // P1
            auto lo = disj(cof(f, x, false), g);     // P0 ∪ Q

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        // if (P.top > Q.top)
        // R <- Getnode(Q.top, P ∪ Q0, Q1);
        if (!ftop && gtop)
        {
            auto hi = cof(g, x, true);               // Q1
            auto lo = disj(f, cof(g, x, false));     // P ∪ Q0

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        // if (P.top = Q.top)
        // R <- Getnode(P.top, P0 ∪ Q0, P1 ∪ Q1);
        if (ftop && gtop)
        {
            auto hi = disj(cof(f, x, true), cof(g, x, true));
            auto lo = disj(cof(f, x, false), cof(g, x, false));

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        return cache(std::move(op))->get_result();
    }

    // Product
    auto mul(edge_ptr f, edge_ptr g) -> edge_ptr override
    {
        assert(f);
        assert(g);

        // P * 0 = 0
        if (f == constant(0) || g == constant(0))
        {
            return constant(0);
        }

        // 1 * Q = Q
        if (f == constant(1))
        {
            return g;
        }

        // P * 1 = P
        if (g == constant(1))
        {
            return f;
        }

        detail::mul op{f, g};
        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        auto const x = top_var(f, g);

        // P.top == x / Q.top == x
        auto const ftop = !f->is_const() && f->ch()->br().x == x;
        auto const gtop = !g->is_const() && g->ch()->br().x == x;

        // P.top < Q.top
        // hi = P1 * Q
        // lo = P0 * Q
        if (ftop && !gtop)
        {
            auto hi = mul(cof(f, x, true), g);
            auto lo = mul(cof(f, x, false), g);

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        // P.top > Q.top
        // hi = P * Q1
        // lo = P * Q0
        if (!ftop && gtop)
        {
            auto hi = mul(f, cof(g, x, true));
            auto lo = mul(f, cof(g, x, false));

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        // P.top = Q.top
        if (ftop && gtop)
        {
            auto const f_hi = cof(f, x, true);   // P1
            auto const f_lo = cof(f, x, false);  // P0

            auto const g_hi = cof(g, x, true);   // Q1
            auto const g_lo = cof(g, x, false);  // Q0

            // hi = P1Q1 ∪ P1Q0 ∪ P0Q1
            auto hi1 = mul(f_hi, g_hi);
            auto hi2 = mul(f_hi, g_lo);
            auto hi3 = mul(f_lo, g_hi);

            auto hi = disj(disj(hi1, hi2), hi3);

            // lo = P0Q0
            auto lo = mul(f_lo, g_lo);

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        return cache(std::move(op))->get_result();
    }

    // Differenz P \ Q
    auto diff(edge_ptr const& f, edge_ptr const& g) -> edge_ptr
    {
        assert(f);
        assert(g);

        // ∅ \ Q = ∅ || P \ P = ∅
        if (f == constant(0) || f == g)
        {
            return constant(0);
        }

        // P \ ∅ = P
        if (g == constant(0))
        {
            return f;
        }

        // P \ Q != Q \ P
        detail::ite op{f, g, constant(0)};
        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        auto const x = top_var(f, g);
        // P.top == x / Q.top == x
        auto const ftop = !f->is_const() && f->ch()->br().x == x;
        auto const gtop = !g->is_const() && g->ch()->br().x == x;

        // if (P.top < Q.top) R <- Getnode(P.top, P0 \ Q, P1);
        if (ftop && !gtop)
        {
            auto hi = cof(f, x, true);            // P1
            auto lo = diff(cof(f, x, false), g);  // P0 \ Q

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        // if (P.top > Q.top) R <- P \ Q0;
        if (!ftop && gtop)
            op.set_result(diff(f, cof(g, x, false)));

        // if (P.top = Q.top) R <- Getnode(P.top, P0 \ Q0, P1 \ Q1);
        if (ftop && gtop)
        {
            auto hi = diff(cof(f, x, true), cof(g, x, true));
            auto lo = diff(cof(f, x, false), cof(g, x, false));

            op.set_result(branch(x, std::move(hi), std::move(lo)));
        }

        return cache(std::move(op))->get_result();
    }

    // Complement: ~F = U \ F
    auto complement(edge_ptr const& f) -> edge_ptr override
    {
        assert(f);

        return diff(universe().f, f);
    }

    auto path_count(edge_ptr const& f) const noexcept -> double
    {
        assert(f);

        if (f == constant(0))
        {
            return 0.0;
        }
        if (f == constant(1))
        {
            return 1.0;
        }

        return path_count(f->ch()->br().hi) + path_count(f->ch()->br().lo);
    }

    auto plus(edge_ptr f, edge_ptr g) -> edge_ptr override
    {
        return disj(f, g);
    }

    [[nodiscard]] auto agg(bool const&, bool const& val) const -> bool override
    {
        return val;
    }
    [[nodiscard]] auto comb(bool const& w1, bool const& w2) const -> bool override
    {
        return w1 != w2;
    }
    [[nodiscard]] auto merge(bool const& v1, bool const& v2) const -> bool override
    {
        return v1 || v2;
    }
    [[nodiscard]] auto regw() const -> bool override
    {
        return false;
    }
    [[nodiscard]] auto norm_weight(edge_ptr const&, edge_ptr const&) const -> bool override
    {
        return false;
    }
    [[nodiscard]] auto norm_is_needed(edge_ptr const&, edge_ptr const&) const -> bool override
    {
        return false;
    }
    auto norm_high(edge_ptr const& hi, bool, expansion) -> edge_ptr override
    {
        return hi;
    }
    auto norm_low(edge_ptr const& lo, bool, expansion) -> edge_ptr override
    {
        return lo;
    }

    [[nodiscard]] auto denorm_high(edge_ptr const& f) -> edge_ptr override
    {
        assert(f);
        assert(!f->is_const());
        return f->ch()->br().hi;
    }
    [[nodiscard]] auto denorm_low(edge_ptr const& f) -> edge_ptr override
    {
        assert(f);
        assert(!f->is_const());
        return f->ch()->br().lo;
    }

    [[nodiscard]] auto reducible(edge_ptr const& hi, edge_ptr const&, expansion) const -> bool override
    {
        return hi == constant(0);
    }
    [[nodiscard]] auto reduced(edge_ptr const&, edge_ptr const& lo, expansion) -> edge_ptr override
    {
        return lo;
    }
    [[nodiscard]] auto expanded(edge_ptr const& f, bool const a, expansion) const -> edge_ptr override
    {
        return a ? constant(0) : f;
    }
};

// =====================================================================================================================
// ZDD inline methods
// =====================================================================================================================

inline auto zdd::operator&=(zdd const& rhs) -> zdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);
    f = mgr->conj(f, rhs.f);
    return *this;
}

inline auto zdd::operator|=(zdd const& rhs) -> zdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);
    f = mgr->disj(f, rhs.f);
    return *this;
}

inline auto zdd::operator*=(zdd const& rhs) -> zdd&
{
    assert(mgr);
    assert(mgr == rhs.mgr);

    f = mgr->mul(f, rhs.f);

    return *this;
}

inline auto zdd::operator~() const -> zdd
{
    assert(mgr);
    return zdd{mgr->complement(f), mgr};
}

inline auto zdd::is_zero() const noexcept
{
    assert(mgr);
    return *this == mgr->zero();
}

inline auto zdd::is_one() const noexcept
{
    assert(mgr);
    return *this == mgr->one();
}

inline auto zdd::eval(std::vector<bool> const& as) const noexcept
{
    assert(mgr);
    assert(as.size() == mgr->var_count());

    // manager::eval ignoriert uebersprungene Ebenen (BDD: don't care), im ZDD bedeuten sie aber x = 0
    auto g = f;
    std::size_t hits = 0;  // Variablen mit Belegung 1, die auf dem Pfad liegen

    while (!g->is_const())
    {
        auto const& br = g->ch()->br();
        if (as[br.x])
        {
            ++hits;
            g = br.hi;
        }
        else
        {
            g = br.lo;
        }
    }

    // jede 1 der Belegung muss auf dem Pfad liegen, sonst wurde eine 0-Ebene uebersprungen
    return zdd{g, mgr}.is_one() && hits == static_cast<std::size_t>(std::ranges::count(as, true));
}

inline auto zdd::size() const
{
    assert(mgr);
    return mgr->size({*this});
}

inline auto zdd::depth() const
{
    assert(mgr);
    return mgr->depth({*this});
}

inline auto zdd::path_count() const noexcept
{
    assert(mgr);

    return mgr->path_count(f);
}

inline auto zdd::is_essential(var_index const x) const noexcept
{
    assert(mgr);

    return mgr->is_essential(f, x);
}

inline auto zdd::compose(var_index const x, zdd const& g) const
{
    assert(mgr);
    assert(mgr == g.mgr);

    return zdd{mgr->compose(f, x, g.f), mgr};
}

inline auto zdd::restr(var_index const x, bool const a) const
{
    assert(mgr);

    return zdd{mgr->restr(f, x, a), mgr};
}

inline auto zdd::exist(var_index const x) const
{
    assert(mgr);

    return zdd{mgr->exist(f, x), mgr};
}

inline auto zdd::forall(var_index const x) const
{
    assert(mgr);

    return zdd{mgr->forall(f, x), mgr};
}

inline auto zdd::dump_dot(std::ostream& os) const
{
    assert(mgr);
    mgr->dump_dot({*this}, {}, os);
}

}  // namespace freddy