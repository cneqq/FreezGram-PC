#include "ayu/ui/chat_panel_style.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "styles/style_basic.h"
#include "ui/ui_utility.h"

#include <algorithm>

namespace Ayu {
namespace {

constexpr auto kToneKey = "freezgram.matteTone";
constexpr auto kDefaultTone = 3;

rpl::event_stream<> ChatPanelChanges;

[[nodiscard]] std::string_view PanelKey(ChatPanel panel) {
	return (panel == ChatPanel::Header)
		? "freezgram.matteHeader"
		: "freezgram.matteComposer";
}

} // namespace

bool MatteChatPanelEnabled(ChatPanel panel) {
	return Core::App().settings().readPref<bool>(PanelKey(panel));
}

void SetMatteChatPanelEnabled(ChatPanel panel, bool enabled) {
	if (MatteChatPanelEnabled(panel) != enabled) {
		Core::App().settings().writePref<bool>(PanelKey(panel), enabled);
		ChatPanelChanges.fire({});
	}
}

int MatteChatPanelTone() {
	return std::clamp(
		Core::App().settings().readPref<int>(kToneKey, kDefaultTone),
		1,
		kChatPanelToneSteps);
}

void SetMatteChatPanelTone(int tone) {
	tone = std::clamp(tone, 1, kChatPanelToneSteps);
	if (MatteChatPanelTone() != tone) {
		Core::App().settings().writePref<int>(kToneKey, tone);
		ChatPanelChanges.fire({});
	}
}

QColor ChatPanelBackground(ChatPanel panel, const QColor &bg) {
	return MatteChatPanelEnabled(panel)
		? ::Ui::BlendColors(
			bg,
			st::windowActiveTextFg->c,
			.05 * MatteChatPanelTone())
		: bg;
}

rpl::producer<> ChatPanelStyleChanges() {
	return ChatPanelChanges.events();
}

} // namespace Ayu
