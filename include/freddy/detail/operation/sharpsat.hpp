#pragma once

// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/detail/common.hpp"     // hashable
#include "freddy/detail/edge.hpp"       // edge
#include "freddy/detail/node.hpp"       // edge_ptr
#include "freddy/detail/operation.hpp"  // operation

#include <cassert>     // assert
#include <cmath>       // std::isnan
#include <functional>  // std::hash
#include <limits>      // std::numeric_limits

// *********************************************************************************************************************
// Namespaces
// *********************************************************************************************************************

namespace freddy::detail
{

// =====================================================================================================================
// Types
// =====================================================================================================================

template <hashable EWeight, hashable NValue>
class sharpsat final : public operation  // sharp satisfiability problem
{
  public:
    [[nodiscard]] auto kind() const noexcept -> op_kind override
    {
        return op_kind::SHARPSAT;
    }

    // for looking up a cached result using #SAT input
    explicit sharpsat(edge_ptr<EWeight, NValue> const& f) :
            f{f.get()}
    {
        assert(this->f);
    }

    [[nodiscard]] auto get_result() const noexcept
    {
        assert(!std::isnan(result));

        return result;
    }

    auto set_result(double const res) noexcept
    {
        assert(res >= 0);
        assert(std::isnan(result));  // ensure a valid #SAT result is only set once

        result = res;
    }

    // for DDs that count both polarities of a node at once, so that a complemented edge needs no subtraction
    [[nodiscard]] auto get_complement_result() const noexcept
    {
        assert(!std::isnan(complement_result));

        return complement_result;
    }

    auto set_result(double const res, double const complement_res) noexcept
    {
        assert(complement_res >= 0);
        assert(std::isnan(complement_result));

        set_result(res);
        complement_result = complement_res;
    }

  private:
    [[nodiscard]] auto hash() const noexcept -> std::size_t override
    {
        return std::hash<edge<EWeight, NValue>*>{}(f);
    }

    [[nodiscard]] auto equals(operation const& op) const noexcept -> bool override
    {
        return f == static_cast<sharpsat const&>(op).f;
    }

    edge<EWeight, NValue>* f;  // #SAT instance

    double result{std::numeric_limits<double>::quiet_NaN()};  // #SAT result, where NaN is the sentinel

    double complement_result{std::numeric_limits<double>::quiet_NaN()};  // #SAT result of the complement, if counted
};

}  // namespace freddy::detail
