/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/power_saving.h"

#include "base/flat_set.h"

#include <QWidget>

namespace PowerSaving {
namespace {

Flags Data/* = {}*/;
rpl::event_stream<> Events;
bool AllForced/* = false*/;
bool BackgroundEnabled = false;
rpl::variable<bool> Background = false;
base::flat_set<not_null<QWidget*>> Windows;

void NotifyEffectiveChange(Flags previous) {
	if (const auto diff = previous ^ Effective()) {
		if (diff & kAnimations) {
			anim::SetDisabled(On(kAnimations));
		}
		Events.fire({});
	}
}

} // namespace

void Set(Flags flags) {
	const auto previous = Effective();
	Data = flags;
	NotifyEffectiveChange(previous);
}

Flags Current() {
	return Data;
}

Flags Effective() {
	return ForceAll()
		? Flags(kAll)
		: BackgroundActive()
		? Data | (Flags(kAll) & ~Flags(kCalls))
		: Data;
}

void SetForceAll(bool force) {
	const auto previous = Effective();
	AllForced = force;
	NotifyEffectiveChange(previous);
}

bool ForceAll() {
	return AllForced;
}

void TrackWindow(not_null<QWidget*> window) {
	Windows.emplace(window);
	QObject::connect(window.get(), &QObject::destroyed, [=] {
		Windows.remove(window);
		RefreshBackground();
	});
	RefreshBackground();
}

void RefreshBackground() {
	const auto background = BackgroundEnabled
		&& !Windows.empty()
		&& ranges::none_of(Windows, [](not_null<QWidget*> window) {
			return window->isVisible() && !window->isMinimized();
		});
	if (Background.current() == background) {
		return;
	}
	const auto previous = Effective();
	Background = background;
	NotifyEffectiveChange(previous);
}

void SetBackgroundEnabled(bool enabled) {
	BackgroundEnabled = enabled;
	RefreshBackground();
}

bool BackgroundActive() {
	return Background.current();
}

rpl::producer<bool> BackgroundValue() {
	return Background.value();
}

rpl::producer<> Changes() {
	return Events.events();
}

} // namespace PowerSaving
