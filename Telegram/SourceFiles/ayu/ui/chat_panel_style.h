#pragma once

#include "rpl/producer.h"

#include <QColor>

namespace Ayu {

enum class ChatPanel {
	Header,
	Composer,
};

inline constexpr auto kChatPanelToneSteps = 5;

[[nodiscard]] bool MatteChatPanelEnabled(ChatPanel panel);
void SetMatteChatPanelEnabled(ChatPanel panel, bool enabled);
[[nodiscard]] int MatteChatPanelTone();
void SetMatteChatPanelTone(int tone);
[[nodiscard]] QColor ChatPanelBackground(ChatPanel panel, const QColor &bg);
[[nodiscard]] rpl::producer<> ChatPanelStyleChanges();

} // namespace Ayu
