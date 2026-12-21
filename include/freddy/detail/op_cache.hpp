#ifndef FREDDY_DETAIL_OP_CACHE_HPP
#define FREDDY_DETAIL_OP_CACHE_HPP

#include "freddy/detail/common.hpp"
#include "freddy/detail/operation.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace freddy::detail
{

// Cache-line-aligned, direct-mapped flat operation cache with O(1) generation-counter clear
// and bounded adaptive growth. Replaces boost::unordered_flat_set<std::unique_ptr<operation>>
// to eliminate per-entry heap allocation and O(N) ct.clear() during GC.
class op_cache final
{
  public:
    static constexpr std::size_t INLINE_CAPACITY = 56uz;
    static constexpr std::size_t INLINE_ALIGN = 8uz;
    static constexpr std::size_t MIN_SLOTS = 131'072uz;         // 8 MiB
    static constexpr std::size_t HARD_MAX_SLOTS = 4'194'304uz;  // 256 MiB
    static constexpr std::uint64_t POD_FLAG = 1ull << 31u;

    struct pod_entry
    {
        std::uintptr_t a;
        std::uintptr_t b;
        std::uintptr_t c;
        void* res;
        op_kind kind;
    };

    static_assert(sizeof(pod_entry) <= INLINE_CAPACITY && alignof(pod_entry) <= INLINE_ALIGN);
    static_assert(std::is_trivially_copyable_v<pod_entry> && std::is_trivially_destructible_v<pod_entry>);

    struct alignas(64) slot
    {
        // High 32 bits: generation (0 = empty). Bit 31: 1 = POD pod_entry, 0 = polymorphic operation.
        // Low 31 bits: upper 31 bits of operation hash.
        std::uint64_t tag{0};
        alignas(INLINE_ALIGN) std::array<std::byte, INLINE_CAPACITY> storage{};
    };

    static_assert(sizeof(slot) == 64, "op_cache::slot must fit in a single 64-byte cache line");

#ifdef BOOST_UNORDERED_ENABLE_STATS
    struct sequence_stats
    {
        double average{0.0};
    };

    struct insertion_stats
    {
        std::size_t count{0};
        sequence_stats probe_length;
    };

    struct lookup_stats
    {
        std::size_t count{0};
        sequence_stats probe_length;
        sequence_stats num_comparisons;
    };

    struct stats_type
    {
        insertion_stats insertion;
        lookup_stats successful_lookup;
        lookup_stats unsuccessful_lookup;
    };
#endif

    op_cache() noexcept = default;

    op_cache(op_cache const&) = delete;
    auto operator=(op_cache const&) -> op_cache& = delete;

    op_cache(op_cache&& other) noexcept :
            slots{std::move(other.slots)},
            mask{std::exchange(other.mask, 0)},
            max_slots{other.max_slots},
            gen{other.gen},
            entries{std::exchange(other.entries, 0)},
            overwrites{std::exchange(other.overwrites, 0)},
            has_nontrivial{std::exchange(other.has_nontrivial, false)}
    {}

    auto operator=(op_cache&& other) noexcept -> op_cache&
    {
        if (this != &other)
        {
            destroy_nontrivial();
            slots = std::move(other.slots);
            mask = std::exchange(other.mask, 0);
            max_slots = other.max_slots;
            gen = other.gen;
            entries = std::exchange(other.entries, 0);
            overwrites = std::exchange(other.overwrites, 0);
            has_nontrivial = std::exchange(other.has_nontrivial, false);
        }
        return *this;
    }

    ~op_cache() noexcept
    {
        destroy_nontrivial();
    }

    auto init(std::size_t const size_hint, std::size_t const max_bytes) -> void
    {
        destroy_nontrivial();
        auto const init_n = std::bit_ceil(std::max(size_hint, MIN_SLOTS));
        auto const budget_n = max_bytes >= sizeof(slot) ? (max_bytes / sizeof(slot)) : MIN_SLOTS;
        auto const clamped_budget = std::clamp(budget_n, init_n, HARD_MAX_SLOTS);
        // Floor to power of two so we never exceed budget_n (unless init_n > budget_n).
        max_slots = std::max(init_n, std::bit_floor(clamped_budget));

        slots.assign(init_n, slot{});
        mask = init_n - 1;
        gen = 1;
        entries = 0;
        overwrites = 0;
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    [[nodiscard]] auto find(Operation const& op) const noexcept -> Operation const*
    {
        static_assert(sizeof(Operation) <= INLINE_CAPACITY && alignof(Operation) <= INLINE_ALIGN);
        if (slots.empty())
        {
#ifdef BOOST_UNORDERED_ENABLE_STATS
            ++stat_misses;
#endif
            return nullptr;
        }
        auto const h = op();
        auto const& s = slots[h & mask];
        if (s.tag == make_tag(gen, h))
        {
            auto const* const existing = as<operation>(s);
            if (*existing == op)
            {
#ifdef BOOST_UNORDERED_ENABLE_STATS
                ++stat_hits;
#endif
                return static_cast<Operation const*>(existing);
            }
#ifdef BOOST_UNORDERED_ENABLE_STATS
            ++stat_miss_comps;
#endif
        }
#ifdef BOOST_UNORDERED_ENABLE_STATS
        ++stat_misses;
#endif
        return nullptr;
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    auto insert(Operation&& op) -> Operation const*
    {
        using decayed = std::decay_t<Operation>;
        static_assert(sizeof(decayed) <= INLINE_CAPACITY && alignof(decayed) <= INLINE_ALIGN);
        ensure_ready();
        auto const h = op();
        auto& s = prepare_slot(h);
        if constexpr (!std::is_trivially_destructible_v<decayed>)
        {
            has_nontrivial = true;
        }
        auto* const placed = std::construct_at(as_mut<decayed>(s), std::forward<Operation>(op));
        s.tag = make_tag(gen, h);
#ifdef BOOST_UNORDERED_ENABLE_STATS
        ++stat_inserts;
#endif
        return placed;
    }

    [[nodiscard]] auto find_bin(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b) const noexcept
        -> void*
    {
        return find_pod(bin_hash(kind, a, b), kind, a, b, 0);
    }

    auto insert_bin(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b, void* const res) -> void
    {
        insert_pod(bin_hash(kind, a, b), pod_entry{.a = a, .b = b, .c = 0, .res = res, .kind = kind});
    }

    [[nodiscard]] auto find_tern(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b,
                                 std::uintptr_t const c) const noexcept -> void*
    {
        return find_pod(tern_hash(kind, a, b, c), kind, a, b, c);
    }

    auto insert_tern(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b, std::uintptr_t const c,
                     void* const res) -> void
    {
        insert_pod(tern_hash(kind, a, b, c), pod_entry{.a = a, .b = b, .c = c, .res = res, .kind = kind});
    }

    auto clear() noexcept -> void
    {
        if (has_nontrivial)
        {
            destroy_nontrivial();
        }
        entries = 0;
        overwrites = 0;
        if (!slots.empty())
        {
            advance_gen();
        }
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t
    {
        return entries;
    }
    [[nodiscard]] auto max_load() const noexcept -> std::size_t
    {
        return slots.size();
    }
    [[nodiscard]] auto bucket_count() const noexcept -> std::size_t
    {
        return slots.size();
    }
    [[nodiscard]] auto memory_bytes() const noexcept -> std::size_t
    {
        return slots.capacity() * sizeof(slot);
    }

#ifdef BOOST_UNORDERED_ENABLE_STATS
    [[nodiscard]] auto get_stats() const noexcept -> stats_type
    {
        stats_type out;
        out.insertion.count = stat_inserts;
        out.insertion.probe_length.average = stat_inserts != 0 ? 1.0 : 0.0;
        out.successful_lookup.count = stat_hits;
        out.successful_lookup.probe_length.average = stat_hits != 0 ? 1.0 : 0.0;
        out.successful_lookup.num_comparisons.average = stat_hits != 0 ? 1.0 : 0.0;
        out.unsuccessful_lookup.count = stat_misses;
        out.unsuccessful_lookup.probe_length.average = stat_misses != 0 ? 1.0 : 0.0;
        out.unsuccessful_lookup.num_comparisons.average =
            stat_misses != 0 ? (static_cast<double>(stat_miss_comps) / static_cast<double>(stat_misses)) : 0.0;
        return out;
    }
#endif

  private:
    template <class T>
    static auto as(slot const& s) noexcept -> T const*
    {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return std::launder(reinterpret_cast<T const*>(s.storage.data()));
    }

    template <class T>
    static auto as_mut(slot& s) noexcept -> T*
    {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        return std::launder(reinterpret_cast<T*>(s.storage.data()));
    }

    auto ensure_ready() -> void
    {
        if (slots.empty())
        {
            init(MIN_SLOTS, HARD_MAX_SLOTS * sizeof(slot));
        }
        if (overwrites > slots.size() && slots.size() < max_slots)
        {
            grow();
        }
    }

    auto prepare_slot(std::size_t const h) noexcept -> slot&
    {
        auto& s = slots[h & mask];
        bool const was_live = (s.tag >> 32u) == gen;
        if (was_live)
        {
            if (has_nontrivial && (s.tag & POD_FLAG) == 0)
            {
                as_mut<operation>(s)->~operation();
            }
            ++overwrites;
        }
        else
        {
            ++entries;
        }
        return s;
    }

    [[nodiscard]] auto find_pod(std::size_t const h, op_kind const kind, std::uintptr_t const a, std::uintptr_t const b,
                                std::uintptr_t const c) const noexcept -> void*
    {
        if (slots.empty())
        {
#ifdef BOOST_UNORDERED_ENABLE_STATS
            ++stat_misses;
#endif
            return nullptr;
        }
        auto const& s = slots[h & mask];
        if (s.tag == make_pod_tag(gen, h))
        {
            auto const* const e = as<pod_entry>(s);
            if (e->kind == kind && e->a == a && e->b == b && e->c == c)
            {
#ifdef BOOST_UNORDERED_ENABLE_STATS
                ++stat_hits;
#endif
                return e->res;
            }
#ifdef BOOST_UNORDERED_ENABLE_STATS
            ++stat_miss_comps;
#endif
        }
#ifdef BOOST_UNORDERED_ENABLE_STATS
        ++stat_misses;
#endif
        return nullptr;
    }

    auto insert_pod(std::size_t const h, pod_entry const& entry) -> void
    {
        ensure_ready();
        auto& s = prepare_slot(h);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        std::construct_at(reinterpret_cast<pod_entry*>(s.storage.data()), entry);
        s.tag = make_pod_tag(gen, h);
#ifdef BOOST_UNORDERED_ENABLE_STATS
        ++stat_inserts;
#endif
    }

    static constexpr auto bin_hash(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b) noexcept
        -> std::size_t
    {
        return mix_hash(static_cast<std::size_t>(kind) * 2654435761uz + a * P1 + b * P2);
    }

    static constexpr auto tern_hash(op_kind const kind, std::uintptr_t const a, std::uintptr_t const b,
                                    std::uintptr_t const c) noexcept -> std::size_t
    {
        return mix_hash(static_cast<std::size_t>(kind) * 2654435761uz + a * P1 + b * P2 + c * P3);
    }

    static constexpr auto make_tag(std::uint32_t const cur_gen, std::size_t const h) noexcept -> std::uint64_t
    {
        return (static_cast<std::uint64_t>(cur_gen) << 32u) | static_cast<std::uint32_t>(h >> 33u);
    }

    static constexpr auto make_pod_tag(std::uint32_t const cur_gen, std::size_t const h) noexcept -> std::uint64_t
    {
        return (static_cast<std::uint64_t>(cur_gen) << 32u) | POD_FLAG | static_cast<std::uint32_t>(h >> 33u);
    }

    auto destroy_nontrivial() noexcept -> void
    {
        if (!has_nontrivial)
        {
            return;
        }
        for (auto& s : slots)
        {
            if ((s.tag >> 32u) == gen && (s.tag & POD_FLAG) == 0)
            {
                as_mut<operation>(s)->~operation();
                s.tag = 0;
            }
        }
        has_nontrivial = false;
    }

    auto advance_gen() noexcept -> void
    {
        if (++gen == 0)
        {
            for (auto& s : slots)
            {
                s.tag = 0;
            }
            gen = 1;
        }
    }

    auto grow() -> void
    {
        destroy_nontrivial();
        auto const new_size = slots.size() * 2;
        slots.resize(new_size);  // new slots default-initialized with tag = 0
        mask = new_size - 1;
        entries = 0;
        overwrites = 0;
        advance_gen();
    }

    std::vector<slot> slots;
    std::size_t mask{0};
    std::size_t max_slots{MIN_SLOTS};
    std::uint32_t gen{1};
    std::size_t entries{0};
    std::size_t overwrites{0};
    bool has_nontrivial{false};
#ifdef BOOST_UNORDERED_ENABLE_STATS
    mutable std::size_t stat_inserts{0};
    mutable std::size_t stat_hits{0};
    mutable std::size_t stat_misses{0};
    mutable std::size_t stat_miss_comps{0};
#endif
};

}  // namespace freddy::detail

#endif  // FREDDY_DETAIL_OP_CACHE_HPP
