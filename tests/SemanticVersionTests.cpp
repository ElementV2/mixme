// Tests de SemanticVersion (comparaison version plugin ↔ tag de release GitHub).
#include <catch2/catch_test_macros.hpp>

#include "console/update/SemanticVersion.h"

using mixme::update::SemanticVersion;

TEST_CASE("SemanticVersion parse les formes valides", "[update]")
{
    auto v = SemanticVersion::parse("v1.2.3");
    REQUIRE(v.has_value());
    CHECK(v->parts == std::array<int, 3>{ 1, 2, 3 });
    CHECK_FALSE(v->isPreRelease);

    CHECK(SemanticVersion::parse("0.1.0").has_value());
    CHECK(SemanticVersion::parse("V2").value().parts == std::array<int, 3>{ 2, 0, 0 });
    CHECK(SemanticVersion::parse("1.4").value().parts == std::array<int, 3>{ 1, 4, 0 });
    CHECK(SemanticVersion::parse("1.0.0-beta.2").value().isPreRelease);
    CHECK(SemanticVersion::parse("1.0.0+build.7").value().parts == std::array<int, 3>{ 1, 0, 0 });
    CHECK(SemanticVersion::parse("10.20.30").value().parts == std::array<int, 3>{ 10, 20, 30 });
}

TEST_CASE("SemanticVersion rejette les formes invalides", "[update]")
{
    for (const char* bad : { "", "v", "1.", ".1", "1..2", "1.2.3.4", "abc", "1.x.0",
                             "1.0.0-", "-1.0.0", " 1.0.0", "latest" })
    {
        INFO("entrée : " << bad);
        CHECK_FALSE(SemanticVersion::parse(bad).has_value());
    }
}

TEST_CASE("SemanticVersion::isNewer compare correctement", "[update]")
{
    CHECK(SemanticVersion::isNewer("v0.2.0", "0.1.0"));
    CHECK(SemanticVersion::isNewer("v0.1.1", "0.1.0"));
    CHECK(SemanticVersion::isNewer("v1.0.0", "0.9.9"));
    CHECK(SemanticVersion::isNewer("v0.10.0", "0.9.0"));   // numérique, pas lexical
    CHECK(SemanticVersion::isNewer("v1.0.0", "1.0.0-rc.1"));

    CHECK_FALSE(SemanticVersion::isNewer("v0.1.0", "0.1.0"));
    CHECK_FALSE(SemanticVersion::isNewer("v0.0.9", "0.1.0"));
    CHECK_FALSE(SemanticVersion::isNewer("v1.0.0-rc.1", "1.0.0"));
    CHECK_FALSE(SemanticVersion::isNewer("garbage", "0.1.0"));
    CHECK_FALSE(SemanticVersion::isNewer("v9.9.9", "garbage"));
}
