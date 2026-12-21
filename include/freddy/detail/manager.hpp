#pragma once

// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/config.hpp"                      // config
#include "freddy/detail/common.hpp"               // parallel_for
#include "freddy/detail/edge.hpp"                 // detail::edge
#include "freddy/detail/node.hpp"                 // detail::node
#include "freddy/detail/op_cache.hpp"             // detail::op_cache
#include "freddy/detail/operation.hpp"            // operation
#include "freddy/detail/operation/compose.hpp"    // detail::compose
#include "freddy/detail/operation/has_const.hpp"  // detail::has_const
#include "freddy/detail/operation/restr.hpp"      // detail::restr
#include "freddy/detail/variable.hpp"             // variable
#include "freddy/expansion.hpp"                   // to_string

#include <boost/smart_ptr/intrusive_ptr.hpp>       // boost::intrusive_ptr
#include <boost/unordered/unordered_flat_map.hpp>  // boost::unordered_flat_map
#include <boost/unordered/unordered_flat_set.hpp>  // boost::unordered::erase_if

#include <algorithm>    // std::ranges::fold_left
#include <array>        // std::array
#include <bit>          // std::bit_cast
#include <cassert>      // assert
#include <cmath>        // std::ceil
#include <concepts>     // std::same_as
#include <cstddef>      // std::size_t
#include <cstdint>      // std::int8_t, std::uintptr_t
#include <format>       // std::format
#include <limits>       // std::numeric_limits
#include <memory>       // std::unique_ptr
#include <ostream>      // std::ostream
#include <ranges>       // std::views::iota
#include <stdexcept>    // std::overflow_error
#include <string>       // std::string
#include <string_view>  // std::string_view
#include <type_traits>  // std::is_base_of_v
#include <utility>      // std::pair
#include <vector>       // std::vector

// *********************************************************************************************************************
// Namespaces
// *********************************************************************************************************************

namespace freddy::detail
{

using namespace std::literals;  // sv

// =====================================================================================================================
// Types
// =====================================================================================================================

template <hashable EWeight, hashable NValue>  // edge weight, node value
class manager
{
  public:
    manager(manager const&) = delete;  // because UTs, among others, constitute the manager

    auto operator=(manager const&) = delete;

    friend auto operator<<(std::ostream& os, manager const& mgr) -> std::ostream&
    {
        auto print_thead = [&os](std::string_view title) {
            os << title << '\n';
            os << std::format("{:-<60}\n", '-');
        };

        auto print_tbody = [&os](auto const& ht, std::string_view prefix) {
            static constexpr auto row_fmt = "{:2} {:35} | {:19}"sv;

            os << std::format(row_fmt, prefix, "#Elements", ht.size()) << '\n';
            os << std::format(row_fmt, prefix, "Max load", ht.max_load()) << '\n';
            os << std::format(row_fmt, prefix, "#Buckets", ht.bucket_count());  // How large do hash tables get?
#ifdef BOOST_UNORDERED_ENABLE_STATS  // output statistics in order to evaluate hash quality and impact
            static constexpr auto row_fmt_f = "{:2} {:35} | {:19.2f}"sv;

            auto const& stats = ht.get_stats();

            os << '\n' << std::format(row_fmt, prefix, "Insertion count", stats.insertion.count) << '\n';
            if (stats.insertion.count != 0)
            {  // operation was performed at least once
                // average number of bucket groups accessed during insertion
                os << std::format(row_fmt_f, prefix, "Avg insertion probe length",
                                  stats.insertion.probe_length.average)  // should be close to 1.0
                   << '\n';

                assert(stats.unsuccessful_lookup.count != 0);

                // average number of elements compared during lookup
                os << std::format(row_fmt_f, prefix, "Avg unsuccessful lookup comparisons",
                                  stats.unsuccessful_lookup.num_comparisons.average)  // should be close to 0.0
                   << '\n';

                os << std::format(row_fmt_f, prefix, "Miss rate",
                                  (static_cast<double>(stats.insertion.count) /
                                   (stats.insertion.count + stats.successful_lookup.count)) *
                                      100)
                   << '\n';

                assert(stats.insertion.count >= ht.size());

                // indicates how well the GC works
                os << std::format(row_fmt, prefix, "Cleaned elements", stats.insertion.count - ht.size()) << '\n';
                os << std::format(row_fmt_f, prefix, "Read/Write",  // How often is an element reused?
                                  static_cast<double>(stats.successful_lookup.count) / stats.insertion.count)
                   << '\n';
            }

            os << std::format(row_fmt, prefix, "Successful lookup count", stats.successful_lookup.count);
            if (stats.successful_lookup.count != 0)
            {
                os << '\n'
                   << std::format(row_fmt_f, prefix, "Avg successful lookup probe length",
                                  stats.successful_lookup.probe_length.average);
                os << '\n'
                   << std::format(row_fmt_f, prefix, "Avg successful lookup comparisons",
                                  stats.successful_lookup.num_comparisons.average);  // should be close to 1.0

                os << '\n'
                   << std::format(row_fmt_f, prefix, "Hit rate",
                                  (static_cast<double>(stats.successful_lookup.count) /
                                   (stats.insertion.count + stats.successful_lookup.count)) *
                                      100);
            }
#endif
        };

        for (auto const x : mgr.lvl2var)  // variable with respect to the current order
        {
            print_thead("Variable \""s + std::string{mgr.vlist[x].label()} + "\" [" +
                        to_string(mgr.vlist[x].decomposition()) + ']');
            print_tbody(mgr.vlist[x].edge_table(), "ET");  // edge table
            os << '\n';
            print_tbody(mgr.vlist[x].node_table(), "NT");  // node table
            os << "\n\n";
        }

        print_thead("Constants");
        print_tbody(mgr.etable, "ET");
        os << '\n';
        print_tbody(mgr.ntable, "NT");
        os << "\n\n";

        print_thead("Operation Cache");
        print_tbody(mgr.ct, "CT");

        return os;
    }

    virtual ~manager() noexcept(std::is_nothrow_destructible_v<edge> && std::is_nothrow_destructible_v<node>) = default;

    [[nodiscard]] auto var_count() const noexcept
    {
        return vlist.size();
    }

    [[nodiscard]] auto var_level(var_index const x) const noexcept
    {
        assert(x < var2lvl.size());

        return var2lvl[x];
    }

    [[nodiscard]] auto const_count() const noexcept
    {
        return ntable.size();
    }

    [[nodiscard]] auto node_count() const noexcept
    {
        return std::ranges::fold_left(vlist, 0uz,
                                      [](std::size_t const sum, auto const& var) { return sum + var.ntable.size(); }) +
               const_count();
    }

    [[nodiscard]] auto edge_count() const noexcept
    {
        return std::ranges::fold_left(vlist, 0uz,
                                      [](std::size_t const sum, auto const& var) { return sum + var.etable.size(); }) +
               etable.size();
    }

    auto swap(var_index const lvl_x, var_index const lvl_y)
    {
        assert(lvl_x < var_count());
        assert(lvl_y < var_count());

        gc();
        sift(lvl_x, lvl_y);  // from x to y
        sift(lvl_x < lvl_y ? lvl_y - 1 : lvl_y + 1, lvl_x);
        gc();
    }

    auto reorder()
    {
        if (var_count() < 2)
        {
            return;
        }

        gc();  // clean dead nodes once up front so exchange() only needs local 2-level cleanup

        std::vector<var_index> order(var_count());
        for (var_index x = 0; x < var_count(); ++x)
        {
            order[x] = x;
        }
        std::ranges::sort(order, [this](var_index const a, var_index const b) -> bool {
            return vlist[a].ntable.size() > vlist[b].ntable.size();
        });

        auto curr_nodes = node_count();
        auto const half = var_count() / 2;

        for (auto const x : order)
        {
            if (vlist[x].ntable.empty())
            {
                continue;
            }

            auto const start_lvl = var2lvl[x];
            std::pair<var_index, std::size_t> min{start_lvl, curr_nodes};
            auto limit = static_cast<std::size_t>(static_cast<double>(curr_nodes) * cfg.max_node_growth);
            var_index stop_lvl = start_lvl;

            if (start_lvl < half)
            {
                stop_lvl = sift_up(start_lvl, curr_nodes, min, limit);
                if (curr_nodes > limit)
                {
                    curr_nodes =
                        static_cast<std::size_t>(static_cast<std::ptrdiff_t>(curr_nodes) + sift(stop_lvl, min.first));
                    stop_lvl = min.first;
                }
                stop_lvl = sift_down(stop_lvl, curr_nodes, min, limit);
            }
            else
            {
                stop_lvl = sift_down(start_lvl, curr_nodes, min, limit);
                if (curr_nodes > limit)
                {
                    curr_nodes =
                        static_cast<std::size_t>(static_cast<std::ptrdiff_t>(curr_nodes) + sift(stop_lvl, min.first));
                    stop_lvl = min.first;
                }
                stop_lvl = sift_up(stop_lvl, curr_nodes, min, limit);
            }

            curr_nodes = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(curr_nodes) + sift(stop_lvl, min.first));
        }

        gc();  // sweep any stray lower-level dead edges and ensure ct is clean
    }

    auto gc() noexcept(std::is_nothrow_destructible_v<edge> &&
                       std::is_nothrow_destructible_v<node>)  // garbage collection
    {
        ct.clear();  // to avoid invalid results

        auto cleanup = [](auto& ut) {
            boost::unordered::erase_if(ut, [](auto const& item) {  // using an anti-drift mechanism
                return item->is_dead();
            });
        };

        for (auto const x : lvl2var)
        {  // an increased chance of deleting edges/nodes
            cleanup(vlist[x].etable);
            cleanup(vlist[x].ntable);
        }

        // constants
        cleanup(etable);
        cleanup(ntable);
    }

    // identity-oriented
    [[nodiscard]] auto config() const noexcept -> config const&
    {
        return cfg;
    }

    auto config() noexcept -> struct config&
    {
        return cfg;
    }

  protected:
    using edge = detail::edge<EWeight, NValue>;

    using edge_ptr = detail::edge_ptr<EWeight, NValue>;

    using node = detail::node<EWeight, NValue>;

    using node_ptr = detail::node_ptr<EWeight, NValue>;

    // terminals: [contradiction, tautology]
    manager(std::array<edge_ptr, 2> tmls, struct config const cfg) :
            cfg{cfg}
    {
        if (!this->cfg.heap_mem_limit)
        {
            this->cfg.heap_mem_limit = heap_mem_limit() * 9 / 10;  // 90%
        }

        consts.reserve(this->cfg.utable_size_hint);
        ct.init(this->cfg.cache_size_hint, *this->cfg.heap_mem_limit / 4);
        etable.reserve(this->cfg.utable_size_hint);
        lvl2var.reserve(this->cfg.init_var_cap);
        ntable.reserve(this->cfg.utable_size_hint);
        var2lvl.reserve(this->cfg.init_var_cap);
        vars.reserve(this->cfg.init_var_cap);
        vlist.reserve(this->cfg.init_var_cap);

        for (auto& tml : tmls)
        {
            assert(tml);

            ntable.insert(tml->v);
            consts.push_back(*etable.insert(std::move(tml)).first);
        }
    }

    manager(manager&&) noexcept(std::is_nothrow_move_constructible_v<edge> &&
                                std::is_nothrow_move_constructible_v<node>) = default;

    auto operator=(manager&&) noexcept(std::is_nothrow_move_constructible_v<edge> &&
                                       std::is_nothrow_move_constructible_v<node>) -> manager& = default;

    auto unode(var_index const x, edge_ptr hi, edge_ptr lo)  // unique node
    {
        assert(x < var_count());
        assert(hi);
        assert(lo);

        return foa(node{x, std::move(hi), std::move(lo)}, vlist[x].ntable);
    }

    auto unode(NValue c)
    {
        return foa(node{std::move(c)}, ntable);
    }

    auto uedge(EWeight w, node_ptr v)
    {
        assert(v);

        if (v->is_const())
        {
            return foa(edge{std::move(w), std::move(v)}, etable);
        }
        // v is labeled with a variable.
        auto const x = v->inner.x;
        return foa(edge{std::move(w), std::move(v)}, vlist[x].etable);
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    [[nodiscard]] auto cached(Operation const& op) const noexcept
    {
        return ct.find(op);
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    auto cache(Operation&& op)
    {
        return ct.insert(std::forward<Operation>(op));
    }

    [[nodiscard]] auto cached_bin(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b) const noexcept
        -> edge*
    {
        return static_cast<edge*>(ct.find_bin(kind, a, b));
    }

    auto cache_bin(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b, edge* const res) -> void
    {
        ct.insert_bin(kind, a, b, res);
    }

    [[nodiscard]] auto cached_tern(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b,
                                   std::uintptr_t const c) const noexcept -> edge*
    {
        return static_cast<edge*>(ct.find_tern(kind, a, b, c));
    }

    auto cache_tern(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b, std::uintptr_t const c,
                    edge* const res) -> void
    {
        ct.insert_tern(kind, a, b, c, res);
    }

    [[nodiscard]] auto cof(edge_ptr const& f, var_index const x, bool const a)
    {
        assert(f);
        assert(x < var_count());

        auto const t = vlist[x].t;

        if (f->is_const() || f->ch()->br().x != x)
        {  // variable not contained in the function
            return expanded(f, a, t);
        }
        return a ? denorm_high(f) : denorm_low(f);
    }

    [[nodiscard]] auto top_var(edge_ptr const& f, edge_ptr const& g) const noexcept
    {
        assert(f);
        assert(g);
        assert(!f->is_const() || !g->is_const());

        if (f->is_const())
        {
            return g->v->inner.x;
        }
        if (g->is_const())
        {
            return f->v->inner.x;
        }
        return var2lvl[f->v->inner.x] <= var2lvl[g->v->inner.x] ? f->v->inner.x : g->v->inner.x;
    }

    [[nodiscard]] auto lvl_ge(var_index const x, var_index const y) const noexcept
    {
        assert(x < var2lvl.size());
        assert(y < var2lvl.size());

        return var2lvl[x] >= var2lvl[y];
    }

    // ---- Methods for Overriding and/or Wrapping by DD Types ---------------------------------------------------------

    // aggregates an edge weight and a node value
    [[nodiscard]] virtual auto agg(EWeight const&, NValue const&) const -> NValue = 0;

    // adjusts a weight pair based on the DD type
    [[nodiscard]] virtual auto comb(EWeight const&, EWeight const&) const -> EWeight = 0;

    virtual auto complement(edge_ptr const&) -> edge_ptr = 0;  // computes NOT

    virtual auto conj(edge_ptr const&, edge_ptr const&) -> edge_ptr = 0;  // connects conjuncts (AND)

    [[nodiscard]] virtual auto denorm_high(edge_ptr const&) -> edge_ptr = 0;  // represents the high cofactor

    [[nodiscard]] virtual auto denorm_low(edge_ptr const&) -> edge_ptr = 0;  // represents the low cofactor

    virtual auto disj(edge_ptr const&, edge_ptr const&) -> edge_ptr = 0;  // connects disjuncts (OR)

    // finds a cofactor if a variable is not contained in the function
    [[nodiscard]] virtual auto expanded(edge_ptr const&, bool, expansion) const -> edge_ptr = 0;

    // evaluates aggregates (subtrees)
    [[nodiscard]] virtual auto merge(NValue const&, NValue const&) const -> NValue = 0;

    virtual auto mul(edge_ptr, edge_ptr) -> edge_ptr = 0;  // combines DDs multiplicatively

    // normalizes the high child of a node
    [[nodiscard]] virtual auto norm_high(edge_ptr const&, EWeight, expansion) -> edge_ptr = 0;

    // checks for graph normalization
    [[nodiscard]] virtual auto norm_is_needed(edge_ptr const&, edge_ptr const&) const -> bool = 0;

    // normalizes the low child of a node
    [[nodiscard]] virtual auto norm_low(edge_ptr const&, EWeight, expansion) -> edge_ptr = 0;

    // provides a scheme for a canonical form
    [[nodiscard]] virtual auto norm_weight(edge_ptr const&, edge_ptr const&) const -> EWeight = 0;

    virtual auto plus(edge_ptr, edge_ptr) -> edge_ptr = 0;  // combines DDs additively

    // applies the DD-dependent reduction rule
    [[nodiscard]] virtual auto reduced(edge_ptr const&, edge_ptr const&, expansion) -> edge_ptr = 0;

    // tests DD reduction except for isomorphism
    [[nodiscard]] virtual auto reducible(edge_ptr const&, edge_ptr const&, expansion) const -> bool = 0;

    [[nodiscard]] virtual auto regw() const -> EWeight = 0;  // returns the regular weight of an edge

    virtual auto apply(EWeight const& w, edge_ptr const& f) -> edge_ptr  // optimizations vary depending on the DD type
    {
        assert(f);

        if (w == regw())
        {
            return f;
        }
        return uedge(comb(w, f->w), f->v);
    }

    // create/reuse a node and an incoming edge
    virtual auto branch(var_index const x, edge_ptr&& hi, edge_ptr&& lo) -> edge_ptr
    {
        assert(x < var_count());
        assert(hi);
        assert(lo);

        auto const t = decomposition(x);

        if (reducible(hi, lo, t))
        {
            return reduced(hi, lo, t);
        }

        auto const w = norm_weight(hi, lo);

        if (norm_is_needed(hi, lo))
        {
            return uedge(w, unode(x, norm_high(std::move(hi), w, t), norm_low(std::move(lo), w, t)));
        }
        return uedge(w, unode(x, std::move(hi), std::move(lo)));
    }

    // handling bit-level DDs with edge weight inversion for nD transitions
    virtual auto change_decomposition(var_index const x, expansion const t) -> void  // at the bottom variable level
    {
        assert(x < var_count());
        assert(var2lvl[x] == var_count() - 1);
        assert(vlist[x].ntable.size() == 1);

        auto const orig_t = vlist[x].t;
        if (orig_t == t)
        {  // variable already has the desired decomposition type
            return;
        }

        gc();  // for performance reasons

        // Edge adjustments are only necessary when changing from or to nD.
        if (t == expansion::nD || orig_t == expansion::nD)
        {  // invert all edges pointing to the node at this level
            std::vector<edge_ptr> tmp;
            tmp.reserve(vlist[x].etable.size());

            for (auto it = vlist[x].etable.begin(); it != vlist[x].etable.end();)
            {
                auto const e = *it;
                it = vlist[x].etable.erase(it);

                e->w = !e->w;
                tmp.push_back(std::move(e));
            }

            vlist[x].etable.insert(tmp.begin(), tmp.end());
        }

        vlist[x].t = t;

        gc();
    }

    // NOLINTNEXTLINE(performance-unnecessary-value-param) because simplifications may change pointers
    virtual auto ite(edge_ptr f, edge_ptr g, edge_ptr h) -> edge_ptr
    {
        assert(f);
        assert(g);
        assert(h);

        return disj(conj(f, g), conj(complement(f), h));
    }

    auto var(expansion const t, std::string_view lbl)
    {
        if (var_count() > std::numeric_limits<var_index>::max())
        {
            throw std::overflow_error{"The maximum number of supported variables has been reached. "
                                      "Consider changing the variable encoding."};
        }

        auto const x = static_cast<var_index>(var_count());

        var2lvl.push_back(x);
        lvl2var.push_back(x);
        vlist.emplace_back(t, lbl.empty() ? "x"s + std::to_string(x) : lbl, cfg.utable_size_hint);

        if (t == expansion::nD)
        {  // edge needs to be complemented
            vars.push_back(uedge(!regw(), unode(x, consts[1], consts[0])));
        }
        else
        {
            vars.push_back(uedge(regw(), unode(x, consts[1], consts[0])));
        }

        assert(var2lvl.size() == var_count());
        assert(lvl2var.size() == var_count());
        assert(vars.size() == var_count());

        return vars[x];
    }

    [[nodiscard]] auto var(var_index const x) const noexcept
    {
        assert(x < vars.size());

        return vars[x];
    }

    [[nodiscard]] auto decomposition(var_index const x) const noexcept  // direct access to variables is not allowed
    {
        assert(x < var_count());

        return vlist[x].decomposition();
    }

    auto constant(EWeight w, NValue c, bool const keep_alive)
    {
        if (keep_alive)
        {
            consts.push_back(uedge(std::move(w), unode(std::move(c))));

            assert(consts.size() <= etable.size());

            return consts.back();
        }
        return uedge(std::move(w), unode(std::move(c)));
    }

    [[nodiscard]] auto constant(std::size_t const i) const noexcept
    {
        assert(i < consts.size());

        return consts[i];
    }

    template <typename TruthValue>
        requires std::same_as<TruthValue, bool>
    auto fn(edge_ptr const& f, TruthValue const a)
    {
        assert(f);
        assert(!f->is_const());

        return a ? apply(f->w, f->v->inner.hi) : apply(f->w, f->v->inner.lo);
    }

    template <typename TruthValue, typename... TruthValues>
        requires std::same_as<TruthValue, bool>
    auto fn(edge_ptr const& f, TruthValue const a, TruthValues const... as)
    {
        assert(f);
        assert(!f->is_const());

        return a ? fn(apply(f->w, f->v->inner.hi), as...) : fn(apply(f->w, f->v->inner.lo), as...);
    }

    [[nodiscard]] auto eval(edge_ptr const& f, std::vector<bool> const& as) const
    {
        assert(f);
        assert(as.size() == var_count());

        return agg(f->w, eval(f->v, as));  // assignment follows the made variable ordering
    }

    [[nodiscard]] auto size(std::vector<edge_ptr> const& fs) const
    {
        boost::unordered_flat_set<node*, hash, equal> marks;
        marks.reserve(cfg.utable_size_hint);

        for (auto const& f : fs)
        {  // (shared) number of nodes
            assert(f);

            size(f, marks);
        }

        return marks.size();  // including leaves
    }

    [[nodiscard]] auto depth(std::vector<edge_ptr> const& fs) const
    {
        assert(!fs.empty());

        std::vector<var_index> paths(fs.size());

        parallel_for(0uz, fs.size(), [&fs, &paths, this](std::size_t const i) {
            assert(fs[i]);

            // std::cout << std::this_thread::get_id() << std::endl;
            paths[i] = depth(fs[i]);
        });

        return *std::ranges::max_element(paths) - 1;  // due to the root edge
    }

    [[nodiscard]] auto path_count(edge_ptr const& f) const noexcept -> double  // as results can be very large
    {
        assert(f);

        return f->is_const() ? 1 : path_count(f->v->br().hi) + path_count(f->v->br().lo);  // DFS
    }

    auto has_const(edge_ptr const& f, NValue const& c)
    {
        assert(f);

        if (f->is_const())
        {
            return f->v->outer == c;
        }

        detail::has_const op{f, c};
        if (auto const* const entry = cached(op))
        {
            return entry->get_result();
        }

        op.set_result(has_const(f->v->inner.hi, c) || has_const(f->v->inner.lo, c));
        return cache(std::move(op))->get_result();
    }

    [[nodiscard]] auto is_essential(edge_ptr const& f, var_index const x) const noexcept -> bool
    {
        assert(f);
        assert(x < var2lvl.size());

        boost::unordered_flat_set<node*> visited;
        auto const target_lvl = var2lvl[x];
        auto rec = [&](auto const& self, edge_ptr const& e) noexcept -> bool {
            if (e->is_const() || var2lvl[e->v->inner.x] > target_lvl)
            {
                return false;
            }
            if (e->v->inner.x == x)
            {
                return true;
            }
            if (!visited.insert(e->v.get()).second)
            {
                return false;
            }
            return self(self, e->v->inner.hi) || self(self, e->v->inner.lo);
        };
        return rec(rec, f);
    }

    auto compose(edge_ptr const& f, std::vector<std::pair<var_index, edge_ptr>> const& subst) -> edge_ptr
    {
        assert(f);

        if (f->is_const() || subst.empty())
        {
            return f;
        }

        std::vector<edge_ptr> map(var_count());
        var_index max_lvl = 0;
        for (auto const& [x, g] : subst)
        {
            assert(x < var_count());
            assert(g);

            map[x] = g;
            max_lvl = std::max(max_lvl, var2lvl[x]);
        }

        auto const reg = regw();
        // Every visited node* is a descendant of the live root f, so it cannot be collected during this call.
        boost::unordered_flat_map<node*, edge_ptr> memo;
        return compose_rec(f, map, max_lvl, reg, memo);
    }

    auto compose(edge_ptr const& f, var_index const x, edge_ptr const& g) -> edge_ptr
    {
        return compose(f, std::vector<std::pair<var_index, edge_ptr>>{{x, g}});
    }

    auto restr(edge_ptr const& f, std::vector<std::pair<var_index, bool>> const& assign) -> edge_ptr
    {
        assert(f);

        if (f->is_const() || assign.empty())
        {
            return f;
        }

        std::vector<std::int8_t> vals(var_count(), -1);
        var_index max_lvl = 0;
        for (auto const& [x, a] : assign)
        {
            assert(x < var_count());

            vals[x] = a ? 1 : 0;
            max_lvl = std::max(max_lvl, var2lvl[x]);
        }

        auto const reg = regw();
        boost::unordered_flat_map<node_ptr, edge_ptr> memo;
        return restr_rec(f, vals, max_lvl, reg, memo);
    }

    auto restr(edge_ptr const& f, var_index const x, bool const a) -> edge_ptr
    {
        return restr(f, std::vector<std::pair<var_index, bool>>{{x, a}});
    }

    auto exist(edge_ptr const& f, std::vector<var_index> const& xs) -> edge_ptr
    {
        return quantify<true>(f, xs);
    }

    auto exist(edge_ptr const& f, var_index const x) -> edge_ptr
    {
        return quantify<true>(f, std::vector<var_index>{x});
    }

    auto forall(edge_ptr const& f, std::vector<var_index> const& xs) -> edge_ptr
    {
        return quantify<false>(f, xs);
    }

    auto forall(edge_ptr const& f, var_index const x) -> edge_ptr
    {
        return quantify<false>(f, std::vector<var_index>{x});
    }

    // DTL (Decomposition Type List) sifting: optimizes variable order and decomposition types
    void dtl_sift(std::vector<edge_ptr> const& fs)
    {
        auto comp_largest_layer = [this](var_index const x, var_index const y) {
            return vlist[x].ntable.size() > vlist[y].ntable.size();
        };

        gc();

        std::vector<var_index> tmp_vars(var_count());
        for (var_index x = 0; x < var_count(); ++x)
        {
            tmp_vars[x] = x;
        }
        gc();
        std::ranges::sort(tmp_vars, comp_largest_layer);
        for (var_index i = 0; i < var_count(); ++i)
        {
            dtl_sift_single_var(tmp_vars[i], fs);
        }
        gc();
    }

    auto dump_dot(std::vector<edge_ptr> const& fs, std::vector<std::string> const& outputs, std::ostream& os) const
    {
        assert(outputs.empty() ? true : outputs.size() == fs.size());

        os << "digraph DD {\n";
        os << "f [style=invis];\n";
        os << "c [style=invis];\n";

        if (var_count() == 0)
        {
            os << "f -> c [style=invis];\n";
        }
        for (auto i = 0uz; i < lvl2var.size(); ++i)  // arrange nodes per level
        {
            if (i == 0)
            {
                os << "f -> x" << lvl2var[i] << " [style=invis];\n";
            }

            os << 'x' << lvl2var[i] << R"( [shape=plaintext,fontname="times italic",label=")" << lvl2var[i] << " ["
               << to_string(vlist[lvl2var[i]].t) << "]\"];\n";

            if (i + 1 < var_count())
            {  // There will be one more iteration.
                os << 'x' << lvl2var[i] << " -> x" << lvl2var[i + 1] << " [style=invis];\n";
            }
            else
            {
                os << 'x' << lvl2var[i] << " -> c [style=invis];\n";
            }
        }

        boost::unordered_flat_set<node*, hash, equal> marks;
        marks.reserve(cfg.utable_size_hint);

        for (auto i = 0uz; i < fs.size(); ++i)
        {
            assert(fs[i]);

            auto const func = "f"s + std::to_string(i);  // to prevent overwriting identical functions

            os << func << R"( [shape=plaintext,fontname="times bold",label=")" << (outputs.empty() ? func : outputs[i])
               << "\"]\n";
            os << "{ rank=same; f; " << func << "; }\n";
            os << func << " -> v" << fs[i]->v << " [label=\" " << fs[i]->w << " \"];\n";

            dump_dot(fs[i], marks, os);
        }

        os << "}\n";
    }

  private:
    using computed_table = detail::op_cache;  // CT

    [[nodiscard]] auto is_shannon_var_above(edge_ptr const& cond, edge_ptr const& hi, edge_ptr const& lo) const noexcept
        -> bool
    {
        if (cond->is_const())
        {
            return false;
        }
        auto const y = cond->v->inner.x;
        if (vlist[y].t != expansion::S || cond->v->inner.hi != consts[1] || cond->v->inner.lo != consts[0])
        {
            return false;
        }
        auto const y_lvl = var2lvl[y];
        return (hi->is_const() || var2lvl[hi->v->inner.x] > y_lvl) &&
               (lo->is_const() || var2lvl[lo->v->inner.x] > y_lvl);
    }

    auto compose_combine_shannon(edge_ptr const& cond, edge_ptr&& hi, edge_ptr&& lo, EWeight const& reg) -> edge_ptr
    {
        if (hi == lo || cond == consts[1])
        {
            return std::move(hi);
        }
        if (cond == consts[0])
        {
            return std::move(lo);
        }
        if (is_shannon_var_above(cond, hi, lo))
        {
            auto const y = cond->v->inner.x;
            if (cond->w == reg)
            {
                return branch(y, std::move(hi), std::move(lo));
            }
            if constexpr (std::is_same_v<EWeight, bool>)
            {
                return branch(y, std::move(lo), std::move(hi));
            }
        }
        if constexpr (std::is_same_v<EWeight, bool> && std::is_same_v<NValue, bool>)
        {
            return ite(cond, std::move(hi), std::move(lo));
        }
        else
        {
            return plus(mul(std::move(hi), cond), mul(std::move(lo), complement(cond)));
        }
    }

    auto compose_step(var_index const x, edge_ptr const& cond, edge_ptr&& hi, edge_ptr&& lo, EWeight const& reg)
        -> edge_ptr
    {
        switch (vlist[x].t)
        {
            case expansion::S: return compose_combine_shannon(cond, std::move(hi), std::move(lo), reg);
            case expansion::pD: return plus(mul(std::move(hi), cond), std::move(lo));
            case expansion::nD: return plus(mul(std::move(hi), complement(cond)), std::move(lo));
            default: assert(false); std::unreachable();
        }
    }

    auto compose_rec(edge_ptr const& e, std::vector<edge_ptr> const& map, var_index const max_lvl, EWeight const& reg,
                     boost::unordered_flat_map<node*, edge_ptr>& memo) -> edge_ptr
    {
        if (e->is_const() || var2lvl[e->v->inner.x] > max_lvl)
        {
            return e;
        }
        if (auto const it = memo.find(e->v.get()); it != memo.end())
        {
            return e->w == reg ? it->second : apply(e->w, it->second);
        }

        auto const x = e->v->inner.x;
        auto const& cond = map[x] ? map[x] : vars[x];
        edge_ptr res;
        if (vlist[x].t == expansion::S && cond == consts[1])
        {
            res = compose_rec(e->v->inner.hi, map, max_lvl, reg, memo);
        }
        else if (vlist[x].t == expansion::S && cond == consts[0])
        {
            res = compose_rec(e->v->inner.lo, map, max_lvl, reg, memo);
        }
        else
        {
            auto hi = compose_rec(e->v->inner.hi, map, max_lvl, reg, memo);
            auto lo = compose_rec(e->v->inner.lo, map, max_lvl, reg, memo);
            res = compose_step(x, cond, std::move(hi), std::move(lo), reg);
        }

        memo.emplace(e->v.get(), res);
        return e->w == reg ? res : apply(e->w, res);
    }

    auto restr_assigned_child(var_index const x, bool const a, node const& v) -> edge_ptr
    {
        switch (vlist[x].t)
        {
            case expansion::S: return a ? v.inner.hi : v.inner.lo;
            case expansion::pD: return a ? plus(v.inner.hi, v.inner.lo) : v.inner.lo;
            case expansion::nD: return a ? v.inner.lo : plus(v.inner.hi, v.inner.lo);
            default: assert(false); std::unreachable();
        }
    }

    auto restr_rec(edge_ptr const& e, std::vector<std::int8_t> const& vals, var_index const max_lvl, EWeight const& reg,
                   boost::unordered_flat_map<node_ptr, edge_ptr>& memo) -> edge_ptr
    {
        if (e->is_const() || var2lvl[e->v->inner.x] > max_lvl)
        {
            return e;
        }
        if (auto const it = memo.find(e->v); it != memo.end())
        {
            return e->w == reg ? it->second : apply(e->w, it->second);
        }

        auto const x = e->v->inner.x;
        edge_ptr res;
        if (vals[x] != -1)
        {
            res = restr_rec(restr_assigned_child(x, vals[x] != 0, *e->v), vals, max_lvl, reg, memo);
        }
        else
        {
            res = branch(x, restr_rec(e->v->inner.hi, vals, max_lvl, reg, memo),
                         restr_rec(e->v->inner.lo, vals, max_lvl, reg, memo));
        }

        memo.emplace(e->v, res);
        return e->w == reg ? res : apply(e->w, res);
    }

    [[nodiscard]] auto all_shannon_vars() const noexcept -> bool
    {
        return std::ranges::all_of(vlist, [](auto const& v) -> bool { return v.t == expansion::S; });
    }

    auto quantify_cofactors(edge_ptr const& e, EWeight const& reg) -> std::pair<edge_ptr, edge_ptr>
    {
        auto const x = e->v->inner.x;
        auto const apply_if = [&](edge_ptr child) -> edge_ptr {
            return e->w == reg ? std::move(child) : apply(e->w, child);
        };
        switch (vlist[x].t)
        {
            case expansion::S: return {apply_if(e->v->inner.hi), apply_if(e->v->inner.lo)};
            case expansion::pD: return {apply_if(plus(e->v->inner.hi, e->v->inner.lo)), apply_if(e->v->inner.lo)};
            case expansion::nD: return {apply_if(e->v->inner.lo), apply_if(plus(e->v->inner.hi, e->v->inner.lo))};
            default: assert(false); std::unreachable();
        }
    }

    template <bool IsExist>
    auto quantify_shannon_rec(edge_ptr const& e, bool const neg, std::vector<bool> const& in_set,
                              var_index const max_lvl, boost::unordered_flat_map<std::uintptr_t, edge_ptr>& memo)
        -> edge_ptr
    {
        if (e->is_const() || var2lvl[e->v->inner.x] > max_lvl)
        {
            return neg ? complement(e) : e;
        }

        bool const eff_neg = (e->w != neg);
        auto const key = std::bit_cast<std::uintptr_t>(e->v.get()) | static_cast<std::uintptr_t>(eff_neg);
        if (auto const it = memo.find(key); it != memo.end())
        {
            return it->second;
        }

        auto const x = e->v->inner.x;
        edge_ptr res;
        if (in_set[x])
        {
            auto r_hi = quantify_shannon_rec<IsExist>(e->v->inner.hi, eff_neg, in_set, max_lvl, memo);
            if constexpr (IsExist)
            {
                res = (r_hi == consts[1])
                          ? std::move(r_hi)
                          : disj(r_hi, quantify_shannon_rec<IsExist>(e->v->inner.lo, eff_neg, in_set, max_lvl, memo));
            }
            else
            {
                res = (r_hi == consts[0])
                          ? std::move(r_hi)
                          : conj(r_hi, quantify_shannon_rec<IsExist>(e->v->inner.lo, eff_neg, in_set, max_lvl, memo));
            }
        }
        else
        {
            auto r_hi = quantify_shannon_rec<IsExist>(e->v->inner.hi, eff_neg, in_set, max_lvl, memo);
            auto r_lo = quantify_shannon_rec<IsExist>(e->v->inner.lo, eff_neg, in_set, max_lvl, memo);
            res = branch(x, std::move(r_hi), std::move(r_lo));
        }

        memo.emplace(key, res);
        return res;
    }

    template <bool IsExist>
    auto quantify_general_rec(edge_ptr const& e, std::vector<bool> const& in_set, var_index const max_lvl,
                              EWeight const& reg, boost::unordered_flat_map<edge_ptr, edge_ptr>& memo) -> edge_ptr
    {
        if (e->is_const() || var2lvl[e->v->inner.x] > max_lvl)
        {
            return e;
        }
        if (auto const it = memo.find(e); it != memo.end())
        {
            return it->second;
        }

        auto const x = e->v->inner.x;
        auto [f1, f0] = quantify_cofactors(e, reg);
        edge_ptr res;
        if (in_set[x])
        {
            auto r1 = quantify_general_rec<IsExist>(f1, in_set, max_lvl, reg, memo);
            if constexpr (IsExist)
            {
                res = (r1 == consts[1]) ? std::move(r1)
                                        : disj(r1, quantify_general_rec<IsExist>(f0, in_set, max_lvl, reg, memo));
            }
            else
            {
                res = (r1 == consts[0]) ? std::move(r1)
                                        : conj(r1, quantify_general_rec<IsExist>(f0, in_set, max_lvl, reg, memo));
            }
        }
        else
        {
            auto r1 = quantify_general_rec<IsExist>(f1, in_set, max_lvl, reg, memo);
            auto r0 = quantify_general_rec<IsExist>(f0, in_set, max_lvl, reg, memo);
            res = (vlist[x].t == expansion::S) ? branch(x, std::move(r1), std::move(r0))
                                               : ite(vars[x], std::move(r1), std::move(r0));
        }

        memo.emplace(e, res);
        return res;
    }

    template <bool IsExist>
    auto quantify(edge_ptr const& f, std::vector<var_index> const& xs) -> edge_ptr
    {
        assert(f);

        if (f->is_const() || xs.empty())
        {
            return f;
        }

        std::vector<bool> in_set(var_count(), false);
        var_index max_lvl = 0;
        for (auto const x : xs)
        {
            assert(x < var_count());

            in_set[x] = true;
            max_lvl = std::max(max_lvl, var2lvl[x]);
        }

        if constexpr (std::is_same_v<EWeight, bool>)
        {
            if (all_shannon_vars())
            {
                // Bit 0 of node* is always 0 (alignof(node) >= 8), so pack (node*, eff_neg) into 8 bytes.
                // Every visited node* is a descendant of the live root f and cannot be collected during this call.
                boost::unordered_flat_map<std::uintptr_t, edge_ptr> memo;
                return quantify_shannon_rec<IsExist>(f, false, in_set, max_lvl, memo);
            }
        }

        // General path for Davio decompositions or non-boolean edge weights.
        boost::unordered_flat_map<edge_ptr, edge_ptr> memo;
        return quantify_general_rec<IsExist>(f, in_set, max_lvl, regw(), memo);
    }

    struct dtl_sift_result
    {
        var_index x;

        var_index pos;

        std::size_t size;

        expansion exp;
    };

    [[nodiscard]] auto depth(edge_ptr const& f) const noexcept -> var_index
    {
        return f->is_const() ? 1 : std::max(depth(f->v->inner.hi), depth(f->v->inner.lo)) + 1;
    }

    auto dtl_find_smallest_level(dtl_sift_result const& curr_best, expansion const exp, std::vector<edge_ptr> const& fs)
    {
        auto res = curr_best;
        auto const x = curr_best.x;
        sift(var2lvl[x], static_cast<var_index>(var_count() - 1));  // move to the bottom
        change_decomposition(x, exp);
        auto const exceeding_size = static_cast<double>(dtl_get_size(fs)) * cfg.max_node_growth;
        for (auto i = var2lvl[x]; i > 0; --i)
        {
            sift(i, i - 1);
            gc();
            auto const current_size = dtl_get_size(fs);
            if (static_cast<double>(current_size) > exceeding_size)
            {
                break;
            }
            if (current_size < res.size)
            {
                res.size = current_size;
                res.pos = var2lvl[x];
                res.exp = vlist[x].t;
            }
        }
        return res;
    }

    [[nodiscard]] auto dtl_get_size(std::vector<edge_ptr> const& fs) const
    {
        if (fs.empty())
        {
            return node_count();
        }
        return size(fs);
    }

    auto dtl_sift_single_var(var_index const x, std::vector<edge_ptr> const& fs)
    {
        dtl_sift_result res{.x = x, .pos = var2lvl[x], .size = dtl_get_size(fs), .exp = vlist[x].t};

        // find smallest level for Shannon
        res = dtl_find_smallest_level(res, expansion::S, fs);

        // find smallest level for positive Davio
        res = dtl_find_smallest_level(res, expansion::pD, fs);

        // find smallest level for negative Davio
        res = dtl_find_smallest_level(res, expansion::nD, fs);

        // move variable to smallest level with smallest expansion type
        sift(var2lvl[x], static_cast<var_index>(var_count() - 1));
        change_decomposition(x, res.exp);
        sift(var2lvl[x], res.pos);

        return res;
    }

    auto dump_dot(edge_ptr const& f, boost::unordered_flat_set<node*, hash, equal>& marks, std::ostream& os) const
    {
        if (!marks.insert(f->v.get()).second)
        {
            return;
        }

        if (f->is_const())
        {
            os << 'v' << f->v << " [shape=box,style=filled,color=chocolate,fontcolor=white,label=\"" << f->v->outer
               << "\"];\n";
            os << "{ rank=same; c; v" << f->v << "; }\n";

            return;
        }

        os << 'v' << f->v << " [shape=" << (vlist[f->v->inner.x].t == expansion::S ? "circle" : "octagon,regular=true")
           << ",style=filled,color=black,fontcolor=white,label=\"" << vlist[f->v->inner.x].lbl << "\"];\n";
        os << "{ rank=same; x" << f->v->inner.x << "; v" << f->v << "; }\n";
        os << 'v' << f->v << " -> v" << f->v->inner.hi->v << " [color=blue,dir=none,label=\" " << f->v->inner.hi->w
           << " \"];\n";
        os << 'v' << f->v << " -> v" << f->v->inner.lo->v << " [style=dashed,color=red,dir=none,label=\" "
           << f->v->inner.lo->w << " \"];\n";

        dump_dot(f->v->inner.hi, marks, os);
        dump_dot(f->v->inner.lo, marks, os);
    }

    [[nodiscard]] auto eval(node_ptr const& v, std::vector<bool> const& as) const -> NValue
    {
        if (v->is_const())
        {
            return v->outer;
        }

        NValue res;
        auto const& br = v->inner;
        switch (vlist[br.x].t)
        {
            case expansion::S:
            {
                res = as[br.x] ? eval(br.hi, as) : eval(br.lo, as);
                break;
            }
            case expansion::pD: res = as[br.x] ? merge(eval(br.hi, as), eval(br.lo, as)) : eval(br.lo, as); break;
            case expansion::nD: res = as[br.x] ? eval(br.lo, as) : merge(eval(br.hi, as), eval(br.lo, as)); break;
            default: assert(false); std::unreachable();
        }
        return res;
    }

    auto exchange(var_index const lvl) -> std::ptrdiff_t  // NOLINT(readability-function-cognitive-complexity)
    {
        if (lvl == var_count() - 1)
        {  // level below contains only constants
            return 0;
        }

        auto const x = lvl2var[lvl];
        auto const y = lvl2var[lvl + 1];

        auto swap_is_needed = [y](edge_ptr const& hi, edge_ptr const& lo) {
            auto const hi_has_y = !hi->is_const() && hi->v->inner.x == y;
            auto const lo_has_y = !lo->is_const() && lo->v->inner.x == y;
            return hi_has_y || lo_has_y;
        };

        auto const before_nodes = vlist[x].ntable.size() + vlist[y].ntable.size();

        std::vector<node_ptr> to_swap;
        for (auto const& v : vlist[x].ntable)
        {
            if (swap_is_needed(v->inner.hi, v->inner.lo))
            {
                to_swap.push_back(v);
            }
        }

        if (to_swap.empty())
        {
            std::swap(lvl2var[lvl], lvl2var[lvl + 1]);
            std::swap(var2lvl[x], var2lvl[y]);
            return 0;
        }

        in_exchange = true;

        for (auto const& v : to_swap)
        {
            vlist[x].ntable.erase(v);
        }

        boost::unordered_flat_map<node*, node_ptr> redirects;
        for (auto& v : to_swap)
        {
            auto& br = v->inner;
            auto hi = branch(x, cof(br.hi, y, true), cof(br.lo, y, true));
            br.lo = branch(x, cof(br.hi, y, false), cof(br.lo, y, false));
            br.hi = std::move(hi);
            br.x = y;

            auto const [it, inserted] = vlist[y].ntable.insert(v);
            if (!inserted)
            {  // insertion failed (edge case) => same node already exists
                redirects.emplace(v.get(), *it);
            }
        }
        to_swap.clear();

        if (!redirects.empty())
        {
            boost::unordered_flat_set<edge_ptr, hash, equal> tmp;
            for (auto edge_it = vlist[x].etable.begin(); edge_it != vlist[x].etable.end();)
            {
                if ((*edge_it)->is_dead())
                {
                    edge_it = vlist[x].etable.erase(edge_it);
                    continue;
                }
                if (auto const rit = redirects.find((*edge_it)->v.get()); rit != redirects.end())
                {  // redirect incoming edge of duplicated node to original node
                    auto e = *edge_it;
                    edge_it = vlist[x].etable.erase(edge_it);
                    e->v = rit->second;
                    tmp.insert(std::move(e));
                }
                else
                {
                    ++edge_it;
                }
            }
            vlist[x].etable.merge(tmp);
        }

        for (auto it = vlist[x].etable.begin(); it != vlist[x].etable.end();)
        {  // reassign edges pointing to swapped nodes (and drop dead x-edges)
            if ((*it)->is_dead())
            {
                it = vlist[x].etable.erase(it);
            }
            else if ((*it)->v->inner.x == y)
            {
                vlist[y].etable.insert(*it);
                it = vlist[x].etable.erase(it);
            }
            else
            {
                ++it;
            }
        }

        std::swap(lvl2var[lvl], lvl2var[lvl + 1]);
        std::swap(var2lvl[x], var2lvl[y]);

        // Local 2-level cleanup (top-down: y is now at lvl, x is now at lvl + 1).
        auto cleanup = [](auto& ut) -> void {
            boost::unordered::erase_if(ut, [](auto const& item) -> bool { return item->is_dead(); });
        };
        cleanup(vlist[y].etable);
        cleanup(vlist[y].ntable);
        cleanup(vlist[x].etable);
        cleanup(vlist[x].ntable);

        in_exchange = false;

        auto const after_nodes = vlist[x].ntable.size() + vlist[y].ntable.size();
        return static_cast<std::ptrdiff_t>(after_nodes) - static_cast<std::ptrdiff_t>(before_nodes);
    }

    template <class T>
    auto foa(T&& obj, unique_table<T>& ut)
    {  // find or add node/edge
        auto const& search = ut.find(&obj);
        if (search == ut.end())
        {
            if (!in_exchange && ut.size() == ut.max_load() && heap_usage() > cfg.heap_mem_limit)
            {  // try GC to avoid expensive rehashing
                gc();
                if (ut.size() * 5 > ut.max_load() * 4)
                {  // avoid GC thrashing when this UT is mostly live
                    ut.rehash(ut.bucket_count() * 2);
                }
            }
            return *ut.insert(boost::intrusive_ptr<T>{new T{std::forward<T>(obj)}}).first;
        }
        return *search;
    }

    [[nodiscard]] auto heap_usage() const noexcept  // estimation
    {
        auto bytes = 0uz;

        // all current variables and constants
        for (auto const& var : vlist)
        {
            bytes += var.etable.size() * sizeof(edge);
            bytes += var.etable.bucket_count() * sizeof(edge_ptr);
            bytes += var.ntable.size() * sizeof(node);
            bytes += var.ntable.bucket_count() * sizeof(node_ptr);
        }
        bytes += etable.size() * sizeof(edge);
        bytes += etable.bucket_count() * sizeof(edge_ptr);
        bytes += const_count() * sizeof(node);
        bytes += ntable.bucket_count() * sizeof(node_ptr);

        assert(var2lvl.capacity() == vars.capacity());
        assert(lvl2var.capacity() == vars.capacity());

        // variables and constants that are kept alive
        bytes += vars.capacity() * sizeof(edge_ptr) + vars.capacity() * sizeof(var_index) * 2;
        bytes += consts.capacity() * sizeof(edge_ptr);

        // cached operations
        bytes += ct.size() * sizeof(computed_table::slot);

        return bytes;
    }

    auto sift(var_index const lvl_x, var_index const lvl_y) -> std::ptrdiff_t
    {
        if (lvl_x == lvl_y)
        {
            return 0;
        }

        std::ptrdiff_t delta = 0;
        if (lvl_x < lvl_y)
        {
            for (auto const lvl : std::views::iota(lvl_x, lvl_y))  // [lvl_x, lvl_y)
            {
                delta += exchange(lvl);
            }
        }
        else
        {
            for (auto const lvl : std::views::iota(lvl_y, lvl_x) | std::views::reverse)
            {
                delta += exchange(lvl);
            }
        }
        return delta;
    }

    auto sift_down(var_index lvl, std::size_t& curr_nodes, std::pair<var_index, std::size_t>& min, std::size_t& limit)
    {
        while (lvl + 1 < var_count() && curr_nodes <= limit)
        {
            curr_nodes = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(curr_nodes) + exchange(lvl++));

            if (curr_nodes < min.second)
            {
                min = {lvl, curr_nodes};
                limit =
                    std::min(limit, static_cast<std::size_t>(static_cast<double>(curr_nodes) * cfg.max_node_growth));
            }
        }

        return lvl;
    }

    auto sift_up(var_index lvl, std::size_t& curr_nodes, std::pair<var_index, std::size_t>& min, std::size_t& limit)
    {
        while (lvl > 0 && curr_nodes <= limit)
        {
            --lvl;
            curr_nodes = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(curr_nodes) + exchange(lvl));

            if (curr_nodes < min.second)
            {
                min = {lvl, curr_nodes};
                limit =
                    std::min(limit, static_cast<std::size_t>(static_cast<double>(curr_nodes) * cfg.max_node_growth));
            }
        }

        return lvl;
    }

    auto size(edge_ptr const& f, boost::unordered_flat_set<node*, hash, equal>& marks) const
    {
        if (!marks.insert(f->v.get()).second)
        {  // node already visited
            return;
        }

        if (!f->is_const())
        {  // DD traversal
            size(f->v->inner.hi, marks);
            size(f->v->inner.lo, marks);
        }
    }

    struct config cfg;  // configuration settings such as hash table sizes

    std::vector<edge_ptr> consts;  // DD constants that are never cleared

    computed_table ct;  // to cache already computed results of operations

    unique_table<edge> etable;  // edges pointing to constants

    std::vector<var_index> lvl2var;  // for efficient GC

    unique_table<node> ntable;  // constants

    std::vector<var_index> var2lvl;  // for reasons of reordering

    std::vector<edge_ptr> vars;  // DD variables that are never cleared

    std::vector<variable<EWeight, NValue>> vlist;  // variable list

    bool in_exchange{false};
};

}  // namespace freddy::detail
