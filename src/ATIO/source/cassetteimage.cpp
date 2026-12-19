//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2008-2024 Avery Lee
//
//	This program is free software; you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation; either version 2 of the License, or
//	(at your option) any later version.
//
//	This program is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License along
//	with this program. If not, see <http://www.gnu.org/licenses/>.

#include <stdafx.h>
#include <vd2/system/binary.h>
#include <vd2/system/bitmath.h>
#include <vd2/system/constexpr.h>
#include <vd2/system/cpuaccel.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/filesys.h>
#include <vd2/system/math.h>
#include <vd2/system/refcount.h>
#include <vd2/system/vdstl_vectorview.h>
#include <vd2/system/zip.h>
#include <at/atcore/audiosource.h>
#include <at/atcore/configvar.h>
#include <at/atcore/progress.h>
#include <at/atcore/vfs.h>
#include <at/atio/audioreader.h>
#include <at/atio/audioutils.h>
#include <at/atio/cassetteaudiofilters.h>
#include <at/atio/cassetteblock.h>
#include <at/atio/cassettedecoder.h>
#include <at/atio/cassetteimage.h>
#include <at/atio/tapepiecetable.h>
#include <at/atio/wav.h>
#include <at/atcore/enumparseimpl.h>
#include <at/atcore/logging.h>

#if VD_CPU_X86 || VD_CPU_X64
#include <emmintrin.h>
#elif VD_CPU_ARM64
#include <arm_neon.h>
#endif

ATConfigVarBool g_ATCVTapeFLACVerifyMD5("tape.flac.verify_md5", false);

ATLogChannel g_ATLCCasImage(false, false, "CASIMAGE", "Cassette image processing");

AT_DEFINE_ENUM_TABLE_BEGIN(ATCassetteTurboDecodeAlgorithm)
	{ ATCassetteTurboDecodeAlgorithm::SlopeNoFilter, "slopeNoFilter" },
	{ ATCassetteTurboDecodeAlgorithm::SlopeFilter, "slopeFilter" },
	{ ATCassetteTurboDecodeAlgorithm::PeakFilter, "peakFilter" },
	{ ATCassetteTurboDecodeAlgorithm::PeakFilterBalanceLoHi, "peakLoHi" },
	{ ATCassetteTurboDecodeAlgorithm::PeakFilterBalanceHiLo, "peakHiLo" }
AT_DEFINE_ENUM_TABLE_END(ATCassetteTurboDecodeAlgorithm, ATCassetteTurboDecodeAlgorithm::PeakFilter)

///////////////////////////////////////////////////////////////////////////////

class ATCassetteTooLongException : public MyError {
public:
	ATCassetteTooLongException() : MyError("Tape too long (exceeds 7 hours).") {}
};

////////////////////////////////////////////////////////////////////////////////

void ATTapeSlidingWindowCursor::Update(IATCassetteImage& image, uint32 pos) {
	// Approximate limit to prevent forward searches from being too expensive within a single
	// tick, i.e. suddenly scan 40 seconds of FSK-encoded tape. This doesn't need to be precise.
	static constexpr uint32 kSearchLimit = 10000;

	const auto getExtBitSum = [](IATCassetteImage& image, uint32 pos, uint32 offset, uint32 window, bool bypassFSK) -> uint32 {
		uint32 preroll = 0;

		if (pos < offset) {
			preroll = offset - pos;
			pos = offset;
		}

		return preroll + image.GetBitSum(pos - offset, window - preroll, bypassFSK);
	};

#ifdef _DEBUG
	VDASSERT(pos >= mCurrentPos);
#endif

	while (pos >= mNextTransition) {
		// check if we need to initialize state after a seek
		if (!mNextTransition) {
			const uint32 headOffset = mWindow - mOffset;

			// initialize head cursor
			mHeadCursor.mCurrentValue = image.GetBit(pos + headOffset, mbFSKBypass);

			const auto nextHead = image.FindNextBit(pos + headOffset + 1, pos + kSearchLimit, !mHeadCursor.mCurrentValue, mbFSKBypass);
			VDASSERT(nextHead.mPos >= headOffset);
			mHeadCursor.mNextTransition = nextHead.mPos - headOffset;
			mHeadCursor.mNextValue = nextHead.mBit;

			// initialize tail cursor -- this may be before the start, in which case we must assume it is mark tone
			mTailCursor.mCurrentValue = pos < mOffset || image.GetBit(pos - mOffset, mbFSKBypass);

			const auto nextTail = image.FindNextBit(std::max(pos, mOffset) - mOffset, pos + kSearchLimit, !mTailCursor.mCurrentValue, mbFSKBypass);
			mTailCursor.mNextTransition = nextTail.mPos + mOffset;
			mTailCursor.mNextValue = nextTail.mBit;

			// initialize decoding state -- just use a simple threshold to start
			mNextCount = getExtBitSum(image, pos, mOffset, mWindow, mbFSKBypass);
			mCurrentValue = mNextCount >= (mWindow >> 1);
			mNextTransition = pos;

			VDASSERT(mHeadCursor.mNextTransition >= pos);
			VDASSERT(mTailCursor.mNextTransition >= pos);
		}

		// assert that sum is still correct
		[[maybe_unused]] uint32 chk;
		VDASSERT(((chk = getExtBitSum(image, mNextTransition, mOffset, mWindow, mbFSKBypass)), mNextCount == chk));

		// flip decoded bit state if we crossed one of the thresholds
		if (mNextCount < mThresholdLo)
			mCurrentValue = false;
		else if (mNextCount > mThresholdHi)
			mCurrentValue = true;

		// update next cursor if it has hit a transition
		if (mNextTransition == mHeadCursor.mNextTransition) {
			mHeadCursor.mCurrentValue = mHeadCursor.mNextValue;
			VDASSERT(image.GetBit(mNextTransition + mWindow - mOffset, mbFSKBypass) == mHeadCursor.mCurrentValue);

			const auto nextHead = image.FindNextBit(mNextTransition + mWindow - mOffset + 1, mNextTransition + kSearchLimit, !mHeadCursor.mCurrentValue, mbFSKBypass);
			VDASSERT(nextHead.mPos >= mWindow - mOffset);
			mHeadCursor.mNextTransition = nextHead.mPos - mWindow + mOffset;
			mHeadCursor.mNextValue = nextHead.mBit;

			VDASSERT(image.GetBit(nextHead.mPos, mbFSKBypass) == mHeadCursor.mNextValue);
		} else {
			VDASSERT(mNextTransition < mHeadCursor.mNextTransition);
		}

		// update tail cursor if it has hit a transition
		if (mNextTransition == mTailCursor.mNextTransition) {
			mTailCursor.mCurrentValue = mTailCursor.mNextValue;
			VDASSERT(image.GetBit(mNextTransition - mOffset, mbFSKBypass) == mTailCursor.mCurrentValue);

			const auto nextTail = image.FindNextBit(mNextTransition - mOffset + 1, mNextTransition + kSearchLimit, !mTailCursor.mCurrentValue, mbFSKBypass);
			mTailCursor.mNextTransition = nextTail.mPos + mOffset;

			// clamp to avoid rolling around if we got +inf
			if (mTailCursor.mNextTransition < nextTail.mPos)
				mTailCursor.mNextTransition = ~UINT32_C(0);

			mTailCursor.mNextValue = nextTail.mBit;

			VDASSERT(image.GetBit(nextTail.mPos, mbFSKBypass) == mTailCursor.mNextValue);
		} else {
			VDASSERT(mNextTransition < mTailCursor.mNextTransition);
		}

		// compute current slope and how far we can project until either the head or tail changes polarity
		const sint32 slope = (mHeadCursor.mCurrentValue ? 1 : 0) - (mTailCursor.mCurrentValue ? 1 : 0);
		uint32 dist = std::min(mHeadCursor.mNextTransition, mTailCursor.mNextTransition) - mNextTransition;

		// check if the current projection would cross a threshold and truncate it
		// if so
		if (mCurrentValue) {
			if (slope < 0 && mNextCount >= mThresholdLo)
				dist = std::min(dist, mNextCount - mThresholdLo + 1);
		} else {
			if (slope > 0 && mNextCount <= mThresholdHi)
				dist = std::min(dist, mThresholdHi - mNextCount + 1);
		}

		// project forward to next transition point
		VDASSERT(dist <= ~mNextTransition);
		mNextTransition += dist;

		mNextCount += (uint32)slope * dist;
		VDASSERT(mNextCount <= mWindow);

		// assert that sum is correct after transition
		[[maybe_unused]] uint32 chk2;
		VDASSERT(((chk2 = getExtBitSum(image, mNextTransition, mOffset, mWindow, mbFSKBypass)) == mNextCount));
	}

	[[maybe_unused]] uint32 chk3;
	VDASSERT(((chk3 = getExtBitSum(image, pos, mOffset, mWindow, mbFSKBypass)), (mCurrentValue ? chk3 >= mThresholdLo : chk3 <= mThresholdHi)));

#if _DEBUG
	mCurrentPos = pos;
#endif
}

bool ATTapeSlidingWindowCursor::GetBit(IATCassetteImage& image, uint32 pos) {
	Update(image, pos);

	return mCurrentValue;
}

ATTapeBitSumNextInfo ATTapeSlidingWindowCursor::GetBitSumAndNext(IATCassetteImage& image, uint32 pos, uint32 end) {
	VDASSERT(pos <= end);
	Update(image, pos);

	if (pos >= end)
		return ATTapeBitSumNextInfo { 0, mCurrentValue };

	uint32 sum = 0;
	for(;;) {
		if (mNextTransition >= end) {
			if (mCurrentValue)
				sum += end - pos;

			Update(image, end);
			return ATTapeBitSumNextInfo { sum, mCurrentValue };
		}

		if (mCurrentValue)
			sum += mNextTransition - pos;

		pos = mNextTransition;
		Update(image, pos);
	}
}

ATTapeNextBitInfo ATTapeSlidingWindowCursor::FindNext(IATCassetteImage& image, uint32 pos, bool polarity, uint32 limit) {
	VDASSERT(pos <= limit);

	for(;;) {
		Update(image, pos);

		if (mCurrentValue == polarity)
			return ATTapeNextBitInfo { pos, polarity };

		pos = mNextTransition;
		if (pos > limit)
			return ATTapeNextBitInfo { limit + 1, mCurrentValue };
	}
}

////////////////////////////////////////////////////////////////////////////////

class ATTapeImageClip final : public vdrefcounted<IATTapeImageClip> {
	ATTapeImageClip(const ATTapeImageClip&) = delete;
	ATTapeImageClip& operator=(const ATTapeImageClip&) = delete;
public:
	ATTapeImageClip() = default;

	uint32 GetLength() const override { return mDataSpans.mLength; }

	ATTapePieceList mDataSpans;
	ATTapePieceList mAudioSpans;
	bool mbHasAudioSpans = false;
};

///////////////////////////////////////////////////////////////////////////////

class ATCassetteImage final : public vdrefcounted<IATCassetteImage> {
public:
	ATCassetteImage();
	~ATCassetteImage();
	
	void *AsInterface(uint32 id) override;

	ATImageType GetImageType() const override { return kATImageType_Tape; }
	std::optional<uint32> GetImageFileCRC() const override { return mbImageChecksumsValid ? std::optional(mImageFileCRC) : std::nullopt; }
	std::optional<ATChecksumSHA256> GetImageFileSHA256() const override { return mbImageChecksumsValid ? std::optional(mImageFileSHA256) : std::nullopt; }

	uint32 GetDataLength() const override { return mDataTrack.mLength; }
	uint32 GetAudioLength() const override { return (mbAudioCreated ? mAudioTrack : mDataTrack).mLength; }

	bool IsAudioPresent() const override { return mbAudioPresent; }
	bool IsLoadedFromPairedImages() const override { return mbLoadedFromPairedImages; }

	bool GetBit(uint32 pos, uint32 averagingPeriod, uint32 threshold, bool prevBit, bool bypassFSK) const override;
	bool GetBit(uint32 pos, bool bypassFSK) const override;

	uint32 GetBitSum(uint32 pos, uint32 averagingPeriod, bool bypassFSK) const override;
	NextBitInfo FindNextBit(uint32 pos, uint32 limit, bool level, bool bypassFSK) const override;

	TransitionInfo GetTransitionInfo(uint32 pos, uint32 n, bool bypassFSK) const override;

	void ReadPeakMap(float t0, float dt, uint32 n, float *data, float *audio) override;
	void AccumulateAudio(float *&dst, uint32& posSample, uint32& posCycle, uint32 n, float volume) const override;

	ATCassetteRegionInfo GetRegionInfo(uint32 pos) const override;

	void WriteBlankData(ATCassetteWriteCursor& cursor, uint32 len, bool insert) override;
	void WriteStdData(ATCassetteWriteCursor& cursor, uint8 byte, uint32 cyclesPerHalfBit, bool insert) override;
	void WritePulse(ATCassetteWriteCursor& cursor, bool polarity, uint32 samples, bool insert, bool fsk) override;

	uint32 EstimateWriteStdData(ATCassetteWriteCursor& cursor, uint32 numBytes, uint32 baudRate) const override;

	uint32 InsertRange(uint32 start, const IATTapeImageClip& clip) override;
	uint32 ReplaceRange(uint32 start, const IATTapeImageClip& clip0) override;
	void DeleteRange(uint32 start, uint32 end) override;
	vdrefptr<IATTapeImageClip> CopyRange(uint32 start, uint32 len) override;

	uint32 GetWaveformLength() const override;
	uint32 ReadWaveform(float *dst, uint32 pos, uint32 len, bool direct) const override;
	MinMax ReadWaveformMinMax(uint32 pos, uint32 len, bool direct) const override;

	bool HasCASIncompatibleStdBlocks() const override;

	void InitNew();
	void Load(IVDRandomAccessStream& file, const wchar_t *origNameOpt, IVDRandomAccessStream *afile, const ATCassetteLoadContext& ctx);
	void SaveCAS(IVDRandomAccessStream& file);
	void SaveWAV(IVDRandomAccessStream& file);

	void CombineAudioFrom(ATCassetteImage& audioTrack);

protected:
	typedef ATTapeImageSpan SortedBlock;

	enum class RawImageFormat : uint8 {
		None,
		Cas,
		Wav,
		Flac,
		Vorbis
	};

	void ParseWAVE(IVDRandomAccessStream& file, IVDRandomAccessStream *afile, ATCassetteTurboDecodeAlgorithm directDecodeAlgorithm, RawImageFormat rawFormat,
		bool storeWaveform,
		bool audioOnly,
		bool fskSpeedCompensation,
		bool crosstalkCancellation);
	void ParseCAS(IVDRandomAccessStream& file);
	void UpdatePeakMaps();
	void RefreshPeaksFromData(uint32 startSample, uint32 endSample);
	void RefreshPeaksFromAudio(uint32 startSample, uint32 endSample);
	void ValidatePeakMaps();
	void InvalidatePeakMaps();
	void InvalidatePeaksInRangeEnd(uint32 startSample, uint32 endSample);
	void InvalidatePeaksInRangeLen(uint32 startSample, uint32 len);
	void InvalidatePeaksStartingAt(uint32 startSample);
	void InvalidateSignatures();
	void CreateAudioTrack();

	ATTapePieceTable mDataTrack;
	ATTapePieceTable mAudioTrack;

	bool mbAudioCreated = false;		// audio track has been created (v.s. reusing data track)
	bool mbAudioPresent = false;		// audio track actually came from audio (stereo WAV)

	vdfastvector<uint8> mPeakMaps[2];
	vdfastvector<uint8> mWaveforms[2];

	uint32 mPeakDirtyStart = ~(uint32)0;
	uint32 mPeakDirtyEnd = 0;

	uint32 mImageFileCRC {};
	ATChecksumSHA256 mImageFileSHA256 {};
	bool mbImageChecksumsValid = false;
	bool mbLoadedFromPairedImages = false;

	static constexpr int kDataSamplesPerPeakSample = 1024;
	static constexpr float kPeakSamplesPerSecond = kATCassetteDataSampleRate / (float)kDataSamplesPerPeakSample;
	static constexpr float kSecondsPerPeakSample = (float)kDataSamplesPerPeakSample / kATCassetteDataSampleRate;
};

ATCassetteImage::ATCassetteImage() {
}

ATCassetteImage::~ATCassetteImage() {
}

void *ATCassetteImage::AsInterface(uint32 id) {
	switch(id) {
		case IATCassetteImage::kTypeID: return static_cast<IATCassetteImage *>(this);
	}

	return nullptr;
}

uint32 ATCassetteImage::GetBitSum(uint32 pos, uint32 len, bool bypassFSK) const {
	if (!len)
		return 0;

	if (pos >= mDataTrack.mLength)
		return len;

	uint32 idx = mDataTrack.FindSpan(pos);
	const auto *p = &mDataTrack.mSpans[idx];
	if (!p->mpImageBlock)
		return len;

	uint32 sum = 0;
	uint32 offset = pos - p->mStart;
	for(auto *p = &mDataTrack.mSpans[idx]; p->mpImageBlock; ++p) {
		uint32 sectionLen = p[1].mStart - pos;

		if (sectionLen > len)
			sectionLen = len;

		sum += p->mpImageBlock->GetBitSum(offset + p->mOffset, sectionLen, bypassFSK);

		len -= sectionLen;
		if (!len)
			break;

		offset = 0;
		pos += sectionLen;
	}

	return sum + len;
}

bool ATCassetteImage::GetBit(uint32 pos, uint32 averagingPeriod, uint32 threshold, bool prevBit, bool bypassFSK) const {
	uint32 sum = GetBitSum(pos, averagingPeriod, bypassFSK);

	if (sum < threshold)
		return false;
	else if (sum > averagingPeriod - threshold)
		return true;
	else
		return prevBit;
}

bool ATCassetteImage::GetBit(uint32 pos, bool bypassFSK) const {
	if (pos >= mDataTrack.mLength)
		return true;

	uint32 idx = mDataTrack.FindSpan(pos);
	const auto *p = &mDataTrack.mSpans[idx];
	if (!p->mpImageBlock)
		return true;

	uint32 offset = pos - p->mStart;
	for(; p->mpImageBlock; ++p) {
		uint32 sectionLen = p[1].mStart - pos;

		if (sectionLen)
			return p->mpImageBlock->GetBitSum(offset + p->mOffset, 1, bypassFSK) > 0;

		offset = 0;
	}

	return true;
}

ATCassetteImage::NextBitInfo ATCassetteImage::FindNextBit(uint32 pos, uint32 limit, bool level, bool bypassFSK) const {
	if (pos >= mDataTrack.mLength)
		return { level ? pos : UINT32_C(0) - 1, true };

	int idx = mDataTrack.FindSpan(pos);
	const auto *p = &mDataTrack.mSpans[idx];
	if (!p->mpImageBlock)
		return { level ? pos : UINT32_C(0) - 1, true };

	for(const auto *p = &mDataTrack.mSpans[idx]; p->mpImageBlock; ++p) {
		uint32 sectionEnd = p[1].mStart;
		uint32 sectionOffset = p->mOffset - p->mStart;
		ATCassetteImageBlock& imageBlock = *p->mpImageBlock;

		if (pos < sectionEnd) {
			const uint32 searchLimit = std::min(limit, sectionEnd - 1) + 1;

			const auto findResult = imageBlock.FindBit(pos + sectionOffset, searchLimit + sectionOffset, level, bypassFSK);
			const uint32 foundPos = findResult.mPos - sectionOffset;

			if (findResult.mFound && findResult.mPos < searchLimit + sectionOffset) {
				VDASSERT(GetBit(foundPos, bypassFSK) == level);
				return { foundPos, level };
			}

			if (searchLimit < sectionEnd) {
				VDASSERT(GetBit(pos, bypassFSK) == !level);

				return { searchLimit, !level };
			}

			pos = sectionEnd;
		}
	}

	// after end of tape is all mark bits
	return { level ? mDataTrack.mLength : UINT32_C(0) - 1, true };
}

ATCassetteImage::TransitionInfo ATCassetteImage::GetTransitionInfo(uint32 pos, uint32 n0, bool bypassFSK) const {
	if (pos > mDataTrack.mLength)
		return TransitionInfo { 0, 0, n0 };

	const bool polarity0 = !pos || GetBit(pos - 1, bypassFSK);
	if (pos >= mDataTrack.mLength)
		return TransitionInfo { polarity0 ? 0U : 1U, 0, polarity0 ? n0 : n0-1 };

	bool polarity = polarity0;

	uint32 idx = mDataTrack.FindSpan(pos);
	const auto *p = &mDataTrack.mSpans[idx];
	uint32 xsum = 0;
	uint32 msum = 0;
	uint32 offset = pos - p->mStart;
	
	uint32 n = n0;
	for(;;) {
		if (!p->mpImageBlock)
			break;

		uint32 sectionLen = p[1].mStart - pos;

		if (sectionLen > n)
			sectionLen = n;

		uint32 xcount = 0, mcount = 0;
		p->mpImageBlock->GetTransitionCounts(offset + p->mOffset, sectionLen, polarity, bypassFSK, xcount, mcount);

		if (xcount & 1)
			polarity = !polarity;

		xsum += xcount;
		msum += mcount;

		n -= sectionLen;
		if (!n)
			break;

		offset = 0;
		pos += sectionLen;
		++p;
	}

	if (n && !polarity)
		++xsum;

	msum += n;

	// Okay, now for the tricky part.
	//
	// We need the mark/space counts where a transition _didn't_ occur. This
	// info isn't immediately available but we can deduce it from the initial
	// polarity and the number of transitions. If the incoming polarity was
	// a mark (1), then we have one more space-on-transition if the xsum is
	// odd, and if incoming polarity was space (0), then one more mark in
	// that case.

	TransitionInfo ti {
		.mTransitionBits = xsum,
		.mSpaceBits = n0 - msum,
		.mMarkBits = msum
	};

	ti.mMarkBits -= (xsum + (polarity0 ? 0 : 1)) >> 1;
	ti.mSpaceBits -= (xsum + (polarity0 ? 1 : 0)) >> 1;

	VDASSERT(ti.mMarkBits <= UINT32_C(0x80000000));
	VDASSERT(ti.mSpaceBits <= UINT32_C(0x80000000));

	return ti;
}

void ATCassetteImage::ReadPeakMap(float t0, float dt, uint32 n, float *data, float *audio) {
	UpdatePeakMaps();

	const auto& dataPeakMap = mPeakMaps[0];
	const auto& audioPeakMap = mbAudioCreated ? mPeakMaps[1] : mPeakMaps[0];

	const size_t limit = std::min(dataPeakMap.size(), audioPeakMap.size()) >> 1;

	if (!limit) {
		memset(data, 0, sizeof(float)*n*2);
		memset(audio, 0, sizeof(float)*n*2);
		return;
	}

	float x0 = t0 * kPeakSamplesPerSecond;
	float dx = dt * kPeakSamplesPerSecond;

	const auto *peakMap0 = dataPeakMap.data();
	const auto *peakMap1 = audioPeakMap.data();

	while(n--) {
		float x1 = x0 + dx;
		sint32 ix0 = VDCeilToInt(x0 - 0.5f);
		sint32 ix1 = VDCeilToInt(x1 - 0.5f);
		x0 = x1;

		if ((uint32)ix0 >= limit)
			ix0 = (ix0 < 0) ? 0 : (sint32)(limit-1);

		if ((uint32)ix1 >= limit)
			ix1 = (sint32)limit;

		ix0 *= 2;
		ix1 *= 2;

		uint8 minR = peakMap0[ix0];
		uint8 maxR = peakMap0[ix0+1];
		uint8 minL = peakMap1[ix0];
		uint8 maxL = peakMap1[ix0+1];

		for(sint32 ix = ix0 + 2; ix < ix1; ix += 2) {
			const uint8 vMinR = peakMap0[ix];
			const uint8 vMaxR = peakMap0[ix+1];
			const uint8 vMinL = peakMap1[ix];
			const uint8 vMaxL = peakMap1[ix+1];

			if (minR > vMinR) minR = vMinR;
			if (maxR < vMaxR) maxR = vMaxR;
			if (minL > vMinL) minL = vMinL;
			if (maxL < vMaxL) maxL = vMaxL;
		}

		*data++  = ((float)minR - 128.0f) / 127.0f;
		*data++  = ((float)maxR - 128.0f) / 127.0f;
		*audio++ = ((float)minL - 128.0f) / 127.0f;
		*audio++ = ((float)maxL - 128.0f) / 127.0f;
	}
}

void ATCassetteImage::AccumulateAudio(float *&dst, uint32& posSample, uint32& posCycle, uint32 n, float volume) const {
	if (!n)
		return;

	const auto& track = mbAudioCreated ? mAudioTrack : mDataTrack;
	const SortedBlock *p = &track.mSpans[track.FindSpan(posSample)];
	
	VDASSERT(posSample >= p->mStart);
	VDASSERT(!p->mpImageBlock || posSample <= p[1].mStart);

	// Cassette blocks require volume in terms of signed samples instead of normalized
	// samples, so adjust volume here.
	const float sampleVolume = (float)volume / 127.0f;

	while(n && p->mpImageBlock) {
		const uint32 audioSampleLimit = ((p[1].mStart - posSample) * kATCassetteCyclesPerAudioSample - posCycle + kATCyclesPerSyncSample - 1) / kATCyclesPerSyncSample;

		posSample -= p->mStart;
		posSample += p->mOffset;
		VDASSERT(posSample < UINT32_C(0x80000000));

		// check if we need to clip
		uint32 tc = n;
		if (tc > audioSampleLimit)
			tc = audioSampleLimit;

		n -= p->mpImageBlock->AccumulateAudio(dst, posSample, posCycle, tc, sampleVolume);

		posSample -= p->mOffset;
		posSample += p->mStart;
		++p;

		VDASSERT(!n || posSample >= p->mStart);
	}
}

ATCassetteRegionInfo ATCassetteImage::GetRegionInfo(uint32 pos) const {
	if (pos >= mDataTrack.mLength)
		return ATCassetteRegionInfo { ATCassetteRegionType::Mark, pos, 1 };

	uint32 blockIdx = mDataTrack.FindSpan(pos);

	const SortedBlock& blockInfo = mDataTrack.mSpans[blockIdx];

	ATCassetteRegionInfo regionInfo;
	regionInfo.mRegionStart = blockInfo.mStart;
	regionInfo.mRegionLen = mDataTrack.mSpans[blockIdx + 1].mStart - blockInfo.mStart;

	switch(blockInfo.mpImageBlock->GetBlockType()) {
		case kATCassetteImageBlockType_Blank:
		default:
			regionInfo.mRegionType = ATCassetteRegionType::Mark;
			break;

		case kATCassetteImageBlockType_Std:
			regionInfo.mRegionType = ATCassetteRegionType::DecodedData;
			break;

		case kATCassetteImageBlockType_FSK:
			regionInfo.mRegionType = ATCassetteRegionType::Raw;
			break;
	}

	return regionInfo;
}

void ATCassetteImage::WriteBlankData(ATCassetteWriteCursor& cursor, uint32 len, bool insert) {
	const uint32 basePos = cursor.mPosition;
	auto acursor = cursor;

	mDataTrack.WriteBlankData(cursor, len, insert);

	if (mbAudioCreated)
		mAudioTrack.WriteBlankData(acursor, len, insert);

	if (insert)
		InvalidatePeaksStartingAt(basePos);
	else
		InvalidatePeaksInRangeLen(basePos, len);

	InvalidateSignatures();
}

void ATCassetteImage::WriteStdData(ATCassetteWriteCursor& cursor, uint8 byte, uint32 baudRate, bool insert) {
	if (!baudRate)
		return;
	
	const uint32 basePos = cursor.mPosition;
	auto acursor = cursor;

	mDataTrack.WriteStdData(cursor, &byte, 1, baudRate, insert);

	if (mbAudioCreated)
		mAudioTrack.WriteStdData(acursor, &byte, 1, baudRate, insert);

	if (insert)
		InvalidatePeaksStartingAt(basePos);
	else
		InvalidatePeaksInRangeEnd(basePos, cursor.mPosition);

	InvalidateSignatures();
}

void ATCassetteImage::WritePulse(ATCassetteWriteCursor& cursor, bool polarity, uint32 samples, bool insert, bool fsk) {
	const ATTapePieceTable::Pulse pulse { polarity, samples };

	const uint32 basePos = cursor.mPosition;
	auto acursor = cursor;

	mDataTrack.WritePulses(cursor, &pulse, 1, samples, insert, fsk);

	if (mbAudioCreated)
		mAudioTrack.WritePulses(acursor, &pulse, 1, samples, insert, fsk);

	if (insert)
		InvalidatePeaksStartingAt(basePos);
	else
		InvalidatePeaksInRangeLen(basePos, samples);

	// clear checksums as we just modified the tape
	InvalidateSignatures();
}

uint32 ATCassetteImage::EstimateWriteStdData(ATCassetteWriteCursor& cursor, uint32 numBytes, uint32 baudRate) const {
	if (!baudRate)
		return cursor.mPosition;
	
	return mDataTrack.EstimateWriteStdData(cursor, numBytes, baudRate);
}

uint32 ATCassetteImage::InsertRange(uint32 start, const IATTapeImageClip& clip0) {
	const ATTapeImageClip& clip = static_cast<const ATTapeImageClip&>(clip0);

	const auto afterPos = mDataTrack.InsertRange(start, clip.mDataSpans);

	if (clip.mbHasAudioSpans || mbAudioCreated) {
		CreateAudioTrack();
		mAudioTrack.InsertRange(start, clip.mAudioSpans);
	}

	InvalidatePeaksStartingAt(start);
	InvalidateSignatures();

	return afterPos;
}

uint32 ATCassetteImage::ReplaceRange(uint32 start, const IATTapeImageClip& clip0) {
	const ATTapeImageClip& clip = static_cast<const ATTapeImageClip&>(clip0);

	const auto afterPos = mDataTrack.ReplaceRange(start, clip.mDataSpans);

	if (clip.mbHasAudioSpans || mbAudioCreated) {
		CreateAudioTrack();
		mAudioTrack.ReplaceRange(start, clip.mAudioSpans);
	}

	InvalidatePeaksInRangeLen(start, clip.GetLength());
	InvalidateSignatures();

	return afterPos;
}

void ATCassetteImage::DeleteRange(uint32 start, uint32 end) {
	mDataTrack.DeleteRange(start, end);

	if (mbAudioCreated)
		mAudioTrack.DeleteRange(start, end);

	InvalidatePeaksStartingAt(start);
	InvalidateSignatures();
}

vdrefptr<IATTapeImageClip> ATCassetteImage::CopyRange(uint32 start, uint32 len) {
	vdrefptr clip { new ATTapeImageClip };

	mDataTrack.CopyRange(start, len, clip->mDataSpans);

	if (mbAudioCreated) {
		clip->mbHasAudioSpans = true;
		mAudioTrack.CopyRange(start, len, clip->mAudioSpans);
	}

	return static_cast<vdrefptr<IATTapeImageClip>>(clip);
}

uint32 ATCassetteImage::GetWaveformLength() const {
	return (uint32)mWaveforms[0].size();
}

uint32 ATCassetteImage::ReadWaveform(float *dst0, uint32 pos, uint32 len, bool direct) const {
	const auto& wf = mWaveforms[direct ? 1 : 0];
	const uint32 wflen = (uint32)wf.size();

	if (pos >= wflen)
		return 0;

	len = std::min<uint32>(len, wflen - pos);

	const uint8 *VDRESTRICT src = &wf[pos];
	float *VDRESTRICT dst = dst0;

	for(size_t i = 0; i < len; ++i) {
		dst[i] = kATDecodeModifiedALawTable.v[src[i]];
	}

	return len;
}

ATCassetteImage::MinMax ATCassetteImage::ReadWaveformMinMax(uint32 pos, uint32 len, bool direct) const {
	const auto& wf = mWaveforms[direct ? 1 : 0];
	const uint32 n = (uint32)wf.size();

	if (pos >= n || !len)
		return MinMax{};

	if (len > n - pos)
		len = n - pos;

	uint8 mn = 255;
	uint8 mx = 0;

	const uint8 *VDRESTRICT src = &wf[pos];
	for(uint32 i = 0; i < len; ++i) {
		uint8 v = src[i];

		if (mn > v)
			mn = v;

		if (mx < v)
			mx = v;
	}

	return MinMax{kATDecodeModifiedALawTable.v[mn], kATDecodeModifiedALawTable.v[mx]};
}

bool ATCassetteImage::HasCASIncompatibleStdBlocks() const {
	for(const auto& span : mDataTrack.mSpans) {
		if (span.mpImageBlock && span.mBlockType == kATCassetteImageBlockType_Std) {
			if (span.mOffset)
				return true;

			auto& std = static_cast<ATCassetteImageDataBlockStd&>(*span.mpImageBlock);
			if ((&span)[1].mStart - span.mStart != std.GetDataSampleCount())
				return true;
		}
	}

	return false;
}

void ATCassetteImage::InitNew() {
	mDataTrack.Clear();
	mAudioTrack.Clear();
	mbAudioCreated = false;
}

void ATCassetteImage::Load(IVDRandomAccessStream& file, const wchar_t *origNameOpt, IVDRandomAccessStream *afile, const ATCassetteLoadContext& ctx) {
	uint32 basehdr;
	if (file.ReadData(&basehdr, 4) != 4)
		basehdr = 0;

	file.Seek(0);

	InitNew();

	const uint32 baseid = VDFromLE32(basehdr);
	RawImageFormat detectedFormat = RawImageFormat::None;

	if (baseid == VDMAKEFOURCC('R', 'I', 'F', 'F'))
		detectedFormat = RawImageFormat::Wav;
	else if (baseid == VDMAKEFOURCC('f', 'L', 'a', 'C'))
		detectedFormat = RawImageFormat::Flac;
	else if (baseid == VDMAKEFOURCC('O', 'g', 'g', 'S'))
		detectedFormat = RawImageFormat::Vorbis;
	else if (baseid == VDMAKEFOURCC('F', 'U', 'J', 'I'))
		detectedFormat = RawImageFormat::Cas;

	if (detectedFormat == RawImageFormat::None)
		throw VDException(L"%ls is not in a recognizable Atari cassette format.", origNameOpt ? origNameOpt : file.GetNameForError());

	// check if we require a specific format
	switch(ctx.mTrackLoadMode) {
		case ATCassetteTrackLoadMode::RequireCASOnly:
			if (detectedFormat != RawImageFormat::Cas)
				throw VDException(L"%ls could not be loaded as a paired tape data track as it is not in CAS format.", origNameOpt ? origNameOpt : file.GetNameForError());
			break;

		case ATCassetteTrackLoadMode::RequireVorbisOnly:
			if (detectedFormat != RawImageFormat::Vorbis)
				throw VDException(L"%ls could not be loaded as a paired tape audio track as it is not in Ogg Vorbis format.", origNameOpt ? origNameOpt : file.GetNameForError());
			break;

		default:
			break;
	}

	// load
	switch(detectedFormat) {
		case RawImageFormat::Wav:
		case RawImageFormat::Flac:
		case RawImageFormat::Vorbis:
			return ParseWAVE(file, afile, ctx.mTurboDecodeAlgorithm, detectedFormat, ctx.mbStoreWaveform,
				ctx.mTrackLoadMode == ATCassetteTrackLoadMode::RequireVorbisOnly,
				ctx.mbFSKSpeedCompensation,
				ctx.mbCrosstalkReduction);

		case RawImageFormat::Cas:
			if (afile)
				throw MyError("Cannot write analysis file for this cassette format.");

			return ParseCAS(file);
	}
}

void ATCassetteImage::SaveCAS(IVDRandomAccessStream& file) {
	VDBufferedWriteStream ws(&file, 65536);

	// write header
	const uint32 kFUJI = VDMAKEFOURCC('F', 'U', 'J', 'I');
	const uint32 fujiSize = 0;

	ws.Write(&kFUJI, 4);
	ws.Write(&fujiSize, 4);

	// iterate down the blocks
	uint32 lastBaudRate = 0;

	vdfastvector<uint32> pulses32;
	vdfastvector<uint16> pulses16;

	const auto coalescePulses = [](vdfastvector<uint32>& pulses) {
		if (pulses.empty())
			return;

		// Run over the pulse array and coalesce pulses: any time we have a zero value, we can add
		// the value after the zero the one before it, and then delete the zero and the following
		// value. This is transitive -- if we encounter [A 0 B 0 C] we want [A+B+C].
		auto dst = pulses.begin() + 1;
		auto end = pulses.end();
		auto src = dst;
		auto last = end - 1;

		while(src < last) {
			if (src[0] == 0) {
				dst[-1] += src[1];
				src += 2;
			} else {
				*dst++ = *src++;
			}
		}

		// if we still have a non-zero value left, add it
		if (src != end && *src)
			*dst++ = *src;

		// trim the array
		pulses.erase(dst, pulses.end());

		// check if we have all zeroes -- clear the pulse array if so, otherwise return as-is.
		for(const uint32 v : pulses) {
			if (v)
				return;
		}

		pulses.clear();
	};

	const auto convertGapSamplesToMs = [](uint32& gapSamples) -> uint32 {
		uint32 gapMS = VDRoundToInt32((double)gapSamples * (1000.0 / kATCassetteDataSampleRate));

		// Check if we have too many milliseconds, and if so, decrement by one. We don't
		// just truncate in the calculation, as we can get a value that is a teensy bit
		// below an integer, but where the difference to the next integer is less than
		// half a sample. In that case we're OK with rounding up.
		uint64 encodedGapSamples;
		for(;;) {
			encodedGapSamples = (uint64)VDRoundToInt64((double)gapMS * (kATCassetteDataSampleRate / 1000.0));

			if (encodedGapSamples <= gapSamples)
				break;

			--gapMS;
		}

		// Decrement the count in the pulse table by the amount we're about to encode
		// in the gap.
		gapSamples -= (uint32)encodedGapSamples;

		return gapMS;
	};

	const auto flushPulses = [&] {
		// merge leading pulses; we don't really need to do this for writing the pulses, but it
		// makes identifying the gap much easier
		coalescePulses(pulses32);

		// set up header
		uint8 header[8] = {
			(uint8)'f',
			(uint8)'s',
			(uint8)'k',
			(uint8)' ',
			0,
			0,
			0xFF,		// 64K-1 milliseconds for overflow headers
			0xFF,
		};

		// If the pulse list starts with a mark tone, try to fold it into the gap calculation.
		uint32 gapMS = 0;

		if (pulses32.size() >= 2 && pulses32[0] == 0) {
			uint32& gapSamples = pulses32[1];

			if (gapSamples)
				gapMS = convertGapSamplesToMs(gapSamples);

			// if the gap is longer than 64K-1 milliseconds, we must write out multiple empty
			// chunks to pad it
			while(gapMS > 65535) {
				ws.Write(header, 8);
				gapMS -= 65535;
			}
		}

		// Resample pulse widths from data sample rate to 100us and convert pulses to 16-bit.
		// The first pulse width is for a 0 bit, which ExtractPulses() has guaranteed; however, this
		// also means that the first pulse width may *be* 0. Since our data sample rate is now
		// also higher than 10KHz, we have to deal with the possibility of a runt pulse.
		pulses16.clear();
		pulses16.reserve(pulses32.size());

		uint32 pulsePosSrcRate = 0;
		uint32 pulsePosDstRate = 0;
		bool canAppend = true;

		pulses16.push_back(0);
		for(uint32 pulseLen : pulses32) {
			// compute absolute time of next transition at source rate
			pulsePosSrcRate += pulseLen;

			// convert transition time to destination rate
			const uint32 pulsePosDstRate2 = (uint32)(0.5 + (double)pulsePosSrcRate * (10000.0 / (double)kATCassetteDataSampleRate));

			// compute length of pulse in destination rate from last edge
			VDASSERT(pulsePosDstRate2 >= pulsePosDstRate);
			uint32 pulseLenDstRate = pulsePosDstRate2 - pulsePosDstRate;
			pulsePosDstRate = pulsePosDstRate2;

			// If we can append to the previous sample because it's the same polarity, do so
			// up to the limit of 0xFFFF counts.
			if (canAppend && pulseLenDstRate > 0) {
				uint32 maxAppend = 0xFFFF - pulses16.back();
				if (maxAppend > pulseLenDstRate)
					maxAppend = pulseLenDstRate;

				pulseLenDstRate -= maxAppend;
				pulses16.back() += maxAppend;
			}

			// If we still have counts left, write out samples. There is a complication if
			// we have a period of 0xFFFF samples or more, because we must write out zero
			// periods of the opposite polarity. If our period is *exactly* a multiple of
			// 0xFFFF, we must refrain from writing out two zeroes in a row; instead, we
			// only write one and set the can-append flag.
			if (pulseLenDstRate > 0) {
				if (canAppend) {
					// Last sample was from the same polarity, so we must write a zero in
					// between. (This can only happen if we'd already pushed some counts
					// into that sample and hit the 0xFFFF limit.)
					pulses16.push_back(0);
					canAppend = false;
				}

				while(pulseLenDstRate > 0xFFFF) {
					pulseLenDstRate -= 0xFFFF;

					pulses16.push_back(0xFFFF);
					pulses16.push_back(0);
				}

				if (pulseLenDstRate > 0) {
					pulses16.push_back((uint16)pulseLenDstRate);

					// Next sample will be of different polarity, so it cannot append (already
					// cleared above).
				} else {
					canAppend = true;
				}
			} else {
				canAppend = !canAppend;
			}
		}

		while(!pulses16.empty() && pulses16.back() == 0)
			pulses16.pop_back();

		// stream out the pulses
		const uint16 *pulseSrc = pulses16.data();
		uint32 pulsesLeft = (uint32)pulses16.size();

		while(pulsesLeft) {
			// We can write a maximum of 65535 bytes, or 32767 pulses. However,
			// that's annoying because it repeats the 0 bit pulse, so we only
			// write 32766 pulses instead.
			uint32 pulsesToWrite = std::min<uint32>(pulsesLeft, 0x7FFE);

			VDWriteUnalignedLEU16(header + 4, pulsesToWrite * 2);
			VDWriteUnalignedLEU16(header + 6, gapMS);

			ws.Write(header, 8);
			ws.Write(pulseSrc, pulsesToWrite * 2);

			pulseSrc += pulsesToWrite;
			pulsesLeft -= pulsesToWrite;
			gapMS = 0;
		}

		pulses32.clear();
	};

	for(const SortedBlock& blk : mDataTrack.mSpans) {
		if (!blk.mpImageBlock)
			continue;

		const uint32 spanStart = blk.mStart;
		const uint32 spanOffset = blk.mOffset;
		const uint32 spanLen = (&blk)[1].mStart - spanStart;

		if (!spanLen)
			continue;

		switch(blk.mpImageBlock->GetBlockType()) {
			case kATCassetteImageBlockType_Blank:
			case kATCassetteImageBlockType_RawAudio:
				// add mark tone for these block types
				if (!(pulses32.size() & 1))
					pulses32.push_back(0);

				pulses32.push_back(spanLen);
				break;

			case kATCassetteImageBlockType_FSK:
				{
					const auto& fsk = *static_cast<ATCassetteImageBlockRawData *>(blk.mpImageBlock);

					// convert raw data to pulse widths
					fsk.ExtractPulses(pulses32, spanOffset, spanLen, false);
				}
				break;

			case kATCassetteImageBlockType_Std:
				{
					const auto& std = *static_cast<ATCassetteImageDataBlockStd *>(blk.mpImageBlock);
					
					// check if this block is trimmed -- if so, we can't write it out as a standard block and
					// must instead convert it to FSK
					uint64 blockSampleLen64 = std.GetDataSampleCount64();

					if (spanOffset || spanLen < blockSampleLen64) {
						const uint32 spanEndOffset = spanOffset + (uint32)std::min<uint64>(spanLen, blockSampleLen64 - spanOffset);
						bool nextPolarity = (pulses32.size() & 1) != 0;

						for(uint32 scanPos = spanOffset; scanPos < spanEndOffset; ) {
							auto scanResult = std.FindBit(scanPos, spanEndOffset, nextPolarity, false);

							// note that we must add 0 if we get it to maintain parity in the pulse array
							pulses32.push_back(std::min<uint32>(scanResult.mPos, spanEndOffset) - scanPos);

							scanPos = scanResult.mPos;
							nextPolarity = !nextPolarity;
						}
						break;
					}

					// coalesce the pulses we've got so we can identify a gap
					coalescePulses(pulses32);

					// check if there is mark tone at the end of the pulse train, and if so, convert as much of
					// it as we can to milliseconds to stick in the more standard data header
					uint32 gapMS = 0;
					if (pulses32.size() >= 2 && !(pulses32.size() & 1)) {
						gapMS = convertGapSamplesToMs(pulses32.back());

						while(!pulses32.empty() && !pulses32.back())
							pulses32.pop_back();
					}

					// if we still have pulses queued, flush them now
					flushPulses();

					// check if we have a change in baud rate and emit it if needed
					const uint32 baudRate = std.GetBaudRate();

					if (lastBaudRate != baudRate) {
						lastBaudRate = baudRate;

						uint8 baudRateHeader[8] = {
							(uint8)'b',
							(uint8)'a',
							(uint8)'u',
							(uint8)'d',
						};

						VDWriteUnalignedLEU16(baudRateHeader + 6, (uint16)baudRate);

						ws.Write(baudRateHeader, 8);
					}

					// emit empty data blocks as needed if the gap is long
					uint8 header[8] = {
						(uint8)'d',
						(uint8)'a',
						(uint8)'t',
						(uint8)'a',
						0,
						0,
						0xFF,
						0xFF,
					};

					while(gapMS > 65535) {
						gapMS -= 65535;
						ws.Write(header, 8);
					}

					// emit data blocks as needed for all of the data that we have
					uint32 dataLen = std.GetDataLen();
					const uint8 *data = std.GetData();

					while(dataLen > 0) {
						uint32 tc = dataLen > 65535 ? 65535 : dataLen;

						VDWriteUnalignedLEU16(header + 4, tc);
						VDWriteUnalignedLEU16(header + 6, gapMS);

						ws.Write(header, 8);
						ws.Write(data, tc);

						dataLen -= tc;
						data += tc;

						gapMS = 0;
					}
				}
				break;
		}
	}

	// flush out any remaining FSK data that we have
	flushPulses();

	ws.Flush();
}

void ATCassetteImage::SaveWAV(IVDRandomAccessStream& file) {
	// initialize WAV header
	static constexpr uint8 kHeader[]={
		(uint8)'R', (uint8)'I', (uint8)'F', (uint8)'F',
		0, 0, 0, 0,
		(uint8)'W', (uint8)'A', (uint8)'V', (uint8)'E',

		(uint8)'f', (uint8)'m', (uint8)'t', (uint8)' ',
		0x10, 0x00, 0x00, 0x00,
		0x01, 0x00,					// PCMWAVEFORMAT
		0x01, 0x00,					// 1 channel
		0x44, 0xAC, 0x00, 0x00,		// 44100Hz
		0x44, 0xAC, 0x00, 0x00,		// 44100 bytes/sec
		0x01, 0x00,					// 1 byte/sample
		0x08, 0x00,					// 8 bits/sample

		(uint8)'d', (uint8)'a', (uint8)'t', (uint8)'a',
		0, 0, 0, 0,
	};

	uint8 header[vdcountof(kHeader)];
	memcpy(header, kHeader, sizeof header);
	file.Write(header, sizeof header);

	// precompute sine table
	uint8 sineTable[1024];

	for(int i=0; i<1024; ++i) {
		// export at ~80% amplitude
		float v = sinf((float)i * (nsVDMath::kfTwoPi / 1024.0f));
		sineTable[i] = (uint8)(128.5f + 100.0f * v);
	}

	// preallocate buffer
	static constexpr uint32 kBlockSize = 65536;
	vdblock<uint8> buf(kBlockSize);

	// compute source step in 32.32x
	static constexpr uint64 kSourceStepX32 = (uint64)(0.5f + 4294967296.0 * (kATCassetteDataSampleRate / 44100.0));
	uint64 sourcePosX32 = 0;

	// process data in blocks
	static constexpr uint32 kPhaseInc0 = (uint32)(uint64)(0.5 + 3995.0 / kATCassetteDataSampleRate * 4294967296.0);
	static constexpr uint32 kPhaseInc1 = (uint32)(uint64)(0.5 + 5326.7 / kATCassetteDataSampleRate * 4294967296.0);
	uint32 phaseAccum = 0;
	uint32 pos = 0;
	uint32 len = ((uint64)mDataTrack.mLength << 32) / kSourceStepX32;
	bool currentBit = true;
	uint32 currentPhaseInc = kPhaseInc1;

	while(pos < len) {
		uint32 tc = len - pos;
		if (tc > kBlockSize)
			tc = kBlockSize;

		for(uint32 i = 0; i < tc; ++i) {
			const uint64 sampleStartX32 = sourcePosX32;
			const uint64 sampleEndX32 = sourcePosX32 + kSourceStepX32;
			const uint32 sampleStart = (uint32)(sampleStartX32 >> 32);
			const uint32 sampleEnd = (uint32)((sampleEndX32 - 1) >> 32);
			sourcePosX32 = sampleEndX32;

			static_assert(kSourceStepX32 < (UINT64_C(1) << 32), "Invalid assumption: source step in [0, 1)");

			if (sampleStart == sampleEnd) {
				phaseAccum += (uint32)(((uint64)currentPhaseInc * (sampleEndX32 - sampleStartX32)) >> 32);
			} else {
				phaseAccum += (uint32)(((uint64)currentPhaseInc * (uint32)(0U - sampleStartX32)) >> 32);
				currentBit = GetBit(sampleStart, 8, 3, currentBit, false);
				currentPhaseInc = currentBit ? kPhaseInc1 : kPhaseInc0;
				phaseAccum += (uint32)(((uint64)currentPhaseInc * (uint32)(sampleEndX32)) >> 32);
			}

			const uint32 samplePhase = (uint32)(phaseAccum + (currentPhaseInc >> 1));
			buf[i] = sineTable[samplePhase >> 22];
		}

		file.Write(buf.data(), tc);
		pos += tc;
	}

	const uint64 endPos = file.Pos();
	VDWriteUnalignedLEU32(header + 4, VDClampToUint32(endPos - 8));
	VDWriteUnalignedLEU32(header + sizeof(header) - 4, VDClampToUint32(endPos - (uint32)sizeof(header)));
	file.Seek(0);
	file.Write(header, sizeof header);
}

void ATCassetteImage::CombineAudioFrom(ATCassetteImage& audioTrack) {
	if (!audioTrack.mbAudioCreated)
		throw MyError("Cannot combined paired tracks: audio track is missing.");

	UpdatePeakMaps();
	audioTrack.UpdatePeakMaps();

	mAudioTrack = std::move(audioTrack.mAudioTrack);
	mbAudioCreated = true;
	mbAudioPresent = true;

	audioTrack.mbAudioCreated = false;
	audioTrack.mbAudioPresent = false;
	
	// Audio is in left and data in right, but the peak maps are reversed so that [0] is data
	// (right/mono) and [1] is audio (left). The audio peaks might be in either depending on
	// whether the audio track is mono or stereo.
	if (audioTrack.mPeakMaps[1].empty())
		mPeakMaps[1] = std::move(audioTrack.mPeakMaps[0]);
	else
		mPeakMaps[1] = std::move(audioTrack.mPeakMaps[1]);

	audioTrack.mPeakMaps[0].clear();
	audioTrack.mPeakMaps[1].clear();

	mbImageChecksumsValid = false;
	mbLoadedFromPairedImages = true;
}

namespace {
	uint32 *ExtendBitfield(vdfastvector<uint32>& dstv, uint32 offset, uint32 n) {
		if (!n)
			return nullptr;

		const uint32 wordsToAdd = (((offset - 1) & 31) + n) >> 5;

		if (wordsToAdd) {
			// vector::resize() does not have an amortization guarantee and our impl definitely
			// doesn't have it, so force it.
			const size_t curSize = dstv.size();
			const size_t curCapacity = dstv.capacity();

			if (curCapacity - curSize < wordsToAdd)
				dstv.reserve(std::max<size_t>(curCapacity + (curCapacity >> 1), curSize + wordsToAdd));

			dstv.resize(curSize + wordsToAdd, 0);
		}

		return &*(dstv.end() - wordsToAdd - (offset ? 1 : 0));
	}
}

void ATCassetteImage::ParseWAVE(IVDRandomAccessStream& file, IVDRandomAccessStream *afile, ATCassetteTurboDecodeAlgorithm directDecodeAlgorithm, RawImageFormat rawFormat, bool storeWaveform, bool audioOnly, bool fskSpeedCompensation,
	bool crosstalkCancellation) {
	ATProgress progress;

	vdautoptr audioReader(
		rawFormat == RawImageFormat::Flac ? ATCreateAudioReaderFLAC(file, g_ATCVTapeFLACVerifyMD5)
		: rawFormat == RawImageFormat::Vorbis ? ATCreateAudioReaderVorbis(file)
		: ATCreateAudioReaderWAV(file)
	);

	const auto audioSize = audioReader->GetDataSize();

	// These are hard-coded into the 410 hardware.
	ATCassetteDecoderFSK	fskDecoder;
	ATCassetteDecoderTurbo	directDecoder;
	directDecoder.Init(directDecodeAlgorithm, afile != nullptr || storeWaveform);

	const ATAudioReadFormatInfo audioFormat = audioReader->GetFormatInfo();

	const uint64 resampStep = VDRoundToInt64((double)audioFormat.mSamplesPerSec / (double)kATCassetteImageAudioRate * 4294967296.0);

	static constexpr uint32 kResamplerOutputBufferSize = 4096;

	struct Buffers {
		sint16 mResamplerOutputBuffer[kResamplerOutputBufferSize][2] = {0};
	};

	vdautoptr<Buffers> buffers(new Buffers);
	vdautoptr source(new ATCassetteAudioSource(*audioReader));
	vdautoptr peakMapFilter(new ATCassetteAudioPeakMapFilter(*source, audioFormat.mChannels > 1, (double)audioFormat.mSamplesPerSec / (double)kPeakSamplesPerSecond, mPeakMaps[1], mPeakMaps[0]));

	vdautoptr queue1(new ATCassetteAudioThreadedQueue(*peakMapFilter));
	IATCassetteAudioSource *output = queue1.get();

	vdautoptr resampler(new ATCassetteAudioResampler(*output, resampStep));
	vdautoptr resamplerQueue(new ATCassetteAudioThreadedQueue(*resampler));
	output = resamplerQueue.get();

	vdautoptr<ATCassetteAudioCrosstalkCanceller> canceller;
	vdautoptr<ATCassetteAudioThreadedQueue> cancellerQueue;
	if (crosstalkCancellation && audioFormat.mChannels > 1) {
		canceller = new ATCassetteAudioCrosstalkCanceller(*output);
		cancellerQueue = new ATCassetteAudioThreadedQueue(*canceller);
		output = cancellerQueue.get();
	}

	vdautoptr<ATCassetteAudioFSKSpeedCompensator> compensator;
	vdautoptr<ATCassetteAudioThreadedQueue> compensatorQueue;
	if (fskSpeedCompensation) {
		compensator = new ATCassetteAudioFSKSpeedCompensator(*output);
		compensatorQueue = new ATCassetteAudioThreadedQueue(*compensator);
		output = compensatorQueue.get();
	}

	sint16	(&resamplerOutputBuffer)[kResamplerOutputBufferSize][2] = buffers->mResamplerOutputBuffer;
	uint32	resamplerOutputBufferIdx = 0;
	uint32	resamplerOutputBufferLevel = 0;

	static const uint8 kHeader[]={
		(uint8)'R', (uint8)'I', (uint8)'F', (uint8)'F',
		0, 0, 0, 0,
		(uint8)'W', (uint8)'A', (uint8)'V', (uint8)'E',

		(uint8)'f', (uint8)'m', (uint8)'t', (uint8)' ',
		0x28, 0x00, 0x00, 0x00,
		0xFE, 0xFF,					// WAVEFORMATEXTENSIBLE
		0x06, 0x00,					// 6 channels
		0xD9, 0x7C, 0x00, 0x00,		// 31961Hz
		0x58, 0xB4, 0x0B, 0x00,		// 767064 bytes/sec
		0x18, 0x00,					// 24 bytes/sample
		0x20, 0x00,					// 32 bits/sample
		0x16, 0x00,					// 22 bytes extra
		0x20, 0x00,					// 32 valid bits/sample
		0x3F, 0x00, 0x00, 0x00,		// channel mask
		0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71,	// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT

		(uint8)'d', (uint8)'a', (uint8)'t', (uint8)'a',
		0, 0, 0, 0,
	};

	uint8 header[vdcountof(kHeader)];

	// The actual data rate we have is 31960.223Hz, but the closest we can put in the header
	// is 31960Hz. This difference is enough to cause noticeable drift when comparing the analysis
	// output against the original signal. To fix this, we specify 31961Hz and repeat samples
	// periodically. The ideal interval is 31960.223/(31961-31960.223); the fraction means we need to dither
	// the interval.
	constexpr uint64 kAnalysisRepeatIntervalF32 = (uint64)(0.5 + (double)(UINT64_C(1) << 32) * kATCassetteDataSampleRate / (31961.0 - kATCassetteDataSampleRate));
	uint32 analysisRepeatCounter = (uint32)((kAnalysisRepeatIntervalF32 + 0x80000000U) >> 32);
	uint64 analysisRepeatCounterFrac = (uint32)(kAnalysisRepeatIntervalF32 + 0x80000000U);	// yes, this truncates

	const bool needAnalysis = storeWaveform || afile != nullptr;
	vdblock<float> analysisBuffer;
	if (needAnalysis)
		analysisBuffer.resize(4096 * 6);

	vdautoptr<VDBufferedWriteStream> analysisWriteStream;
	if (afile) {
		analysisWriteStream = new VDBufferedWriteStream(afile, 65536);

		memcpy(header, kHeader, sizeof header);
		analysisWriteStream->Write(header, sizeof header);
	}

	vdrefptr pAudioBlock { new ATCassetteImageBlockRawAudio };

	progress.InitF((uint32)(audioSize >> 10), L"Processed %uK / %uK", L"Processing raw waveform");

	uint32 bitfieldOffset = 0;

	// We have a 12 sample delay on the FSK filter to deal with, by appending 12 input samples at
	// the end and discarding the first 12 filtered samples.
	const uint32 kFilterDelay = 12;
	bool outputTailAdded = false;
	uint32 filterDiscardLeft = kFilterDelay;

	vdfastvector<uint32> fskData;

	for(;;) {
		// check if we need to run the resampler
		if (resamplerOutputBufferIdx >= resamplerOutputBufferLevel) {
			// update progress UI
			progress.Update(source->GetLastDataPosKB());

			// move overlap tail to prefix portion of buffer
			const uint32 outputSamplesToPreserve = std::min<uint32>(resamplerOutputBufferIdx, kFilterDelay);
			if (outputSamplesToPreserve)
				memmove(resamplerOutputBuffer[kFilterDelay - outputSamplesToPreserve], resamplerOutputBuffer[resamplerOutputBufferLevel + kFilterDelay - outputSamplesToPreserve], outputSamplesToPreserve * sizeof(resamplerOutputBuffer[0]));

			// run the resampler
			uint32 resampWanted = kResamplerOutputBufferSize - kFilterDelay;
			uint32 resampCount = output->ReadAudio(&resamplerOutputBuffer[kFilterDelay], resampWanted);

			if (resampCount > resampWanted)
				VDRaiseInternalFailure();

			// if we didn't get any samples out of the resampler, add the output tail
			if (!resampCount) {
				if (outputTailAdded)
					break;

				outputTailAdded = true;

				if (resamplerOutputBufferIdx > 0) {
					// replicate last sample
					for(uint32 i=0; i<kFilterDelay; ++i) {
						resamplerOutputBuffer[resamplerOutputBufferIdx + i][0] = resamplerOutputBuffer[resamplerOutputBufferIdx - 1][0];
						resamplerOutputBuffer[resamplerOutputBufferIdx + i][1] = resamplerOutputBuffer[resamplerOutputBufferIdx - 1][1];
					}
				}
			}

			resamplerOutputBufferIdx = 0;
			resamplerOutputBufferLevel = resampCount;
		}

		uint32 samplesToProcess = resamplerOutputBufferLevel - resamplerOutputBufferIdx;

		if (samplesToProcess) {
			if (filterDiscardLeft) {
				if (samplesToProcess > filterDiscardLeft)
					samplesToProcess = filterDiscardLeft;

				filterDiscardLeft -= samplesToProcess;

				// run samples through the FSK filter only to start it out 12 samples ahead
				uint32 dummy = 0;
				fskDecoder.Process<false>(&resamplerOutputBuffer[resamplerOutputBufferIdx][1], samplesToProcess, &dummy, 0, nullptr);
			} else {
				if (!audioOnly) {
					// run the FSK decoder 12 samples ahead of the direct decoder
					uint32 *dstFSK = ExtendBitfield(fskData, bitfieldOffset, samplesToProcess);

					if (needAnalysis) {
						fskDecoder.Process<true>(&resamplerOutputBuffer[resamplerOutputBufferIdx + kFilterDelay][1], samplesToProcess, dstFSK, bitfieldOffset, analysisBuffer.data());
					} else
						fskDecoder.Process<false>(&resamplerOutputBuffer[resamplerOutputBufferIdx + kFilterDelay][1], samplesToProcess, dstFSK, bitfieldOffset, nullptr);

					// run the direct decoder 12 samples behind the FSK decoder
					directDecoder.Process(&resamplerOutputBuffer[resamplerOutputBufferIdx][1], samplesToProcess, analysisBuffer.data());
				}

				if (storeWaveform) {
					// The channel allocations:
					//	ch0: FSK - input value
					//	ch1: FSK - space detect
					//	ch2: FSK - mark detect
					//	ch3: FSK - comparator output
					//	ch4: Direct - post-filter output
					//	ch5: Direct - decoder output

					size_t basePos = mWaveforms[0].size();

					for(int i=0; i<2; ++i) {
						mWaveforms[i].resize(basePos + samplesToProcess);

						uint8 *VDRESTRICT dst = mWaveforms[i].data() + basePos;
						const float *VDRESTRICT src = analysisBuffer.data() + (i ? 4 : 0);

						for(size_t j = 0; j < samplesToProcess; ++j) {
							// A-law encode
							float x = src[j * 6];

							dst[j] = ATEncodeModifiedALaw(x);
						}
					}
				}

				if (afile) {
					const float *src = analysisBuffer.data();
					uint32 sampToWrite = samplesToProcess;

					while(sampToWrite) {
						uint32 chunkSize = std::min<uint32>(sampToWrite, analysisRepeatCounter);

						analysisWriteStream->Write(src, 24 * chunkSize);
						src += 6 * chunkSize;
						sampToWrite -= chunkSize;
						analysisRepeatCounter -= chunkSize;

						if (!analysisRepeatCounter) {
							analysisRepeatCounterFrac += kAnalysisRepeatIntervalF32;
							analysisRepeatCounter = (uint32)(analysisRepeatCounterFrac >> 32);
							analysisRepeatCounterFrac = (uint32)analysisRepeatCounterFrac;

							analysisWriteStream->Write(src - 6, 24);
						}
					}
				}

				bitfieldOffset = (bitfieldOffset + samplesToProcess) & 31;

				// Expand audio block (making sure there is an extra zero-encoded sample at the end).
				uint8 *VDRESTRICT audioDst = pAudioBlock->Extend(samplesToProcess);
				for(uint32 i = 0; i < samplesToProcess; ++i)
					audioDst[i] = ATEncodeModifiedALaw((float)resamplerOutputBuffer[(size_t)resamplerOutputBufferIdx + i][0] * (1.0f / 32767.0f));
			}
		}

		resamplerOutputBufferIdx += samplesToProcess;
	}

	// finalize data stream
	if (!fskData.empty()) {
		const uint32 dataSamples = ((uint32)fskData.size() << 5) + bitfieldOffset - (bitfieldOffset ? 32 : 0);

		vdrefptr<ATCassetteImageBlockRawData> dataBlock { new ATCassetteImageBlockRawData };
		dataBlock->mDataRaw = directDecoder.Finalize();
		dataBlock->mDataFSK = std::move(fskData);
		dataBlock->mDataLength = dataSamples;

		mDataTrack.mSpans.insert(mDataTrack.mSpans.begin(), SortedBlock { 0, 0, kATCassetteImageBlockType_FSK, dataBlock });
		dataBlock.release();

		mDataTrack.mLength = dataSamples;
		++mDataTrack.mSpanCount;
	}

	mDataTrack.mSpans.back().mStart = mDataTrack.mLength;

	// finalize audio stream
	mAudioTrack.mLength = pAudioBlock->GetAudioLength();

	mAudioTrack.mSpans.resize(2, {});
	mAudioTrack.mSpans[0] = ATTapeImageSpan {
		.mStart = 0,
		.mOffset = 0,
		.mBlockType = pAudioBlock->GetBlockType(),
		.mpImageBlock = pAudioBlock.release(),
	};

	mAudioTrack.mSpans[1] = ATTapeImageSpan {
		.mStart = mAudioTrack.mLength,
		.mOffset = 0,
		.mBlockType = kATCassetteImageBlockType_End,
		.mpImageBlock = nullptr,
	};

	mAudioTrack.mSpanCount = 1;
	mbAudioCreated = true;

	if (audioOnly) {
		mbAudioPresent = true;
	} else {
		mbAudioPresent = (audioFormat.mChannels > 1);

		if (!mbAudioPresent)
			mPeakMaps[1] = mPeakMaps[0];
	}

	ValidatePeakMaps();

	if (afile) {
		analysisWriteStream->Flush();
		const uint64 endPos = analysisWriteStream->Pos();
		VDWriteUnalignedLEU32(header + 4, VDClampToUint32(endPos - 8));
		VDWriteUnalignedLEU32(header + sizeof(header) - 4, VDClampToUint32(endPos - (uint32)sizeof(header)));
		analysisWriteStream->Seek(0);
		analysisWriteStream->Write(header, sizeof header);
		analysisWriteStream->Flush();
	}
}

namespace {
	class ChecksumStream final {
		static constexpr uint32 kBufferSize = 65536;
	public:
		ChecksumStream(IVDRandomAccessStream& parent)
			: mParent(parent)
			, mBuffer(new char[kBufferSize])
		{
		}

		uint32 GetCRC() { return mCRC.CRC(); }
		ATChecksumSHA256 GetSHA256() { return mSHA256.Finalize(); }
		sint64 Pos() { return mPos + mBufferPos; }

		void Read(void *buffer, uint32 bytes);
		sint32 ReadData(void *buffer, uint32 bytes);

		std::pair<const void *, uint32> TryLockRead(uint32 bytes);
		std::pair<const void *, uint32> LockRead(uint32 bytes);

		sint64 Length() { return mParent.Length(); }

	private:
		bool Refill();

		IVDRandomAccessStream& mParent;
		vdautoarrayptr<char> mBuffer;
		uint32 mBufferLevel = 0;
		uint32 mBufferPos = 0;
		sint64 mPos = 0;
		VDCRCChecker mCRC{VDCRCTable::CRC32};
		ATChecksumEngineSHA256 mSHA256;
	};

	void ChecksumStream::Read(void *buffer, uint32 bytes) {
		sint64 pos = mPos;
		if (bytes != ReadData(buffer, bytes))
			throw MyError("Failed to read %u bytes at position %lld in file.", bytes, pos + mBufferPos);
	}

	sint32 ChecksumStream::ReadData(void *buffer, uint32 bytes) {
		uint32 remaining = bytes;

		while(remaining) {
			auto [ p, len ] = TryLockRead(remaining);

			if (!len)
				break;

			if (buffer) {
				memcpy(buffer, p, len);
				buffer = (char *)buffer + len;
			}

			remaining -= len;
		}

		return bytes - remaining;
	}

	std::pair<const void *, uint32> ChecksumStream::LockRead(uint32 bytes) {
		auto result = TryLockRead(bytes);

		if (!result.second)
			throw VDException("Unexpected end of file.");

		return result;
	}

	std::pair<const void *, uint32> ChecksumStream::TryLockRead(uint32 bytes) {
		if (mBufferPos == mBufferLevel)
			Refill();

		uint32 offset = mBufferPos;
		uint32 len = std::min<uint32>(mBufferLevel - mBufferPos, bytes);

		mBufferPos += len;

		return { mBuffer.get() + offset, len };
	}

	bool ChecksumStream::Refill() {
		sint32 actual = mParent.ReadData(mBuffer.get(), kBufferSize);

		if (actual <= 0)
			return false;

		mPos += mBufferPos;
		mBufferPos = 0;
		mBufferLevel = (uint32)actual;

		mCRC.Process(mBuffer.get(), mBufferLevel);
		mSHA256.Process(mBuffer.get(), mBufferLevel);
		return true;
	}

}

void ATCassetteImage::ParseCAS(IVDRandomAccessStream& file0) {
	uint32 fskBaudRate = 600;
	uint32 pwmSampleRate = 2000;
	bool pwmBitOrderMSBFirst = false;
	bool pwmBitFallingEdge = false;

	ChecksumStream cs(file0);

	ATProgress progress;
	progress.InitF((uint32)((uint64)cs.Length() >> 10), L"Processing %uK of %uK", L"Processing CAS file");

	ATCassetteWriteCursor cursor;

	auto addGap = [&,this](float seconds, bool fsk) {
		const uint32 samples = (uint32)(0.5f + kATCassetteDataSampleRate * seconds);

		if (fsk) {
			if (!mDataTrack.WriteBlankData(cursor, samples, false))
				throw ATCassetteTooLongException();
		} else {
			ATTapePieceTable::Pulse pulse {};
			pulse.mbPolarity = true;
			pulse.mSamples = samples;
			if (!mDataTrack.WritePulses(cursor, &pulse, 1, samples, false, false))
				throw ATCassetteTooLongException();
		}
	};

	// enforce at least a 10 second mark tone at beginning of tape
	float minGap = 10.0f;

	// subsample accumulator to increase precision due to mismatch between CAS rate
	// and our data rate
	uint64 subSampleAccum = 0;

	for(;;) {
		progress.Update((uint32)((uint64)cs.Pos() >> 10));

		struct {
			uint32 id;
			uint16 len;
			uint8 aux1;
			uint8 aux2;
		} hdr;

		if (cs.ReadData(&hdr, 8) != 8)
			break;

		// check that header ID is printable chars
		if ((hdr.id & 0x80808080)
			|| !(hdr.id & 0xE0000000)
			|| !(hdr.id & 0x00E00000)
			|| !(hdr.id & 0x0000E000)
			|| !(hdr.id & 0x000000E0))
		{
			throw MyError("The cassette image contains an invalid chunk at offset %lld.", cs.Pos() - 8);
		}

		uint32 len = VDFromLE16(hdr.len);

		switch(hdr.id) {
			case VDMAKEFOURCC('F', 'U', 'J', 'I'):
				break;

			case VDMAKEFOURCC('b', 'a', 'u', 'd'):
				fskBaudRate = hdr.aux1 + ((uint32)hdr.aux2 << 8);

				if (!fskBaudRate)
					throw MyError("The cassette image contains an invalid FSK baud rate in the data block at offset %lld.", cs.Pos() - 8);

				break;

			case VDMAKEFOURCC('p', 'w', 'm', 's'):{
				if (len != 2)
					throw MyError("The cassette image contains an invalid PWMS chunk at offset %lld.", cs.Pos() - 8);

				char buf[2];
				cs.Read(buf, 2);

				pwmSampleRate = VDReadUnalignedLEU16(buf);
				if (!pwmSampleRate)
					throw MyError("The cassette image contains an invalid PWM sample rate at offset %lld.", cs.Pos() - 10);

				switch(hdr.aux1 & 0x03) {
					case 1:
						pwmBitFallingEdge = false;
						break;

					case 2:
						pwmBitFallingEdge = true;
						break;

					default:
						throw MyError("The cassette image contains an invalid PWM pulse type at offset %lld.", cs.Pos() - 10);
				}

				pwmBitOrderMSBFirst = (hdr.aux1 & 4) != 0;
				len = 0;
				break;
			}

			case VDMAKEFOURCC('d', 'a', 't', 'a'):{
				// encode inter-record gap
				const sint32 gapms = hdr.aux1 + ((uint32)hdr.aux2 << 8);

				if (g_ATLCCasImage.IsEnabled()) {
					float pos = (float)mDataTrack.mLength / (float)kATCassetteDataSampleRate;
					int mins = (int)(pos / 60.0f);
					float secs = pos - (float)mins * 60.0f;

					g_ATLCCasImage("Data block @ %3d:%06.3f: %ums gap, %u data bytes @ %u baud\n", mins, secs, gapms, len, fskBaudRate);
				}

				addGap(std::max<float>(minGap, (float)gapms / 1000.0f), true);
				minGap = 0;

				// encode data bytes
				if (len > 0) {
					while(len > 0) {
						auto [p, tc] = cs.LockRead(len);

						if (!mDataTrack.WriteStdData(cursor, (const uint8 *)p, tc, fskBaudRate, false))
							throw ATCassetteTooLongException();

						len -= tc;
					}
				}
				break;
			}

			case VDMAKEFOURCC('f', 's', 'k', ' '):
			case VDMAKEFOURCC('p', 'w', 'm', 'l'):{
				const bool isPWM = (hdr.id == VDMAKEFOURCC('p', 'w', 'm', 'l'));

				// length must be even or chunk is malformed
				if (len & 1)
					throw MyError("Broken %s chunk found at offset %lld.", isPWM ? "PWM" : "FSK", cs.Pos() - 8);

				const sint32 gapms = hdr.aux1 + ((uint32)hdr.aux2 << 8);

				// Don't use mingap for FSK -- we can't be sure that the early blocks are actual data instead of
				// noise, and we put more trust whoever decoded it when FSK is used.
				addGap((float)gapms / 1000.0f, !isPWM);
				minGap = 0;

				// encode pulses
				if (len > 0) {
					// FSK blocks can easily exceed the data limit even within a single block, so we
					// monitor the length on the fly. Note that we might already have gone over a little
					// bit due to addGap(); we just ignore that, knowing that it'll be caught later.
					const uint32 numPulses = len >> 1;
					uint32 numSamples = 0;

					vdblock<uint16> pulseWidths(numPulses);
					vdfastvector<ATTapePieceTable::Pulse> pulses;
					pulses.reserve(numPulses);

					cs.Read(pulseWidths.data(), numPulses * 2);

					const double durationToSamples = isPWM 
						? kATCassetteDataSampleRateD * 0x1p32 / (double)pwmSampleRate
						: kATCassetteDataSampleRateD * 0x1p32 / 10000.0;

					bool polarity = isPWM ? pwmBitFallingEdge : false;
					for(uint32 i = 0; i < numPulses; ++i) {
						const uint32 duration = VDFromLE16(pulseWidths[i]);

						// convert duration to samples (with error accumulation)
						// note: we are intentionally using unsigned negative numbers here to do rounding!
						const uint64 samplesF32 = subSampleAccum + (uint64)((double)duration * durationToSamples);
						const uint32 pulseSamples = samplesF32 < UINT64_C(0x8000000000000000) ? (uint32)((samplesF32 + UINT64_C(0x80000000)) >> 32) : 0;
						subSampleAccum = samplesF32 - ((uint64)pulseSamples << 32);

						if (pulseSamples) {
							if (!pulses.empty() && pulses.back().mbPolarity == polarity)
								pulses.back().mSamples += pulseSamples;
							else
								pulses.emplace_back(ATTapePieceTable::Pulse { polarity, pulseSamples });
						}

						polarity = !polarity;
						numSamples += pulseSamples;
					}

					// if the FSK chunk consists solely of mark tone, write blank tape
					if (!isPWM && pulses.size() == 1 && pulses[0].mbPolarity) {
						if (!mDataTrack.WriteBlankData(cursor, pulses[0].mSamples, false))
							throw ATCassetteTooLongException();
					} else {
						if (!mDataTrack.WritePulses(cursor, pulses.data(), numPulses, numSamples, false, !isPWM))
							throw ATCassetteTooLongException();
					}

					if (g_ATLCCasImage.IsEnabled()) {
						float pos = (float)mDataTrack.mLength / (float)kATCassetteDataSampleRate;
						int mins = (int)(pos / 60.0f);
						float secs = pos - (float)mins * 60.0f;

						g_ATLCCasImage("%s block @ %3d:%06.3f: %ums gap, %u transition%s (%.1f ms)\n"
							, isPWM ? "PWM" : "FSK"
							, mins
							, secs
							, gapms
							, numPulses
							, numPulses != 1 ? "s" : ""
							, numSamples / kATCassetteDataSampleRate * 1000.0f);
					}

					len = 0;
				}

				break;
			}

			case VDMAKEFOURCC('p', 'w', 'm', 'c'):{
				if (len % 3)
					throw MyError("Broken PWM sequence chunk found at offset %lld.", cs.Pos() - 8);

				const sint32 gapms = hdr.aux1 + ((uint32)hdr.aux2 << 8);
			
				if (gapms)
					addGap((float)gapms / 1000.0f, false);

				vdblock<uint8> srcPulses(len);
				vdfastvector<ATTapePieceTable::Pulse> newPulses;
				cs.Read(srcPulses.data(), len);

				const float halfBitFactor = kATCassetteDataSampleRate / (float)pwmSampleRate * 0.5f;

				float t0 = 0;
				uint32 samples = 0;
				for(uint32 i = 0, n = len / 3; i < n; ++i) {
					uint8 pulseLen = srcPulses[i*3];
					uint32 pulseCount = VDReadUnalignedLEU16(&srcPulses[i*3+1]);

					while(pulseCount--) {
						float t1 = t0 + halfBitFactor * pulseLen;
						float t2 = t1 + halfBitFactor * pulseLen;

						sint32 it1 = VDRoundToInt32(t1);
						sint32 it2 = VDRoundToInt32(t2);

						newPulses.emplace_back(ATTapePieceTable::Pulse { pwmBitFallingEdge, (uint32)it1 });
						newPulses.emplace_back(ATTapePieceTable::Pulse { !pwmBitFallingEdge, (uint32)(it2 - it1) });

						t0 = t2 - (float)it2;
						samples += (uint32)it2;
					}

					if (newPulses.size() >= 4096) {
						if (!mDataTrack.WritePulses(cursor, newPulses.data(), (uint32)newPulses.size(), samples, false, false))
							throw ATCassetteTooLongException();

						newPulses.clear();
						samples = 0;
					}
				}

				if (!mDataTrack.WritePulses(cursor, newPulses.data(), (uint32)newPulses.size(), samples, false, false))
					throw ATCassetteTooLongException();

				len = 0;
				break;
			}

			case VDMAKEFOURCC('p', 'w', 'm', 'd'):{
				if (!hdr.aux1 || !hdr.aux2)
					throw MyError("Broken PWM data chunk found at offset %lld.", cs.Pos() - 8);

				vdblock<uint8> data(len);
				cs.Read(data.data(), len);

				vdblock<ATTapePieceTable::Pulse> pulses(len * 16);

				const float halfBitFactor = kATCassetteDataSampleRate / (float)pwmSampleRate * 0.5f;

				const float halfPulseLengths[2] {
					(float)hdr.aux1 * halfBitFactor,
					(float)hdr.aux2 * halfBitFactor
				};

				float t0 = 0;
				uint32 samples = 0;
				ATTapePieceTable::Pulse *dst = pulses.data();
				for(uint8 c : data) {

					for(int i=0; i<8; ++i) {
						bool bit;

						if (pwmBitOrderMSBFirst) {
							bit = (c & 0x80) != 0;
							c <<= 1;
						} else {
							bit = (c & 0x01) != 0;
							c >>= 1;
						}

						float t1 = t0 + halfPulseLengths[bit ? 1 : 0];
						float t2 = t1 + halfPulseLengths[bit ? 1 : 0];
						sint32 it1 = VDRoundToInt32(t1);
						sint32 it2 = VDRoundToInt32(t2);
						t0 = t2 - (float)it2;
						samples += (uint32)it2;

						dst[0] = ATTapePieceTable::Pulse { pwmBitFallingEdge, (uint32)it1 };
						dst[1] = ATTapePieceTable::Pulse { !pwmBitFallingEdge, (uint32)(it2 - it1) };
						dst += 2;
					}
				}

				if (!mDataTrack.WritePulses(cursor, pulses.data(), (uint32)pulses.size(), samples, false, false))
					throw ATCassetteTooLongException();

				len = 0;
				break;
			}
		}

		// we need to do a null read through the buffer to ensure that the checksum
		// updates occur
		cs.Read(nullptr, len);
	}

	// add two second footer
	addGap(2.0f, true);

	InvalidatePeakMaps();
	UpdatePeakMaps();

	// set up audio blocks
	mbAudioCreated = false;

	mImageFileCRC = cs.GetCRC();
	mImageFileSHA256 = cs.GetSHA256();
	mbImageChecksumsValid = true;
}

void ATCassetteImage::UpdatePeakMaps() {
	if (mPeakDirtyEnd > mPeakDirtyStart) {
		RefreshPeaksFromData(mPeakDirtyStart, mPeakDirtyEnd);
		RefreshPeaksFromAudio(mPeakDirtyStart, mPeakDirtyEnd);
		ValidatePeakMaps();
	}
}

void ATCassetteImage::RefreshPeaksFromData(uint32 startSample, uint32 endSample) {
	if (endSample > mDataTrack.mLength)
		endSample = mDataTrack.mLength;

	if (endSample <= startSample)
		return;

	uint32 firstPeak = startSample / kDataSamplesPerPeakSample;
	uint32 lastPeak = (endSample - 1) / kDataSamplesPerPeakSample;

	uint32 reqAlloc = (lastPeak + 1) * 2;
	if (mPeakMaps[0].size() < reqAlloc)
		mPeakMaps[0].resize(reqAlloc, 0x80);
	
	for(uint32 peak = firstPeak; peak <= lastPeak; ++peak) {
		uint32 blockStart = peak * kDataSamplesPerPeakSample;
		uint32 blockLen = std::min<uint32>(kDataSamplesPerPeakSample, mDataTrack.mLength - blockStart);

		int delta = 127 - (GetBitSum(blockStart, blockLen, false) * 127) / blockLen;

		mPeakMaps[0][peak*2+0] = 128 - delta;
		mPeakMaps[0][peak*2+1] = 128 + delta;
	}
}

void ATCassetteImage::RefreshPeaksFromAudio(uint32 startSample, uint32 endSample) {
	if (endSample > mAudioTrack.mLength)
		endSample = mAudioTrack.mLength;

	if (endSample <= startSample)
		return;

	uint32 firstPeak = startSample / kDataSamplesPerPeakSample;
	uint32 lastPeak = (endSample - 1) / kDataSamplesPerPeakSample;

	uint32 reqAlloc = (lastPeak + 1) * 2;
	if (mPeakMaps[1].size() < reqAlloc)
		mPeakMaps[1].resize(reqAlloc, 0x80);
	
	for(uint32 peak = firstPeak; peak <= lastPeak; ++peak) {
		uint32 rangeStart = peak * kDataSamplesPerPeakSample;
		uint32 rangeEnd = rangeStart + std::min<uint32>(kDataSamplesPerPeakSample, mAudioTrack.mLength - rangeStart);

		uint32 spanIdx = mAudioTrack.FindSpan(rangeStart);
		uint32 minAccum = 0x80 * kDataSamplesPerPeakSample + (kDataSamplesPerPeakSample >> 1);
		uint32 maxAccum = 0x80 * kDataSamplesPerPeakSample + (kDataSamplesPerPeakSample >> 1);

		for(const auto *span = &mAudioTrack.mSpans[spanIdx]; span->mpImageBlock; ++span) {
			if (span->mStart >= rangeEnd)
				break;

			const uint32 spanOffset = rangeStart - span->mStart + span->mOffset;
			const uint32 spanLen = std::min(rangeEnd, span[1].mStart) - rangeStart;

			if (span->mBlockType == kATCassetteImageBlockType_RawAudio) {
				ATCassetteImageBlockRawAudio& rawAudioBlock = static_cast<ATCassetteImageBlockRawAudio&>(*span->mpImageBlock);

				uint8 spanMin, spanMax;
				rawAudioBlock.GetMinMax(spanOffset, spanLen, spanMin, spanMax);

				minAccum += ((uint32)(kATDecodeModifiedALawTable.v[spanMin] * 127.0f + 127.5f) - 0x80) * spanLen;
				maxAccum += ((uint32)(kATDecodeModifiedALawTable.v[spanMax] * 127.0f + 127.5f) - 0x80) * spanLen;
			} else {
				const sint32 spanValue = spanLen - span->mpImageBlock->GetBitSum(spanOffset, spanLen, false);

				minAccum -= spanValue * 127;
				maxAccum += spanValue * 127;
			}

			rangeStart += spanLen;
		}

		mPeakMaps[1][peak*2+0] = (uint8)(minAccum / kDataSamplesPerPeakSample);
		mPeakMaps[1][peak*2+1] = (uint8)(maxAccum / kDataSamplesPerPeakSample);
	}
}

void ATCassetteImage::ValidatePeakMaps() {
	mPeakDirtyStart = ~UINT32_C(0);
	mPeakDirtyEnd = 0;
}

void ATCassetteImage::InvalidatePeakMaps() {
	mPeakDirtyStart = 0;
	mPeakDirtyEnd = ~UINT32_C(0);
}

void ATCassetteImage::InvalidatePeaksInRangeEnd(uint32 startSample, uint32 endSample) {
	if (startSample < endSample) {
		mPeakDirtyStart = std::min(mPeakDirtyStart, startSample);
		mPeakDirtyEnd = std::max(mPeakDirtyEnd, endSample);
	}
}

void ATCassetteImage::InvalidatePeaksInRangeLen(uint32 startSample, uint32 len) {
	if (len) {
		mPeakDirtyStart = std::min(mPeakDirtyStart, startSample);
		mPeakDirtyEnd = std::max(mPeakDirtyEnd, startSample + std::min(len, UINT32_MAX - startSample));
	}
}

void ATCassetteImage::InvalidatePeaksStartingAt(uint32 startSample) {
	mPeakDirtyStart = std::min(mPeakDirtyStart, startSample);
	mPeakDirtyEnd = ~UINT32_C(0);
}

void ATCassetteImage::InvalidateSignatures() {
	// We call this a lot, so now this is a simple bool clear rather than nulling two optionals.
	mbImageChecksumsValid = false;
}

void ATCassetteImage::CreateAudioTrack() {
	mAudioTrack = mDataTrack;
	mPeakMaps[1] = mPeakMaps[0];
	mbAudioCreated = true;
}

///////////////////////////////////////////////////////////////////////////

void ATCreateNewCassetteImage(IATCassetteImage **ppImage) {
	vdrefptr<ATCassetteImage> pImage(new ATCassetteImage);
	pImage->InitNew();
	*ppImage = pImage.release();
}

vdrefptr<IATCassetteImage> ATLoadCassetteImage(const wchar_t *path, IVDRandomAccessStream *analysisOutput, const ATCassetteLoadContext& ctx) {
	vdrefptr<ATVFSFileView> view;
	ATVFSOpenFileView(path, false, ~view);

	vdrefptr<IATCassetteImage> image;
	ATLoadCassetteImage(*view, nullptr, nullptr, analysisOutput, ctx, ~image);

	return image;
}

void ATLoadCassetteImage(ATVFSFileView& view, IVDRandomAccessStream *audioStreamOpt, const wchar_t *origNameOverride, IVDRandomAccessStream *analysisOutput, const ATCassetteLoadContext& ctx, IATCassetteImage **ppImage) {
	// check if this is the data or audio stream of a paired data+audio stream
	const auto pairedImageType = ATDetectPairedImageType(view.GetFileName());
	if (pairedImageType == ATPairedImageType::TapeDataTrack || pairedImageType == ATPairedImageType::TapeAudioTrack) {
		const bool primaryIsData = (pairedImageType == ATPairedImageType::TapeDataTrack);

		ATCassetteLoadContext dataCtx(ctx);
		ATCassetteLoadContext audioCtx(ctx);
		dataCtx.mTrackLoadMode = ATCassetteTrackLoadMode::RequireCASOnly;
		audioCtx.mTrackLoadMode = ATCassetteTrackLoadMode::RequireVorbisOnly;

		vdrefptr<ATCassetteImage> dataImage(new ATCassetteImage);
		vdrefptr<ATCassetteImage> audioImage(new ATCassetteImage);

		vdrefptr<ATCassetteImage> primaryImage { primaryIsData ? dataImage : audioImage };
		vdrefptr<ATCassetteImage> secondaryImage { primaryIsData ? audioImage : dataImage };
		
		{
			VDBufferedRandomAccessStream primaryBs(&view.GetStream(), 65536);
			primaryImage->Load(primaryBs, origNameOverride, analysisOutput, primaryIsData ? dataCtx : audioCtx);
		}

		// we know that the view filename ends in  .data.cas or .audio.ogg, so swap to the other
		VDStringSpanW primaryTrackName(view.GetFileName());
		primaryTrackName = VDFileSplitExtLeftSpan(primaryTrackName);
		primaryTrackName = VDFileSplitExtLeftSpan(primaryTrackName);

		VDStringW secondaryTrackName(primaryTrackName);

		if (primaryIsData)
			secondaryTrackName += L".audio.ogg";
		else
			secondaryTrackName += L".data.cas";

		vdrefptr<ATVFSFileView> secondaryView = view.TryOpenSibling(secondaryTrackName.c_str());
		if (!secondaryView)
			throw VDException(L"Unable to load paired tape track: %ls.", secondaryTrackName.c_str());

		{
			VDBufferedRandomAccessStream secondaryBs(&secondaryView->GetStream(), 65536);
			secondaryImage->Load(secondaryBs, origNameOverride, analysisOutput, primaryIsData ? audioCtx : dataCtx);
		}

		dataImage->CombineAudioFrom(*audioImage);

		*ppImage = dataImage.release();
	} else {
		vdrefptr<ATCassetteImage> pImage(new ATCassetteImage);

		VDBufferedRandomAccessStream bs(&view.GetStream(), 65536);
		pImage->Load(bs, origNameOverride, analysisOutput, ctx);

		*ppImage = pImage.release();
	}
}

void ATSaveCassetteImageCAS(IVDRandomAccessStream& file, IATCassetteImage *image) {
	static_cast<ATCassetteImage *>(image)->SaveCAS(file);
}

void ATSaveCassetteImageWAV(IVDRandomAccessStream& file, IATCassetteImage *image) {
	static_cast<ATCassetteImage *>(image)->SaveWAV(file);
}
