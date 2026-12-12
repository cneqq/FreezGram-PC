#pragma once

#include "api/api_common.h"

class QWidget;

namespace FreezGramAI {

void ShowSettings();
bool Enabled();
void AskSelection(not_null<History*> history, QString selection);
bool HandleCommand(
	Api::SendAction action,
	QString text,
	Fn<void()> clear,
	Fn<bool(const TextWithTags&)> draft,
	QWidget *anchor,
	QString selection = {});

}
