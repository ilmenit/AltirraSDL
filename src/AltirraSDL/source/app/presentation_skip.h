// AltirraSDL - optional presentation throttling for slower graphics devices.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Call once per completed emulated frame, including browser catch-up frames.
// The decision only affects the display consumer. Dropping frames in GTIA
// would also affect POKEY audio submission, light sensors and video taps.
class ATPresentationSkip {
public:
	// 0 = full rate, 1 = automatic, 2/3 = show every second/third frame.
	bool ShouldSkip(int mode, std::uint64_t nowNS, double period) {
		if (mode < 1 || mode > 3 || !std::isfinite(period) || period <= 0) {
			*this = {};
			return false;
		}

		const auto elapsed = nowNS - mLastTime;
		mLastTime = nowNS;
		if (mode != mMode || period != mPeriod || elapsed > 250000000) {
			// Start with a visible frame after a pause or settings change.
			mMode = mode;
			mPeriod = period;
			mSkipped = 0;
			mLag = 0;
			return false;
		}

		if (mode == 1) {
			// Integrate excess wall time in frame units. A full frame of
			// tolerance absorbs refresh quantization and ordinary jitter.
			// Decay old debt so a stall cannot permanently reduce the rate
			// on displays where each present waits for the next vblank.
			mLag = std::clamp(mLag * 0.97 + elapsed * 1e-9 / period - 1.0,
				0.0, 2.0);
			if (mLag <= 1.125 || mSkipped >= 2) {
				mSkipped = 0;
				return false;
			}
		} else if (mSkipped >= mode - 1) {
			mSkipped = 0;
			return false;
		}

		++mSkipped;
		return true;
	}

private:
	std::uint64_t mLastTime = 0;
	double mPeriod = 0;
	double mLag = 0;
	int mMode = 0;
	int mSkipped = 0;
};
