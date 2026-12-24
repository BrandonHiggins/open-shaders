#include "Features/SnowHistory.h"

#include <catch2/catch_test_macros.hpp>

using namespace SnowHistory;

TEST_CASE("Recorded footsteps replay after a clear and fade with time", "[snowhistory]")
{
	Store store;
	store.Enter(-1, 9);
	store.TrackSnow(1.0f, 0.0f);
	for (int i = 0; i < 30; ++i)
		store.Record(9, 7, i * 20.0f, 0.0f, 0.0f, 1.0f + i * 1e-4f);
	std::vector<Hit> hits;
	store.Gather(9, 0.0f, 0.0f, 1.01f, 30.0f, 2.0f, 99, hits);
	REQUIRE(hits.empty());
	store.ResetApplied();
	store.Gather(9, 0.0f, 0.0f, 1.01f, 30.0f, 2.0f, 99, hits);
	REQUIRE(hits.size() >= 8);
	REQUIRE(hits.front().strength > 0.9f);
	store.Gather(9, 0.0f, 0.0f, 0.5f, 30.0f, 2.0f, 99, hits);
	REQUIRE(hits.empty());
}

TEST_CASE("Snowfall buries old footsteps", "[snowhistory]")
{
	Store store;
	store.TrackSnow(2.0f, 0.0f);
	store.TrackSnow(2.0f + 1.0f / 24.0f, 1.0f);
	REQUIRE(store.SnowSince(2.0f) > 0.95f);
	REQUIRE(store.SnowSince(2.0f + 1.0f / 24.0f) < 0.01f);
}

TEST_CASE("Damaged route files are rejected", "[snowhistory]")
{
	Store store;
	REQUIRE_FALSE(store.Load({}));
	REQUIRE_FALSE(store.Load({ 'N', 'S', 'H', '2', 9, 0, 0, 0 }));
}
