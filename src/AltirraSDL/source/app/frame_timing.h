// SDL frontend timing controls and run-ahead measurements.
#pragma once

#include <algorithm>
#include <cstdint>

struct ATUIState;

const char *ATTimingPresetLabel(const ATUIState& state);
void ATUIRenderTimingPreset(ATUIState& state, bool touch);
void ATUIRenderFrameTiming(ATUIState& state, bool touch);
bool ATTimingOnline();

// Compare work before Present with the frame budget. No VSync wait,
// software pacing or frame delay is charged to prediction. A lower
// effective depth is transient and never replaces the profile preference.
class ATRunAheadBudget {
public:
	void Configure(int limit, uint32_t game, uint64_t period) {
		if (limit == mLimit && game == mGame && period == mPeriod)
			return;
		*this = {};
		mDepth = mLimit = limit;
		mGame = game;
		mPeriod = period;
	}

	void Reset() { *this = {}; }
	int Depth() const { return mDepth; }
	int Limit() const { return mLimit; }
	uint64_t WorkNS() const { return mWork; }
	uint64_t PreviewNS() const { return mPreview; }
	uint64_t PeriodNS() const { return mPeriod; }

	void Observe(uint64_t work, uint64_t preview) {
		if (!mPeriod || !mLimit || !work)
			return;
		mWork = mWork ? (7 * mWork + work) / 8 : work;
		if (preview)
			mPreview = mPreview ? (7 * mPreview + preview) / 8 : preview;

		// Require repeated pressure. One shader compilation, GC stall or
		// window move must not lower the user's setting.
		if (work > mPeriod * 9 / 10) {
			// Don't let a single periodic stall prevent recovery forever.
			mSpare = std::max(0, mSpare - 15);
			if (mDepth && ++mOver >= 4) {
				--mDepth;
				mSpare = 0;
				mOver = 0;
				mPreview = 0;
			}
		} else {
			if (mOver)
				--mOver;
			// Probe one additional frame only after several seconds of
			// spare time. This also lets a suspended preview restart.
			if (mDepth < mLimit && work < mPeriod * 2 / 3) {
				if (++mSpare >= 180) {
					++mDepth;
					mSpare = 0;
					mPreview = 0;
				}
			} else {
				mSpare = std::max(0, mSpare - 4);
			}
		}
	}

private:
	uint32_t mGame = 0;
	int mDepth = 0, mLimit = 0;
	int mOver = 0, mSpare = 0;
	uint64_t mPeriod = 0, mWork = 0, mPreview = 0;
};

inline ATRunAheadBudget g_runAheadBudget;
