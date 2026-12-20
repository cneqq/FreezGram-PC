// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "settings/settings_common.h"
#include "settings/settings_common_session.h"

namespace Window {
class Controller;
class SessionController;
} // namespace Window

namespace Settings {

class AyuMain : public Section<AyuMain> {
public:
	AyuMain(QWidget *parent, not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();
};

[[nodiscard]] bool MiniAppInspectorEnabled();
[[nodiscard]] bool MiniAppAutoRecordingEnabled();
[[nodiscard]] QString MiniAppRecordActionText();

class FreezGramTools final : public Section<FreezGramTools> {
public:
	FreezGramTools(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;
};

[[nodiscard]] rpl::producer<QString> FreezGramToolsTitle();

class FreezGramSessions final : public Section<FreezGramSessions> {
public:
	FreezGramSessions(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;
};

[[nodiscard]] rpl::producer<QString> FreezGramSessionsTitle();
[[nodiscard]] Type AyuMainId();

} // namespace Settings
