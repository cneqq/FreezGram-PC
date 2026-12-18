// Standalone: c++ -std=c++17 -ITelegram/SourceFiles tools/tests/dialog_preload_policy_test.cpp -o /tmp/dialog-preload-test
#include "dialogs/dialogs_preload_policy.h"

#include <cassert>
#include <limits>
#include <vector>

using namespace Dialogs::PreloadPolicy;

struct Viewport {
	bool enabled = false;
	int top = 0, bottom = 0;
	int deadline = -1;
	std::vector<int> visited;

	void pass() {
		deadline = -1;
		visited.push_back(top);
	}
	void tick(int now) {
		if (deadline >= 0 && deadline <= now) pass();
	}
	void move(int now, int y, int height = 800) {
		tick(now);
		const auto action = Choose(enabled, deadline >= 0, top, bottom, y, y + height);
		top = y;
		bottom = y + height;
		if (action == Action::Immediate) pass();
		else if (action == Action::Schedule) deadline = now + kIntervalMs;
	}
	void disable() {
		enabled = false;
		if (deadline >= 0) pass();
	}
};

int main() {
	Viewport normal, batched;
	batched.enabled = true;
	normal.move(0, 0);
	batched.move(0, 0);
	for (int t = 1; t <= 100; ++t) {
		normal.move(t, t);
		batched.move(t, t);
	}
	batched.tick(200);
	assert(normal.visited.size() == 101);
	assert((batched.visited == std::vector<int>{ 0, 32, 64, 96, 100 }));
	assert(batched.visited.back() == normal.visited.back());

	// Reverse direction: the timer uses the latest viewport, not a queued index.
	batched.move(201, 99);
	batched.move(202, 97);
	batched.tick(233);
	assert(batched.visited.back() == 97);

	batched.move(250, 96);
	assert(batched.deadline == 282);
	batched.move(251, 5000); // Disjoint jump is immediate and clears pending work.
	assert(batched.deadline == -1 && batched.visited.back() == 5000);
	batched.move(252, 5002);
	batched.move(253, 5003, 300); // Concurrent resize, even while scrolling.
	assert(batched.deadline == -1 && batched.visited.back() == 5003);
	batched.move(254, 5004, 300);
	batched.move(255, 5004, 300); // Stationary refresh on new content.
	assert(batched.deadline == -1 && batched.visited.back() == 5004);
	batched.move(256, 5005, 300);
	batched.disable();
	assert(batched.deadline == -1 && batched.visited.back() == 5005);
	auto count = batched.visited.size();
	batched.tick(999);
	assert(count == batched.visited.size());
	batched.move(1000, 5006, 300);
	assert(batched.visited.back() == 5006);
	static_assert(Choose(true, false, 5, 5, 6, 6) == Action::Immediate);
	static_assert(Choose(true, false, -10, 0, 0, 10) == Action::Immediate);
	static_assert(Choose(true, false, std::numeric_limits<int>::min(), 0, -1,
		std::numeric_limits<int>::max()) == Action::Schedule);
}
