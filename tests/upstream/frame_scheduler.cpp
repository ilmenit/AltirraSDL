// The production browser scheduler, tested against a simulated refresh clock.
#include "browser_frame_scheduler.h"
#include "presentation_skip.h"
#include "frame_delay.h"
#include "frame_timing.h"
#include <cstdio>
#include <cstdlib>

static void Check(bool value, const char *message) {
	if (!value) {
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

static int CountFrames(double refresh, double rate) {
	ATBrowserFrameScheduler scheduler;
	const double period = 1.0 / (60.0 * rate);
	int frames = 0;
	for (int tick = 0; tick <= (int)(refresh * 10); ++tick) {
		scheduler.BeginTick(tick / refresh, period, false);
		while (scheduler.IsFrameDue()) {
			++frames;
			scheduler.OnFrameCompleted();
		}
	}
	return frames;
}

static void CheckPresentationSkip() {
	ATPresentationSkip skip;
	constexpr std::uint64_t frameNS = 20000000;
	constexpr double period = 0.020;
	std::uint64_t now = 0;
	for (int mode : {0, 1, 2, 3, 0, 3, 2, 4}) {
		for (int i = 0; i < 100; ++i) {
			now += frameNS;
			const bool expected = (mode == 2 || mode == 3) && i % mode != 0;
			Check(skip.ShouldSkip(mode, now, period) == expected,
				"Presentation cadence or live mode change incorrect");
		}
	}
	now += 1000000000;
	Check(!skip.ShouldSkip(2, now, period), "Skipped after suspension");
	Check(!skip.ShouldSkip(2, now, 0.016), "Skipped after rate change");

	// On a 25Hz browser display a pair of PAL frames may complete at
	// nearly the same instant. This is refresh jitter, not overload.
	for (int i = 0; i < 100; ++i) {
		now += 2 * frameNS;
		Check(!skip.ShouldSkip(1, now, period), "False lag on browser tick");
		Check(!skip.ShouldSkip(1, now, period), "Skipped browser catch-up");
	}

	int skipped = 0, consecutive = 0;
	for (int i = 0; i < 100; ++i) {
		now += frameNS * 5 / 4;
		if (skip.ShouldSkip(1, now, period)) {
			++skipped;
			Check(++consecutive <= 2, "Unbounded automatic skipping");
		} else {
			consecutive = 0;
		}
	}
	Check(skipped > 0, "Sustained overload did not reduce presentation");
	for (int i = 0; i < 100; ++i) {
		now += frameNS;
		const bool omit = skip.ShouldSkip(1, now, period);
		Check(i < 25 || !omit, "Full presentation rate did not recover");
	}
}

static void CheckFrameDelay() {
	ATFrameDelay delay;
	constexpr uint64_t ms = 1000000;
	constexpr uint64_t period = 16 * ms;
	uint64_t end = 0;
	auto present = [&](int limit, int blocking, int periods = 1) {
		end += period * periods;
		return delay.AfterPresent(limit, period, end - blocking * ms, end);
	};
	for (int i = 0; i < 60; ++i)
		Check(!present(10, 0), "Non-blocking display acquired delay");
	for (int i = 0; i < 32; ++i)
		Check(present(6, 5) <= 6 * ms, "Exceeded configured delay");
	Check(present(6, 5) == 6 * ms, "Unused VSync slack");
	Check(present(6, 5, 2) == 3 * ms, "Missed refresh did not reduce delay");
	Check(present(6, 1) < 3 * ms, "Low headroom did not reduce delay");
	Check(present(0, 5) == 0, "Disabled delay retained state");
	Check(present(15, 5) == 0, "Delay resumed without measurement");
	for (int i = 0; i < 64; ++i)
		Check(present(15, 5) <= 13 * ms, "No execution budget left");
	Check(!present(15, 5, 30), "Stale delay after suspend");
}

static void CheckPredictionBudget() {
	ATRunAheadBudget budget;
	budget.Configure(3, 1, 15000);
	budget.Observe(30000, 20000);
	budget.Observe(9000, 4000);
	Check(budget.Depth() == 3, "Single stall reduced prediction");
	for (int depth = 2; depth >= 0; --depth) {
		for (int i = 0; i < 4; ++i) {
			budget.Configure(3, 1, 15000);
			budget.Observe(14000, 8000);
		}
		Check(budget.Depth() == depth && budget.Limit() == 3,
			"Overload did not reduce effective depth only");
	}
	for (int i = 0; i < 300; ++i)
		budget.Observe(11000, 0);
	Check(!budget.Depth(), "Prediction resumed without headroom");
	for (int depth = 1; depth <= 3; ++depth) {
		for (int i = 0; i < 179; ++i)
			budget.Observe(6000, 2000);
		Check(budget.Depth() == depth - 1, "Early retry");
		budget.Observe(6000, 2000);
		Check(budget.Depth() == depth, "Failed to recover one level");
	}
	for (int i = 0; i < 4; ++i)
		budget.Observe(14000, 8000);
	for (int i = 0; i < 240; ++i)
		budget.Observe(i % 60 == 0 ? 16000 : 6000, 2000);
	Check(budget.Depth() == 3, "Periodic jitter prevented recovery");
	budget.Configure(2, 1, 15000);
	Check(budget.Depth() == 2 && !budget.WorkNS(), "Stale profile budget");
	budget.Observe(9000, 6000);
	budget.Configure(2, 2, 15000);
	Check(!budget.PreviewNS(), "Stale prediction after reset");
	budget.Observe(9000, 6000);
	budget.Configure(2, 2, 20000);
	Check(!budget.WorkNS(), "Stale measurement across video standards");
	budget.Configure(0, 2, 20000);
	budget.Observe(5000, 0);
	Check(!budget.Depth() && !budget.WorkNS(), "Disabled budget active");
}

int main() {
	CheckPredictionBudget();
	CheckFrameDelay();
	CheckPresentationSkip();
	for (double refresh : {30.0, 60.0, 120.0, 144.0}) {
		for (double rate : {0.01, 0.25, 0.37, 1.0, 2.0, 5.0, 8.0}) {
			const int expected = (int)std::round(600 * rate);
			Check(std::abs(CountFrames(refresh, rate) - expected) <= 1,
				"Requested speed is limited by browser refresh");
		}
	}
	ATBrowserFrameScheduler scheduler;
	scheduler.BeginTick(0, 0.01, false);
	scheduler.BeginTick(0.01, 0.01, false);
	Check(scheduler.IsFrameDue(), "First frame not due");
	// Emulation runs out of its time budget halfway through this frame.
	scheduler.OnBudgetExhausted();
	scheduler.BeginTick(0.011, 0.01, false);
	Check(scheduler.IsFrameDue(), "Partial frame charged twice");
	scheduler.OnFrameCompleted();
	Check(!scheduler.IsFrameDue(), "Completed partial frame charged incorrectly");
	scheduler.Suspend(10);
	scheduler.BeginTick(10.001, 0.01, false);
	Check(!scheduler.IsFrameDue(), "Pause accumulated a catch-up burst");
	scheduler.BeginTick(10.002, 1.0, false);
	Check(!scheduler.IsFrameDue(), "Speed change retained old pacing debt");
	scheduler.BeginTick(11.002, 1.0, true);
	Check(scheduler.IsFrameDue(), "Turbo still waits for wall-clock credit");
	scheduler.OnFrameCompleted();
	Check(scheduler.IsFrameDue(), "Turbo stopped after one frame");
	scheduler.BeginTick(11.003, 0.01, false);
	Check(!scheduler.IsFrameDue(), "Leaving turbo retained stale timing debt");
	scheduler.BeginTick(1000, 0.01, false);
	scheduler.OnBudgetExhausted();
	scheduler.OnFrameCompleted();
	Check(!scheduler.IsFrameDue(), "Budget limit retained an unbounded backlog");
}
