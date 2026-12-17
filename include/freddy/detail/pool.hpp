#pragma once

#include <algorithm>
#include <cstddef>
#include <new>
#include <vector>

namespace freddy::detail
{

// Fixed-size slab + intrusive free-list allocator for BDD nodes and edges.
// Eliminates per-object malloc/free calls and glibc chunk headers (16-byte overhead per small object).
template <std::size_t SlotSize, std::size_t SlotAlign, std::size_t SlabBytes = 256uz * 1024uz>
class slab_pool final
{
  public:
    static constexpr std::size_t align = std::max(SlotAlign, alignof(void*));
    static constexpr std::size_t stride = ((std::max(SlotSize, sizeof(void*)) + align - 1) / align) * align;
    static constexpr std::size_t slab_align = std::max<std::size_t>(align, 64uz);
    static constexpr std::size_t slots_per_slab = std::max<std::size_t>(1uz, SlabBytes / stride);
    static constexpr std::size_t slab_size = slots_per_slab * stride;

    slab_pool() noexcept = default;
    slab_pool(slab_pool const&) = delete;
    auto operator=(slab_pool const&) -> slab_pool& = delete;

    ~slab_pool() noexcept
    {
        // Only release slabs if no objects are still alive (protects against static destruction order
        // when a caller deliberately leaks a manager at process exit).
        if (live_ == 0)
        {
            for (auto* slab : slabs_)
            {
                ::operator delete(slab, std::align_val_t{slab_align});
            }
        }
    }

    [[nodiscard]] auto allocate() -> void*
    {
        if (free_head_ != nullptr)
        {
            void* p = free_head_;
            free_head_ = *static_cast<void**>(p);
            ++live_;
            return p;
        }
        if (cur_ == end_)
        {
            grow();
        }
        void* p = cur_;
        cur_ += stride;
        ++live_;
        return p;
    }

    auto deallocate(void* p) noexcept -> void
    {
        if (p == nullptr)
        {
            return;
        }
        *static_cast<void**>(p) = free_head_;
        free_head_ = p;
        --live_;
    }

    [[nodiscard]] auto live_count() const noexcept -> std::size_t
    {
        return live_;
    }

    [[nodiscard]] auto allocated_bytes() const noexcept -> std::size_t
    {
        return slabs_.size() * slab_size;
    }

  private:
    auto grow() -> void
    {
        auto* raw = static_cast<std::byte*>(::operator new(slab_size, std::align_val_t{slab_align}));
        slabs_.push_back(raw);
        cur_ = raw;
        end_ = raw + slab_size;
    }

    void* free_head_{nullptr};
    std::byte* cur_{nullptr};
    std::byte* end_{nullptr};
    std::size_t live_{0};
    std::vector<std::byte*> slabs_;
};

}  // namespace freddy::detail
