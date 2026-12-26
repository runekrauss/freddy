// *********************************************************************************************************************
// Includes
// *********************************************************************************************************************

#include "freddy/dd/bmd.hpp"

#include <catch2/catch_test_macros.hpp>

#include <vector>

// *********************************************************************************************************************
// Namespaces
// *********************************************************************************************************************

using namespace freddy;

// *********************************************************************************************************************
// Macros
// *********************************************************************************************************************

TEST_CASE("BMD weights can be wide", "[wide]")
{
    basic_bmd_manager<wide> mgr;
    auto const x = mgr.var("x");
    auto const y = mgr.var("y");
    auto const big = mgr.constant(wide{1} << 100, true);

    SECTION("Large coefficients are exact")
    {
        auto const f = big * x + y;
        CHECK(f - y == big * x);
        CHECK(f.eval({true, true}) == (wide{1} << 100) + wide{1});
    }

    SECTION("Coefficients can be reduced modulo a power of two")
    {
        CHECK(mgr.reduce(big * x + y, 100) == y);
        CHECK(mgr.reduce_new(big * x + y, 101) == mgr.constant(-(wide{1} << 100)) * x + y);
    }

    SECTION("Variables are substituted and complemented")
    {
        CHECK(mgr.subst1(big * x + y, x.var(), y) == big * y + y);
        CHECK(mgr.flip1(x * y, x.var()) == y - x * y);
        CHECK(mgr.monomials(mgr.flip1(x * y, x.var())) == 2);
    }

    SECTION("Conflicting monomials are removed")
    {
        CHECK(mgr.drop(x * y + x + y, x.var(), [&](var_index const v) { return v == y.var(); }) == x + y);
    }
}
