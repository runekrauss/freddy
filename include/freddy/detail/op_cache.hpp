#pragma once

#include "freddy/detail/operation.hpp"

#include <algorithm>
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
    static constexpr std::size_t inline_capacity = 56uz;
    static constexpr std::size_t inline_align = 8uz;
    static constexpr std::size_t min_slots = 131'072uz;         // 8 MiB
    static constexpr std::size_t hard_max_slots = 4'194'304uz;  // 256 MiB

    struct alignas(64) slot
    {
        // High 32 bits: generation (0 = empty). Low 32 bits: upper 32 bits of operation hash.
        std::uint64_t tag{0};
        alignas(inline_align) std::byte storage[inline_capacity];

        [[nodiscard]] auto as_op() const noexcept -> operation const*
        {
            return std::launder(reinterpret_cast<operation const*>(storage));
        }

        [[nodiscard]] auto as_op_mut() noexcept -> operation*
        {
            return std::launder(reinterpret_cast<operation*>(storage));
        }
    };

    static_assert(sizeof(slot) == 64, "op_cache::slot must fit in a single 64-byte cache line");

    op_cache() noexcept = default;

    op_cache(op_cache const&) = delete;
    auto operator=(op_cache const&) -> op_cache& = delete;

    op_cache(op_cache&& other) noexcept :
            slots_{std::move(other.slots_)},
            mask_{other.mask_},
            max_slots_{other.max_slots_},
            gen_{other.gen_},
            entries_{other.entries_},
            overwrites_{other.overwrites_},
            has_nontrivial_{other.has_nontrivial_},
            overflow_{std::move(other.overflow_)}
    {
        other.mask_ = 0;
        other.entries_ = 0;
        other.overwrites_ = 0;
        other.has_nontrivial_ = false;
    }

    auto operator=(op_cache&& other) noexcept -> op_cache&
    {
        if (this != &other)
        {
            destroy_nontrivial();
            slots_ = std::move(other.slots_);
            mask_ = other.mask_;
            max_slots_ = other.max_slots_;
            gen_ = other.gen_;
            entries_ = other.entries_;
            overwrites_ = other.overwrites_;
            has_nontrivial_ = other.has_nontrivial_;
            overflow_ = std::move(other.overflow_);
            other.mask_ = 0;
            other.entries_ = 0;
            other.overwrites_ = 0;
            other.has_nontrivial_ = false;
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
        auto const init_n = std::bit_ceil(std::max(size_hint, min_slots));
        auto const budget_n = max_bytes >= sizeof(slot) ? (max_bytes / sizeof(slot)) : min_slots;
        auto const clamped_budget = std::clamp(budget_n, init_n, hard_max_slots);
        // Floor to power of two so we never exceed budget_n (unless init_n > budget_n).
        max_slots_ = std::max(init_n, std::bit_floor(clamped_budget));

        slots_.assign(init_n, slot{});
        mask_ = init_n - 1;
        gen_ = 1;
        entries_ = 0;
        overwrites_ = 0;
        overflow_.clear();
    }

    auto reserve(std::size_t const size_hint) -> void
    {
        if (slots_.empty())
        {
            init(size_hint, hard_max_slots * sizeof(slot));
        }
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    [[nodiscard]] auto find(Operation const& op) const noexcept -> Operation const*
    {
        if constexpr (sizeof(Operation) <= inline_capacity && alignof(Operation) <= inline_align)
        {
            if (slots_.empty())
            {
                return nullptr;
            }
            auto const h = op();
            auto const expected = make_tag(gen_, h);
            auto const& s = slots_[h & mask_];
            if (s.tag == expected && *s.as_op() == op)
            {
                return static_cast<Operation const*>(s.as_op());
            }
            return nullptr;
        }
        else
        {
            return nullptr;
        }
    }

    template <class Operation>
        requires std::is_base_of_v<operation, std::decay_t<Operation>>
    auto insert(Operation&& op) -> Operation const*
    {
        using Decayed = std::decay_t<Operation>;
        if constexpr (sizeof(Decayed) <= inline_capacity && alignof(Decayed) <= inline_align)
        {
            if (slots_.empty())
            {
                init(min_slots, hard_max_slots * sizeof(slot));
            }

            if (overwrites_ > slots_.size() && slots_.size() < max_slots_)
            {
                grow();
            }

            auto const h = op();
            auto const expected = make_tag(gen_, h);
            auto& s = slots_[h & mask_];
            bool const was_live = (s.tag >> 32) == gen_;
            if (was_live)
            {
                if (has_nontrivial_)
                {
                    s.as_op_mut()->~operation();
                }
                ++overwrites_;
            }
            else
            {
                ++entries_;
            }

            if constexpr (!std::is_trivially_destructible_v<Decayed>)
            {
                has_nontrivial_ = true;
            }

            auto* placed = ::new (static_cast<void*>(s.storage)) Decayed(std::forward<Operation>(op));
            s.tag = expected;
            return placed;
        }
        else
        {
            overflow_.push_back(std::make_unique<Decayed>(std::forward<Operation>(op)));
            return static_cast<Decayed const*>(overflow_.back().get());
        }
    }

    auto clear() noexcept -> void
    {
        if (has_nontrivial_)
        {
            destroy_nontrivial();
        }
        overflow_.clear();
        entries_ = 0;
        overwrites_ = 0;
        if (slots_.empty())
        {
            return;
        }
        ++gen_;
        if (gen_ == 0)
        {
            for (auto& s : slots_)
            {
                s.tag = 0;
            }
            gen_ = 1;
        }
    }

    [[nodiscard]] auto size() const noexcept -> std::size_t
    {
        return entries_;
    }
    [[nodiscard]] auto max_load() const noexcept -> std::size_t
    {
        return slots_.size();
    }
    [[nodiscard]] auto bucket_count() const noexcept -> std::size_t
    {
        return slots_.size();
    }
    [[nodiscard]] auto memory_bytes() const noexcept -> std::size_t
    {
        return slots_.capacity() * sizeof(slot);
    }

  private:
    static constexpr auto make_tag(std::uint32_t const gen, std::size_t const h) noexcept -> std::uint64_t
    {
        return (static_cast<std::uint64_t>(gen) << 32) | static_cast<std::uint32_t>(h >> 32);
    }

    auto destroy_nontrivial() noexcept -> void
    {
        if (!has_nontrivial_)
        {
            return;
        }
        for (auto& s : slots_)
        {
            if ((s.tag >> 32) == gen_)
            {
                s.as_op_mut()->~operation();
                s.tag = 0;
            }
        }
        has_nontrivial_ = false;
    }

    auto grow() -> void
    {
        destroy_nontrivial();
        auto const new_size = slots_.size() * 2;
        slots_.resize(new_size);  // new slots default-initialized with tag = 0
        mask_ = new_size - 1;
        entries_ = 0;
        overwrites_ = 0;
        ++gen_;
        if (gen_ == 0)
        {
            for (auto& s : slots_)
            {
                s.tag = 0;
            }
            gen_ = 1;
        }
    }

    std::vector<slot> slots_;
    std::size_t mask_{0};
    std::size_t max_slots_{min_slots};
    std::uint32_t gen_{1};
    std::size_t entries_{0};
    std::size_t overwrites_{0};
    bool has_nontrivial_{false};
    std::vector<std::unique_ptr<operation>> overflow_;
};

}  // namespace freddy::detail
