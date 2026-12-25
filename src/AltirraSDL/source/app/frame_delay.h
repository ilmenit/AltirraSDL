// SDL frontend. All times are monotonic nanoseconds.
#pragma once
#include <algorithm>
#include <cstdint>

class ATFrameDelay {
public:
	// Schedule from a confirmed, blocking present. A driver may accept
	// VSync but return immediately (compositor, mailbox, software backend).
	// Never add a second full wait to software pacing in that case.
	uint64_t AfterPresent(int maxMs, uint64_t period, uint64_t start,
		uint64_t end) {
		constexpr uint64_t ms = 1000000;
		if (maxMs <= 0 || period < 4 * ms || end < start || !mLastEnd
			|| end <= mLastEnd || end - mLastEnd > 3 * period) {
			mLastEnd = maxMs > 0 ? end : 0;
			mDelay = 0;
			return 0;
		}

		const uint64_t elapsed = end - mLastEnd;
		mLastEnd = end;
		const uint64_t limit = std::min(maxMs * ms, period - 3 * ms);
		// Leave at least 2ms for scheduling jitter. Back off quickly
		// on missed refreshes, recover by at most 0.25ms per frame.
		if (elapsed > period * 5 / 4 || elapsed < period * 3 / 4)
			mDelay /= 2;
		else if (end - start < 2 * ms)
			mDelay = mDelay > ms ? mDelay - ms : 0;
		else if (end - start >= 3 * ms)
			mDelay += ms / 4;
		mDelay = std::min(limit, mDelay);
		return mDelay;
	}

private:
	uint64_t mLastEnd = 0;
	uint64_t mDelay = 0;
};
