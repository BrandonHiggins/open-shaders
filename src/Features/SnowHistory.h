#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

/**
 * Footsteps that happened while nobody was simulating them.
 *
 * Scheduled walks are baked from the load order (AI packages, doors and navmesh) into SnowHistory.bin. Real walks are
 * recorded while actors are loaded. Both are replayed as footprints aged by game time and by the snow that has fallen
 * since. Free of game types so it can be unit tested.
 */
namespace SnowHistory
{
	constexpr float kStride = 42.0f;
	constexpr float kFootOffset = 7.0f;
	constexpr float kCell = 512.0f;
	constexpr float kCoarseReach = 2600.0f;
	constexpr float kFineReach = 640.0f;
	constexpr float kForget = 1.15f;
	constexpr int kDays = 2;
	constexpr size_t kMaxRecorded = 24000;
	constexpr float kMinStrength = 0.06f;

	struct Route
	{
		uint16_t npcPlugin = 0;
		uint32_t npcForm = 0;
		float hour = 0.0f;
		std::vector<std::array<float, 3>> points;
	};

	struct World
	{
		uint16_t plugin = 0;
		uint32_t form = 0;
		std::vector<Route> routes;
	};

	struct Step
	{
		float x = 0.0f, y = 0.0f, z = 0.0f;
		float forwardX = 1.0f, forwardY = 0.0f;
		float time = 0.0f;    // scheduled: hour of day; recorded: absolute game days
		uint32_t route = 0;   // scheduled only
		uint8_t dayBack = 0;  // scheduled only
		uint8_t applied = 0;  // bit 0 coarse window, bit 1 fine window
		bool recorded = false;
	};

	struct Hit
	{
		Step* step = nullptr;
		float distance2 = 0.0f;
		float strength = 0.0f;
		uint8_t flags = 0;
	};

	inline uint32_t Hash(uint32_t a_value)
	{
		a_value ^= a_value >> 16;
		a_value *= 0x7feb352du;
		a_value ^= a_value >> 15;
		a_value *= 0x846ca68bu;
		return a_value ^ (a_value >> 16);
	}

	inline float Signed(uint32_t a_hash) { return static_cast<float>(a_hash & 0xFFFF) / 32767.5f - 1.0f; }

	class Store
	{
	public:
		std::vector<std::string> plugins;
		std::vector<World> worlds;

		bool Load(const std::vector<char>& a_data)
		{
			plugins.clear();
			worlds.clear();
			size_t at = 0;
			bool good = true;
			auto read = [&](auto& a_out) {
				if (!good || a_data.size() - at < sizeof(a_out)) {
					good = false;
					return;
				}
				std::memcpy(&a_out, a_data.data() + at, sizeof(a_out));
				at += sizeof(a_out);
			};
			std::array<char, 4> magic{};
			read(magic);
			if (!good || std::memcmp(magic.data(), "NSH2", 4) != 0)
				return false;
			uint32_t count = 0;
			read(count);
			for (uint32_t i = 0; good && i < count; ++i) {
				uint8_t length = 0;
				read(length);
				if (!good || a_data.size() - at < length)
					return Fail();
				plugins.emplace_back(a_data.data() + at, length);
				at += length;
			}
			read(count);
			for (uint32_t i = 0; good && i < count; ++i) {
				World world;
				uint32_t routes = 0;
				read(world.plugin);
				read(world.form);
				read(routes);
				for (uint32_t r = 0; good && r < routes; ++r) {
					Route route;
					uint16_t points = 0;
					read(route.npcPlugin);
					read(route.npcForm);
					read(route.hour);
					read(points);
					if (!good || (a_data.size() - at) / 12 < points)
						return Fail();
					route.points.resize(points);
					for (auto& point : route.points)
						read(point);
					if (route.npcPlugin >= plugins.size() || !std::isfinite(route.hour))
						return Fail();
					world.routes.push_back(std::move(route));
				}
				if (!good || world.plugin >= plugins.size())
					return Fail();
				worlds.push_back(std::move(world));
			}
			return good || Fail();
		}

		bool LoadFile(const std::string& a_path)
		{
			std::ifstream file(a_path, std::ios::binary);
			if (!file)
				return false;
			return Load({ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() });
		}

		/** @brief Lays out the footsteps of one world. a_world is an index into worlds, or -1 when nothing is baked for it. */
		void Enter(int32_t a_world, uint32_t a_key)
		{
			if (entered && key == a_key)
				return;
			entered = true;
			key = a_key;
			current = a_world;
			steps.clear();
			grid.clear();
			if (a_world < 0 || a_world >= static_cast<int32_t>(worlds.size()))
				return;
			const auto& routes = worlds[a_world].routes;
			for (uint32_t r = 0; r < routes.size(); ++r)
				for (int day = 0; day < kDays; ++day)
					LayRoute(routes[r], r, static_cast<uint8_t>(day));
			for (uint32_t i = 0; i < steps.size(); ++i)
				grid[Key(steps[i].x, steps[i].y)].push_back(i);
		}

		/** @brief Forgets which footsteps were already pressed, after the field was cleared. */
		void ResetApplied()
		{
			for (auto& step : steps)
				step.applied = 0;
			for (auto& [space, list] : recorded)
				for (auto& step : list)
					step.applied = 0;
		}

		/** @brief Notes a live footstep. Returns whether the actor moved far enough to log one. */
		bool Record(uint32_t a_space, uint32_t a_actor, float a_x, float a_y, float a_z, float a_days)
		{
			auto& previous = walkers[a_actor];
			const float dx = a_x - previous.x, dy = a_y - previous.y;
			const float moved2 = dx * dx + dy * dy;
			if (previous.space == a_space && moved2 < kStride * kStride)
				return false;
			const bool walked = previous.space == a_space && moved2 < 200.0f * 200.0f;
			const bool left = !previous.left;
			previous = { a_x, a_y, a_space, left };
			if (!walked)
				return false;
			const float inverse = 1.0f / std::sqrt(moved2);
			auto& list = recorded[a_space];
			Step step;
			step.forwardX = dx * inverse;
			step.forwardY = dy * inverse;
			const float side = left ? kFootOffset : -kFootOffset;
			step.x = a_x - step.forwardY * side;
			step.y = a_y + step.forwardX * side;
			step.z = a_z;
			step.time = a_days;
			step.recorded = true;
			step.applied = 3;  // it is already in the snow; replay only after a clear or once out of range
			list.push_back(step);
			if (list.size() > kMaxRecorded)
				list.pop_front();
			if (walkers.size() > 4096)
				walkers.clear();
			return true;
		}

		/** @brief Tracks snowfall so old prints can be buried by it. a_snowfall is 0 to 1. */
		void TrackSnow(float a_days, float a_snowfall)
		{
			if (snowLog.empty() || a_days < snowLog.back().first) {
				snowLog.clear();
				// Weather before this session is unknown. Snow falling now has probably been falling for a while.
				snowLog.push_back({ a_days - kPriorHours / 24.0f, 0.0f });
				snowLog.push_back({ a_days, kPriorHours * a_snowfall });
				return;
			}
			const float hours = (a_days - snowLog.back().first) * 24.0f;
			if (hours <= 0.0f)
				return;
			const float total = snowLog.back().second + hours * a_snowfall;
			if (hours < 0.05f && snowLog.size() > 2 && a_days - snowLog[snowLog.size() - 2].first < 0.05f / 24.0f)
				snowLog.back() = { a_days, total };
			else
				snowLog.push_back({ a_days, total });
			while (snowLog.size() > 4096)
				snowLog.pop_front();
		}

		/** @brief Hours of full snowfall since a moment. */
		float SnowSince(float a_days) const
		{
			if (snowLog.empty())
				return 0.0f;
			const float now = snowLog.back().second;
			if (a_days <= snowLog.front().first)
				return now - snowLog.front().second;
			const auto next = std::lower_bound(snowLog.begin(), snowLog.end(), a_days, [](const auto& a_entry, float a_time) { return a_entry.first < a_time; });
			if (next == snowLog.end())
				return 0.0f;
			if (next == snowLog.begin())
				return now - next->second;
			const auto previous = std::prev(next);
			const float span = next->first - previous->first;
			const float at = span > 0.0f ? (a_days - previous->first) / span : 1.0f;
			return now - (previous->second + (next->second - previous->second) * at);
		}

		/** @brief How much of a footstep is left, 0 to 1. */
		float Strength(const Step& a_step, float a_days, float a_fadeHours, float a_buryPerHour) const
		{
			float ageHours;
			if (a_step.recorded) {
				ageHours = (a_days - a_step.time) * 24.0f;
				if (ageHours < 0.0f)  // an earlier save was loaded
					return 0.0f;
			} else {
				const float hour = (a_days - std::floor(a_days)) * 24.0f;
				ageHours = hour - a_step.time;
				if (ageHours < 0.0f)
					ageHours += 24.0f;
				ageHours += 24.0f * a_step.dayBack;
			}
			return std::exp(-ageHours / std::max(a_fadeHours, 0.1f) - SnowSince(a_days - ageHours / 24.0f) * a_buryPerHour);
		}

		/** @brief Collects the nearest footsteps that should be pressed now, at most a_budget, and forgets far ones. */
		void Gather(uint32_t a_space, float a_x, float a_y, float a_days, float a_fadeHours, float a_buryPerHour, size_t a_budget, std::vector<Hit>& a_out)
		{
			a_out.clear();
			const float forget = kCoarseReach * kForget;
			auto visit = [&](Step& a_step) {
				const float dx = a_step.x - a_x, dy = a_step.y - a_y;
				const float distance2 = dx * dx + dy * dy;
				if (distance2 > forget * forget) {
					a_step.applied = 0;
					return;
				}
				if (distance2 > kFineReach * kFineReach * kForget * kForget)
					a_step.applied &= static_cast<uint8_t>(~2u);
				const uint8_t want = distance2 < kFineReach * kFineReach ? 3 : (distance2 < kCoarseReach * kCoarseReach ? 1 : 0);
				if ((want & ~a_step.applied) == 0)
					return;
				const float strength = Strength(a_step, a_days, a_fadeHours, a_buryPerHour);
				if (strength < kMinStrength) {
					a_step.applied |= want;
					return;
				}
				a_out.push_back({ &a_step, distance2, strength, want });
			};
			const int32_t span = static_cast<int32_t>(std::ceil(forget / kCell)) + 1;
			const int32_t cx = static_cast<int32_t>(std::floor(a_x / kCell)), cy = static_cast<int32_t>(std::floor(a_y / kCell));
			for (int32_t y = cy - span; y <= cy + span; ++y)
				for (int32_t x = cx - span; x <= cx + span; ++x)
					if (const auto cell = grid.find(CellKey(x, y)); cell != grid.end())
						for (const uint32_t index : cell->second)
							visit(steps[index]);
			if (const auto list = recorded.find(a_space); list != recorded.end())
				for (auto& step : list->second)
					visit(step);
			const auto nearer = [](const Hit& a_lhs, const Hit& a_rhs) { return a_lhs.distance2 < a_rhs.distance2; };
			if (a_out.size() > a_budget) {
				std::nth_element(a_out.begin(), a_out.begin() + a_budget, a_out.end(), nearer);
				a_out.resize(a_budget);
			}
		}

		const Route* RouteOf(const Step& a_step) const
		{
			if (a_step.recorded || current < 0 || current >= static_cast<int32_t>(worlds.size()) || a_step.route >= worlds[current].routes.size())
				return nullptr;
			return &worlds[current].routes[a_step.route];
		}

		size_t StepCount() const { return steps.size(); }

	private:
		static constexpr float kPriorHours = 0.5f;

		struct Walker
		{
			float x = 0.0f, y = 0.0f;
			uint32_t space = 0;
			bool left = false;
		};

		bool Fail()
		{
			plugins.clear();
			worlds.clear();
			return false;
		}

		static uint64_t CellKey(int32_t a_x, int32_t a_y) { return static_cast<uint64_t>(static_cast<uint32_t>(a_x)) << 32 | static_cast<uint32_t>(a_y); }
		static uint64_t Key(float a_x, float a_y) { return CellKey(static_cast<int32_t>(std::floor(a_x / kCell)), static_cast<int32_t>(std::floor(a_y / kCell))); }

		void LayRoute(const Route& a_route, uint32_t a_index, uint8_t a_day)
		{
			float total = 0.0f;
			for (size_t i = 1; i < a_route.points.size(); ++i)
				total += std::hypot(a_route.points[i][0] - a_route.points[i - 1][0], a_route.points[i][1] - a_route.points[i - 1][1]);
			if (total < kStride)
				return;
			// Nobody walks exactly the same line twice: drift sideways, easing back to the door or bench at both ends.
			const uint32_t seed = Hash(a_index * 31u + a_day * 7919u + 17u);
			const float drift = Signed(seed) * 16.0f, sway = Signed(Hash(seed)) * 9.0f;
			const float phase = static_cast<float>(Hash(seed + 5u) & 1023) * 0.006f;
			float walked = 0.0f, next = static_cast<float>(seed & 31);
			bool left = (seed & 32) != 0;
			for (size_t i = 1; i < a_route.points.size(); ++i) {
				const auto& a = a_route.points[i - 1];
				const auto& b = a_route.points[i];
				const float dx = b[0] - a[0], dy = b[1] - a[1];
				const float length = std::hypot(dx, dy);
				if (length < 1e-3f)
					continue;
				while (next < walked + length) {
					const float at = (next - walked) / length;
					const float ease = std::min({ 1.0f, next / 160.0f, (total - next) / 160.0f });
					const float jitter = Signed(Hash(seed + static_cast<uint32_t>(next))) * 1.5f;
					const float side = (left ? kFootOffset : -kFootOffset) + jitter + (drift + sway * std::sin(next * 0.011f + phase)) * std::max(ease, 0.0f);
					Step step;
					step.forwardX = dx / length;
					step.forwardY = dy / length;
					step.x = a[0] + dx * at - step.forwardY * side;
					step.y = a[1] + dy * at + step.forwardX * side;
					step.z = a[2] + (b[2] - a[2]) * at;
					step.time = a_route.hour;
					step.route = a_index;
					step.dayBack = a_day;
					steps.push_back(step);
					left = !left;
					next += kStride + jitter;
				}
				walked += length;
			}
		}

		bool entered = false;
		uint32_t key = 0;
		int32_t current = -1;
		std::vector<Step> steps;
		std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
		std::unordered_map<uint32_t, std::deque<Step>> recorded;
		std::unordered_map<uint32_t, Walker> walkers;
		std::deque<std::pair<float, float>> snowLog;
	};
}
