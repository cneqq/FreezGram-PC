#pragma once

#include <cstdint>

namespace Dialogs::PreloadPolicy {

inline constexpr auto kPref = "freezgram.batchDialogPreloads";
inline constexpr auto kIntervalMs = 32;

enum class Action { Immediate, Schedule, AlreadyScheduled };

// Scroll bursts can share a pass. First layout, resize, a jump to another
// screen, and a stationary content refresh must not wait behind the timer.
[[nodiscard]] constexpr Action Choose(
		bool enabled,
		bool timerActive,
		int oldTop,
		int oldBottom,
		int top,
		int bottom) {
	if (!enabled || oldTop == top || oldBottom <= oldTop
		|| bottom <= top || top >= oldBottom || bottom <= oldTop
		|| std::int64_t(bottom) - top != std::int64_t(oldBottom) - oldTop) {
		return Action::Immediate;
	}
	return timerActive ? Action::AlreadyScheduled : Action::Schedule;
}

} // namespace Dialogs::PreloadPolicy
