// AltirraBridge - one shared timeline for FRAME and RUN_UNTIL.
#pragma once

#include "bridge_context.h"

namespace ATBridge {

std::string StartRunUntil(ClientContext& ctx, ATSimulator& sim,
	const std::vector<std::string>& tokens);
void StartFrameRun(ClientContext& ctx, ATSimulator& sim, uint32_t frames);
void FinishFrameRun(ClientContext& ctx, ATSimulator& sim);
std::string FrameStatus(const ClientContext& ctx, ATSimulator& sim);

} // namespace ATBridge
