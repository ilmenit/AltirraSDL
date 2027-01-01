//	Altirra - Atari 800/800XL emulator
//	Copyright (C) 2008 Avery Lee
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
//	You should have received a copy of the GNU General Public License
//	along with this program; if not, write to the Free Software
//	Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

#ifndef AT_ANTIC_H
#define AT_ANTIC_H

#ifdef _MSC_VER
	#pragma once
#endif

#include <vd2/system/vdtypes.h>
#include <vd2/system/function.h>
#include <at/atcore/notifylist.h>
#include <at/atcore/scheduler.h>

class ATGTIAEmulator;
class ATSaveStateReader;
class ATScheduler;
class ATSimulatorEventManager;
struct ATTraceContext;
class ATTraceChannelSimple;
class IATObjectState;

#ifdef VD_COMPILER_MSVC
#pragma runtime_checks("scu", off)
#endif

class ATAnticEmulatorConnections {
public:
	VDFORCEINLINE uint8 AnticReadByteFast(uint32 address) {
		uintptr readPage = mpAnticReadPageMap[address >> 8];
		return (!(readPage & 1) ? *(const uint8 *)(readPage + address) : AnticReadByte(address));
	}

	virtual uint8 AnticReadByte(uint32 address) = 0;
	virtual void AnticAssertNMI_DLI() = 0;
	virtual void AnticAssertNMI_VBI() = 0;
	virtual void AnticAssertNMI_RES() = 0;
	virtual void AnticAssertRDY() = 0;
	virtual void AnticNegateRDY() = 0;
	virtual void AnticEndFrame() = 0;
	virtual void AnticEndScanline() = 0;
	virtual bool AnticIsNextCPUCycleWrite() = 0;
	virtual uint8 AnticGetCPUHeldCycleValue() = 0;
	virtual void AnticForceNextCPUCycleSlow() = 0;
	virtual void AnticOnVBlank() =0;

protected:
	const uintptr *mpAnticReadPageMap;
};

struct ATAnticRegisterState {
	uint8	mDMACTL;
	uint8	mCHACTL;
	uint8	mDLISTL;
	uint8	mDLISTH;
	uint8	mHSCROL;
	uint8	mVSCROL;
	uint8	mPMBASE;
	uint8	mCHBASE;
	uint8	mNMIEN;
};

class ATAnticEmulator final : public IATSchedulerCallback {
public:
	ATAnticEmulator();
	~ATAnticEmulator();

	enum AnalysisMode {
		kAnalyzeOff,
		kAnalyzeDMATiming,
		kAnalyzeModeCount
	};

	uint16	GetDisplayListPointer() const { return mDLIST; }
	uint32	GetTimestamp() const { return (mRawFrame << 20) + (mY << 8) + mX; }
	uint32	GetRawFrameStartTime() const { return mRawFrameStart; }
	uint32	GetRawFrameCounter() const { return mRawFrame; }
	uint32	GetPresentedFrameCounter() const { return mPresentedFrame; }

#ifdef AT_SDL3_PORTABLE
	// These counters normally stay monotonic across save-state loads. A
	// speculative frame must leave neither CPU cycle offsets nor frame IDs.
	struct PreviewCounters {
		uint32 raw, presented, halt, rdy, wsync;
	};

	PreviewCounters GetPreviewCounters() const {
		return {mRawFrame, mPresentedFrame, mHALTCycles, mRDYCycleOffset, mWSYNCCycleOffset};
	}

	void RestorePreviewCounters(const PreviewCounters& c) {
		mRawFrame = c.raw;
		mPresentedFrame = c.presented;
		mHALTCycles = c.halt;
		mRDYCycleOffset = c.rdy;
		mWSYNCCycleOffset = c.wsync;
	}
#endif

	// Number of scanlines per frame (262 for NTSC/PAL60, 312 for PAL/SECAM/NTSC50).
	uint32	GetScanlineCount() const { return mScanlineLimit; }

	static constexpr auto kTypeID = "ATAnticEmulator"_vdtypeid;

	// The DMA bytes are valid for the duration of the callback.
	// Blank or non-mode-F lines have a byte count of zero.
	using ModeFLineFn = vdfunction<void(uint32 line, uint32 mode,
		uint32 leftClock, const uint8 *bytes, uint32 byteCount)>;
	ATNotifyList<const ModeFLineFn *>& OnModeFLine() { return mModeFLine; }

	uint32	GetBeamX() const { return mX; }
	uint32	GetBeamY() const { return mY; }
	uint32	GetHALTCycleCount() const { return mHALTCycles; }
	uint32	GetHaltedCycleCount() const {
		if (mbWSYNCActive)
			return mWSYNCCycleOffset + mX;
		else
			return mHALTCycles + mRDYCycleOffset;
	}

	AnalysisMode	GetAnalysisMode() const { return mAnalysisMode; }
	void			SetAnalysisMode(AnalysisMode mode) { mAnalysisMode = mode; }

	bool IsPlayfieldDMAEnabled() const {
		return (mDMACTL & 0x03) != 0;
	}

	bool IsVBIEnabled() const {
		return (mNMIEN & 0x40) != 0;
	}

	void	SetPALMode(bool pal);

	struct DLHistoryEntry {
		uint16	mDLAddress;
		uint16	mPFAddress;
		uint8	mHVScroll;
		uint8	mDMACTL;
		uint8	mControl;
		uint8	mCHBASE : 7;
		uint8	mbValid : 1;
	};

	const DLHistoryEntry *GetDLHistory() const { return mDLHistory; }
	const uint8 *GetActivityMap() const { return mActivityMap[0]; }

	bool IsDisplayListEnabled() const {
		return (mDMACTL & 0x20) != 0;
	}

	uint16 GetDisplayListPtr() const {
		return mDLIST;
	}

	void Init(ATAnticEmulatorConnections *conn, ATGTIAEmulator *gtia, ATScheduler *sch, ATSimulatorEventManager *simevmgr, uint8 *busData);
	void SetBusRefreshData(const uint8 *refreshData) {
		mpBusRefreshData = refreshData;
	}

	void ColdReset();
	void WarmReset();
	void RequestNMI();

	void SetLightPenPosition(bool phase);
	void SetLightPenPosition(int x, int y);

	VDFORCEINLINE uint8 GetWSYNCFlag() const { return (uint8)mbWSYNCActive; }
	VDFORCEINLINE uint8 PreAdvance();
	VDFORCEINLINE void PostAdvance(uint8 mode);
	void SyncWithGTIA(int offset);
	void Decode(int offset);

	sint32 ReadBackWriteRegister(uint8 reg) const;
	uint8 ReadByte(uint8 reg) const;
	void WriteByte(uint8 reg, uint8 value);

	void DumpStatus();
	void DumpDMALineBuffer();
	void DumpDMAPattern();
	void DumpDMAActivityMap();

	void	BeginLoadState(ATSaveStateReader& reader);
	void	LoadStateArch(ATSaveStateReader& reader);
	void	LoadStatePrivate(ATSaveStateReader& reader);
	void	EndLoadState(ATSaveStateReader& reader);

	void	SaveState(IATObjectState **p);
	void	LoadState(const IATObjectState *state);
	void	LoadState(const class ATSaveStateAntic& state);

	void	GetRegisterState(ATAnticRegisterState& state) const;

	// Returns a 32-bit fingerprint of ANTIC's emulation-relevant
	// internal state — beam position, frame anchor (as delta), DMA
	// state, NMI regs, display-list pointer.  Folded into the netplay
	// per-frame simulator-state hash to detect device-internal
	// divergence on the same frame it occurs, instead of waiting for
	// a hardware register read to leak it into RAM.
	uint32	GetNetplayDeterminismFingerprint() const;

	void	SetTraceContext(ATTraceContext *context);

private:
	friend class ATSaveStateAnticInternal;

	enum ATAnticEvent : uint32;

	template<class T>
	void	ExchangeState(T& io);
	template<bool write, typename T>
	void	TransferInternalState(T& obj2);

	void	EndLoadStateInternal(bool preserveFetchPointers = false);

	uint8	AdvanceSpecial();
	void	AdvanceScanline();
	void	AdvanceFrame();
	void	UpdateDMAPattern();
	void	LatchPlayfieldEdges();
	void	UpdateFont();
	void	UpdateCurrentCharRow();
	void	UpdatePlayfieldTiming();

	void	OnScheduledEvent(uint32 id);
	void	QueueRegisterUpdate(uint32 delay, uint8 reg, uint8 value);
	void	ExecuteQueuedUpdates();

	// critical fields written in Advance()
	uint32	mHALTCycles = 0;
	uint32	mX = 0;
	uint16	mPFRowDMAPtrOffset = 0;

	// critical fields read in Advance()
	ATAnticEmulatorConnections *mpConn = nullptr;
	uint8	*mpPFDataWrite = nullptr;
	uint8	*mpPFDataRead = nullptr;
	uint32	mPFCharFetchPtr = 0;
	uint8	mPFCharMask = 0;
	uint8	mbWSYNCActive = 0;
	uint16	mPFRowDMAPtrBase = 0;

	uint32	mY = 0;
	uint32	mPresentedFrame = 0;
	uint32	mRawFrame = 0;
	uint32	mRawFrameStart = 0;
	ATNotifyList<const ModeFLineFn *> mModeFLine;
	uint32	mScanlineLimit = 0;
	uint32	mScanlineMax = 0;
	uint32	mVSyncStart = 0;
	uint32	mRDYCycleOffset = 0;
	uint32	mWSYNCCycleOffset = 0;

	bool	mbDLExtraLoadsPending = false;
	bool	mbDLActive = false;
	bool	mbDLDMAEnabledInTime = false;
	int		mPFDisplayCounter = 0;
	int		mPFDecodeCounter = 0;
	int		mPFDecodeOffset = 0;
	int		mPFDecodeCharOffset = 0;
	int		mPFDMALastCheckX = 0;
	uint8	mPFDecodeAbCharInv = 0;		// character inversion byte (abnormal DMA only)
	bool	mbPFDMAEnabled = false;
	bool	mbPFDMAActive = false;
	bool	mbPFRendered = false;			// true if any pixels have been rendered this scanline by the playfield
	bool	mbWSYNCRelease = false;
	uint8	mWSYNCHoldValue = 0;
	bool	mbHScrollEnabled = false;
	bool	mbHScrollDelay = false;
	bool	mbRowStopUseVScroll = false;
	bool	mbRowAdvance = false;
	bool	mbLateNMI = false;
	bool	mbInBuggedVBlank = false;
	bool	mbPhantomPMDMA = false;
	bool	mbPhantomPMDMAActive = false;
	bool	mbPhantomPlayerDMA = false;
	bool	mbMissileDMADisabledLate = false;
	uint8	mPendingNMIs = 0;
	uint8	mEarlyNMIEN = 0;
	uint8	mEarlyNMIEN2 = 0;
	uint32	mRowCounter = 0;
	uint32	mRowCount = 0;
	uint8	mLatchedVScroll = 0;		// latched VSCROL at cycle 109 from previous scanline -- used to detect end of vs region
	uint8	mLatchedVScroll2 = 0;		// latched VSCROL at cycle 6 from current scanline -- used to control DLI

	uint32	mPFPushCycleMask = 0;

	/// Bitmask indicating which bits are still flying around the DMA clock; bit N is
	/// corresponds to a character name fetch happening on cycle N of the scanline.
	/// The pattern repeats every 8 cycles.
	uint8	mAbnormalDMAPattern = 0;
	uint8	mEndingDMAPattern = 0;
	uint8	mAbnormalDecodePattern = 0;
	uint8	mAbnormalDecodeShifter = 0;

	int		mPFWidthShift = 0;
	int		mPFHScrollDMAOffset = 0;

	enum PFPushMode {
		kBlank,
		k160,
		k160Alt,
		k320
	} mPFPushMode {};

	bool	mPFHiresMode = false;

	enum PFWidthMode {
		kPFDisabled,
		kPFNarrow,
		kPFNormal,
		kPFWide
	};
	
	PFWidthMode	mPFWidth {};
	PFWidthMode	mPFFetchWidth {};

	uint32	mPFDisplayStart = 0;
	uint32	mPFDisplayEnd = 0;
	uint32	mPFDMAStart = 0;
	uint8	*mpPFCharFetchPtr = nullptr;
	uint8 *mpBusData = nullptr;
	const uint8 *mpBusRefreshData = nullptr;
	uint32	mPFDMAVEnd = 0;
	uint32	mPFDMAEnd = 0;
	uint32	mPFDMALatchedStart = 0;
	uint32	mPFDMALatchedVEnd = 0;
	uint32	mPFDMALatchedEnd = 0;
	uint32	mPFDMAPatternCacheKey = 0;

	AnalysisMode	mAnalysisMode {};

	uint8	mDMACTL = 0;// bit 5 = enable display list DMA
						// bit 4 = single line player resolution
						// bit 3 = enable player DMA
						// bit 2 = enable missile DMA
						// bit 1,0 = playfield width (00 = disabled, 01 = narrow, 10 = normal, 11 = wide)

	uint8	mCHACTL = 0;	//

	uint16	mDLIST = 0;		// display list pointer
	uint16	mDLISTLatch = 0;	// latched display list pointer
	uint8	mDLControlPrev = 0;
	uint8	mDLControl = 0;
	uint8	mDLNext = 0;

	uint8	mHSCROL = 0;	// horizontal scroll enable

	uint8	mVSCROL = 0;	// vertical scroll enable

	uint8	mPMBASE = 0;	// player missile base MSB

	uint8	mCHBASE = 0;	// character base address
	uint32	mCharBaseAddr128 = 0;
	uint32	mCharBaseAddr64 = 0;
	uint8	mCharInvert = 0;
	uint8	mCharBlink = 0;

	uint8	mNMIEN = 0;	// bit 7 = DLI enabled
						// bit 6 = VBI enabled

	uint8	mNMIST = 0;	// bit 7 = DLI pending
						// bit 6 = VBI pending
						// bit 5 = RESET key pending

	uint8	mPENH = 0;
	uint8	mPENV = 0;

	int		mWSYNCPending = 0;

	uint32	mVSyncShiftTime = 0;

	ATGTIAEmulator *mpGTIA = nullptr;
	ATScheduler *mpScheduler = nullptr;
	ATSimulatorEventManager *mpSimEventMgr = nullptr;

	struct QueuedRegisterUpdate {
		uint32 mTime;
		uint8 mReg;
		uint8 mValue;
	};

	typedef vdfastvector<QueuedRegisterUpdate> RegisterUpdates;
	RegisterUpdates mRegisterUpdates;
	uint32	mRegisterUpdateHeadIdx = 0;

	ATEvent *mpRegisterUpdateEvent = nullptr;
	ATEvent *mpEventWSYNC = nullptr;

	// Signifies that /RNMI has been pulled and a reset NMI is pending. This
	// triggers at scanline 249.
	ATEvent *mpEventRNMI = nullptr;

	ATTraceContext *mpTraceContext = nullptr;
	ATTraceChannelSimple *mpTraceChannelFrames = nullptr;
	ATTraceChannelSimple *mpTraceChannelDisplayList = nullptr;

	// This is a VERY CRITICAL array as it is read for each and every cycle. The contents are
	// as follows:
	//
	//	bit 7	Special cycle processing (note that this may change the flags byte!).
	//	bit 6	Playfield stop latch check bit (to alter or end abnormal DMA)
	//	bit 5	Suppressed fetch (cycles 0-7)
	//	bit 4	Virtual fetch (playfield DMA >= cycle 105)
	//	bit 3	Abnormal DMA fetch
	//	bit 2	Character data fetch
	//	bit 1	Bitmap graphic or character name fetch
	//	bit 0	DMA cycle occurring (does not include special DMA)
	//
	VDALIGN(128) uint8	mDMAPattern[115 + 13] {};

	VDALIGN(256) uint8	mPFDataBuffer[114 + 14] {};	// MUST be aligned to 256 as we are checking the pointer low byte!
	VDALIGN(128) uint8	mPFCharBuffer[114 + 14] {};

	VDALIGN(16) uint8	mPFDecodeBuffer[228 + 12] {};

	DLHistoryEntry	mDLHistory[312] {};
	uint8	mActivityMap[312][114] {};
};

VDFORCEINLINE uint8 ATAnticEmulator::PreAdvance() {
	uint8 fetchMode = mDMAPattern[++mX];

	if (fetchMode & 0xc0)
		fetchMode = AdvanceSpecial();

	return fetchMode;
}

VDFORCEINLINE void ATAnticEmulator::PostAdvance(uint8 fetchMode) {
	if (fetchMode) {
		// cast is necessary for MSVC to avoid a stupid movzx / dec / movsxd sequence
		switch((size_t)fetchMode) {
			case 1:		// refresh cycle
				[[likely]]
				break;

			case 3:		// bitmap graphic or character name fetch
				[[likely]]
				*mpPFDataWrite++ = *mpBusData = mpConn->AnticReadByteFast(mPFRowDMAPtrBase + ((mPFRowDMAPtrOffset++) & 0x0fff));
				break;

			case 5:		// character data fetch
				[[likely]]
				{
					uint8 c = *mpPFDataRead++;
					*mpPFCharFetchPtr++ = *mpBusData = mpConn->AnticReadByteFast(mPFCharFetchPtr + ((uint32)(c & mPFCharMask) << 3));
				}
				break;

			case 8+3:		// bitmap graphic or character name fetch (abnormal DMA)
				[[unlikely]]
				*mpPFDataWrite++ = *mpBusData = mpConn->AnticReadByteFast(mPFRowDMAPtrBase + ((mPFRowDMAPtrOffset++) & 0x0fff));
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				break;

			case 8+5:		// character data fetch (abnormal DMA)
				[[unlikely]]
				{
					uint8 c = *mpPFDataRead | (((uintptr)mpPFDataRead & 48) == 48 ? 0xFF : 0x00);
					++mpPFDataRead;
					if ((uint8)(uintptr)mpPFDataRead == 63)
						mpPFDataRead -= 63;
					*mpPFCharFetchPtr++ = *mpBusData = mpConn->AnticReadByteFast(mPFCharFetchPtr + ((uint32)(c & mPFCharMask) << 3));
				}
				break;

			case 8+7:		// character name + data fetch (abnormal DMA)
				[[unlikely]]
				{
					uint8 c = *mpPFDataRead | (((uintptr)mpPFDataRead & 48) == 48 ? 0xFF : 0x00);
					++mpPFDataRead;
					if ((uint8)(uintptr)mpPFDataRead == 63)
						mpPFDataRead -= 63;
					uint32 addr1 = mPFCharFetchPtr + ((uint32)(c & mPFCharMask) << 3);
					uint32 addr2 = mPFRowDMAPtrBase + ((mPFRowDMAPtrOffset++) & 0x0fff);

					*mpPFDataWrite++ = (*mpPFCharFetchPtr++ = *mpBusData = mpConn->AnticReadByteFast(addr1 & addr2));
					if ((uint8)(uintptr)mpPFDataWrite == 63)
						mpPFDataWrite -= 63;
				}
				break;

			case 18:	// virtual bitmap graphic or character name fetch
				*mpPFDataWrite++ = *mpBusData;
				++mPFRowDMAPtrOffset;
				break;

			case 19:	// virtual bitmap graphic or character name fetch with refresh DMA
				*mpPFDataWrite++ = *mpBusRefreshData;
				++mPFRowDMAPtrOffset;
				break;

			case 20:	// virtual character data fetch
				++mpPFDataRead;
				*mpPFCharFetchPtr++ = *mpBusData;
				break;

			case 21:	// virtual character data fetch with refresh DMA
				++mpPFDataRead;
				*mpPFCharFetchPtr++ = *mpBusRefreshData;
				break;

			case 26:	// virtual bitmap graphic or character name fetch
				*mpPFDataWrite++ = *mpBusData;
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				++mPFRowDMAPtrOffset;
				break;

			case 27:	// virtual bitmap graphic or character name fetch with refresh DMA
				*mpPFDataWrite++ = *mpBusRefreshData;
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				++mPFRowDMAPtrOffset;
				break;

			case 28:	// virtual character data fetch
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				*mpPFCharFetchPtr++ = *mpBusData;
				break;

			case 29:	// virtual character data fetch with refresh DMA
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				*mpPFCharFetchPtr++ = *mpBusRefreshData;
				break;

			case 30:	// virtual character data + character name fetch (abnormal DMA)
				[[unlikely]]
				*mpPFDataWrite++ = (*mpPFCharFetchPtr++ = *mpBusData);
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				++mPFRowDMAPtrOffset;
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				break;

			case 31:	// virtual character data + character name fetch with refresh DMA (abnormal DMA)
				[[unlikely]]
				*mpPFDataWrite++ = (*mpPFCharFetchPtr++ = *mpBusRefreshData);
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				++mPFRowDMAPtrOffset;
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				break;

			case 32+8+2:		// suppressed bitmap graphic or character name fetch, display DMA disabled (abnormal DMA)
				[[unlikely]]
				++mPFRowDMAPtrOffset;
				break;

			case 32+8+2+1:		// suppressed bitmap graphic or character name fetch (abnormal DMA)
				[[unlikely]]
				mpConn->AnticReadByteFast(mPFRowDMAPtrBase + (mPFRowDMAPtrOffset & 0x0fff));
				++mPFRowDMAPtrOffset;
				break;

			case 32+8+4:		// suppressed character data fetch, display DMA disabled (abnormal DMA)
				[[unlikely]]
				break;

			case 32+8+4+1:		// suppressed character data fetch (abnormal DMA)
				[[unlikely]]
				{
					uint8 c = mPFDataBuffer[0];
					mpConn->AnticReadByteFast(mPFCharFetchPtr + ((uint32)(c & mPFCharMask) << 3));
				}
				break;

			case 32+8+4+2:	// suppressed character name + data fetch, display DMA disabled (abnormal DMA)
				[[unlikely]]
				++mPFRowDMAPtrOffset;
				break;

			case 32+8+4+2+1:	// suppressed character name + data fetch (abnormal DMA)
				[[unlikely]]
				{
					uint8 c = mPFDataBuffer[0];
					uint32 addr1 = mPFCharFetchPtr + ((uint32)(c & mPFCharMask) << 3);
					uint32 addr2 = mPFRowDMAPtrBase + (mPFRowDMAPtrOffset & 0x0fff);
					++mPFRowDMAPtrOffset;

					mpConn->AnticReadByteFast(addr1 & addr2);
				}
				break;

			case 32+16+2:		// virtual bitmap graphic or character name fetch
			case 32+16+2+1:		// virtual bitmap graphic or character name fetch + refresh
				++mPFRowDMAPtrOffset;
				++mpPFDataWrite;
				break;

			case 32+16+4:		// virtual character data fetch
			case 32+16+4+1:		// virtual character data fetch+refresh
				++mpPFDataRead;
				++mpPFCharFetchPtr;
				break;

			case 32+16+6:		// virtual character data + character name fetch
			case 32+16+6+1:		// virtual character data + character name fetch+refresh
				++mPFRowDMAPtrOffset;
				++mpPFDataRead;
				++mpPFCharFetchPtr;
				++mpPFDataWrite;
				break;

			case 32+16+8+2:		// virtual bitmap graphic or character name fetch (abnormal DMA)
			case 32+16+8+2+1:	// virtual bitmap graphic or character name fetch+refresh (abnormal DMA)
				[[unlikely]]
				++mPFRowDMAPtrOffset;
				++mpPFDataWrite;
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				break;

			case 32+16+8+4:		// virtual character data fetch (abnormal DMA)
			case 32+16+8+4+1:	// virtual character data fetch+refresh (abnormal DMA)
				[[unlikely]]
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				++mpPFCharFetchPtr;
				break;

			case 32+16+8+6:		// virtual character data + character name fetch (abnormal DMA)
			case 32+16+8+6+1:	// virtual character data + character name fetch + refresh (abnormal DMA)
				[[unlikely]]
				++mPFRowDMAPtrOffset;
				++mpPFCharFetchPtr;
				++mpPFDataRead;
				if ((uint8)(uintptr)mpPFDataRead == 63)
					mpPFDataRead -= 63;
				++mpPFDataWrite;
				if ((uint8)(uintptr)mpPFDataWrite == 63)
					mpPFDataWrite -= 63;
				break;

			default:
				VDNEVERHERE;
		}
	}

	uint8 busActive = fetchMode & 1;
	mHALTCycles += busActive;
}

#ifdef VD_COMPILER_MSVC
#pragma runtime_checks("scu", restore)
#endif

#endif
