#pragma once

#include "api/api_common.h"

namespace FreezGramAI {

void ShowSettings();
bool HandleCommand(
	Api::SendAction action,
	QString text,
	Fn<void()> clear,
	Fn<bool(const TextWithTags&)> draft);

}
