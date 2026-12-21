#ifndef FREDDY_DETAIL_POOL_HPP
#define FREDDY_DETAIL_POOL_HPP

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <new>
#include <utility>
#include <vector>

namespace freddy::detail
{

// Fixed-size slab + intrusive free-list allocator for BDD nodes and edges.
// Eliminates per-object malloc/free calls and glibc chunk headers (16-byte overhead per small object).
template <std::size_t SlotSize, std::size_t SlotAlign, std::size_t SlabBytes = 256uz * 1024uz>
class slab_pool final
{
  public:
    static constexpr std::size_t ALIGN = std::max(SlotAlign, alignof(void*));
    static constexpr std::size_t STRIDE = ((std::max(SlotSize, sizeof(void*)) + ALIGN - 1) / ALIGN) * ALIGN;
    static constexpr std::size_t SLAB_ALIGN = std::max<std::size_t>(ALIGN, 64uz);
    static constexpr std::size_t SLOTS_PER_SLAB = std::max<std::size_t>(1uz, SlabBytes / STRIDE);
    static constexpr std::size_t SLAB_SIZE = SLOTS_PER_SLAB * STRIDE;

    slab_pool() noexcept = default;
    slab_pool(slab_pool const&) = delete;
    auto operator=(slab_pool const&) -> slab_pool& = delete;
    slab_pool(slab_pool&&) = delete;
    auto operator=(slab_pool&&) -> slab_pool& = delete;

    ~slab_pool() noexcept
    {
        // Only release slabs if no objects are still alive (protects against static destruction order
        // when a caller deliberately leaks a manager at process exit).
        if (live == 0)
        {
            for (auto* const slab : slabs)
            {
                ::operator delete(slab, std::align_val_t{SLAB_ALIGN});
            }
        }
    }

    [[nodiscard]] auto allocate() -> void*
    {
        if (free_head != nullptr)
        {
            void* const ptr = free_head;
            free_head = *static_cast<void**>(ptr);
            ++live;
            return ptr;
        }
        if (cur == end)
        {
            grow();
        }
        ++live;
        return std::exchange(cur, std::next(cur, static_cast<std::ptrdiff_t>(STRIDE)));
    }

    auto deallocate(void* const ptr) noexcept -> void
    {
        if (ptr == nullptr)
        {
            return;
        }
        *static_cast<void**>(ptr) = free_head;
        free_head = ptr;
        --live;
    }

  private:
    auto grow() -> void
    {
        auto* const raw = static_cast<std::byte*>(::operator new(SLAB_SIZE, std::align_val_t{SLAB_ALIGN}));
        slabs.push_back(raw);
        cur = raw;
        end = std::next(raw, static_cast<std::ptrdiff_t>(SLAB_SIZE));
    }

    void* free_head{nullptr};
    std::byte* cur{nullptr};
    std::byte* end{nullptr};
    std::size_t live{0};
    std::vector<std::byte*> slabs;
};

template <class Derived>
class slab_allocated
{
  public:
    static auto operator new(std::size_t const sz) -> void*
    {
        return sz == sizeof(Derived) ? pool().allocate() : ::operator new(sz);
    }

    static auto operator delete(void* const ptr) noexcept -> void
    {
        pool().deallocate(ptr);
    }

    static auto operator delete(void* const ptr, std::size_t const sz) noexcept -> void
    {
        if (sz == sizeof(Derived))
        {
            pool().deallocate(ptr);
            return;
        }
        ::operator delete(ptr);
    }

  private:
    friend Derived;

    slab_allocated() noexcept = default;
    slab_allocated(slab_allocated const&) noexcept = default;
    auto operator=(slab_allocated const&) noexcept -> slab_allocated& = default;
    slab_allocated(slab_allocated&&) noexcept = default;
    auto operator=(slab_allocated&&) noexcept -> slab_allocated& = default;
    ~slab_allocated() noexcept = default;

    static auto pool() noexcept -> auto&
    {
        static slab_pool<sizeof(Derived), alignof(Derived)> instance;
        return instance;
    }
};

}  // namespace freddy::detail

#endif  // FREDDY_DETAIL_POOL_HPP
