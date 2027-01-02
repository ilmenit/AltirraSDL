//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2025 Avery Lee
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
#include <vd2/Kasumi/region.h>
#include <vd2/system/color.h>
#include <vd2/VDDisplay/renderer.h>
#include <vd2/VDDisplay/renderergdi.h>
#include <vd2/VDDisplay/renderersoft.h>
#include <vd2/VDDisplay/textrenderer.h>
#include <at/atnativeui/uiframe.h>
#include "uidiskeditoractions.h"
#include "uidiskeditordiskview.h"
#include "uidiskeditorsectordataview.h"

class ATUIDiskEditorDiskView::ToolBase {
	ToolBase(const ToolBase&) = delete;
	ToolBase& operator=(const ToolBase&) = delete;
public:
	ToolBase(ATUIDiskEditorDiskView& parent) : mParent(parent) {}
	virtual ~ToolBase() = default;

	virtual void Begin() {}
	virtual void Move() {}
	virtual void End() {}

	static float Frac(float x) { return x - floorf(x); }

	class ActiveSectorOverlayLock {
	public:
		ActiveSectorOverlayLock(const ActiveSectorOverlayLock&) = delete;
		ActiveSectorOverlayLock& operator=(const ActiveSectorOverlayLock&) = delete;

		ActiveSectorOverlayLock(ATUIDiskEditorDiskView& parent, uint32 sectorInfoIndex)
			: mParent(parent)
			, mSectorInfoIndex(sectorInfoIndex)
			, mSectorOverlay(parent.LockSectorOverlay(sectorInfoIndex))
		{
		}

		~ActiveSectorOverlayLock() {
			mParent.UnlockSectorOverlay(mSectorInfoIndex);
		}

		SectorOverlay *operator->() const { return &mSectorOverlay; }

	private:
		ATUIDiskEditorDiskView& mParent;
		const uint32 mSectorInfoIndex;
		SectorOverlay& mSectorOverlay;
	};

	class ActiveSectorEndIterator {};

	struct ActiveSectorIterator {
		ATUIDiskEditorDiskView& mParent;
		const uint32 *mpNextIndex;
		const uint32 *const mpEndIndex;

		ActiveSectorIterator& operator++() {
			VDASSERT(mpNextIndex != mpEndIndex);
			++mpNextIndex;

			return *this;
		}

		ActiveSectorOverlayLock operator*() const {
			VDASSERT(mpNextIndex != mpEndIndex);

			return ActiveSectorOverlayLock(mParent, *mpNextIndex);
		}

		bool operator==(const ActiveSectorIterator& other) const {
			return mpNextIndex == other.mpNextIndex;
		}

		bool operator==(const ActiveSectorEndIterator&) const {
			return mpNextIndex == mpEndIndex;
		}
	};

	struct ActiveSectorSequence {
		ATUIDiskEditorDiskView& mParent;
		vdspan<const uint32> mSectorInfoIndices;

		ActiveSectorIterator begin() const {
			return ActiveSectorIterator { mParent, mSectorInfoIndices.begin(), mSectorInfoIndices.end() };
		}

		ActiveSectorEndIterator end() const {
			return ActiveSectorEndIterator{};
		}
	};

	ActiveSectorSequence LockActiveSectors() const {
		return ActiveSectorSequence { mParent, mSectorInfoIndices };
	}

	ATUIDiskEditorDiskView& mParent;
	float mPixelsToDips = 1.0f;
	vdpoint32 mInitialPt { 0, 0 };
	vdpoint32 mLastPt { 0, 0 };
	vdpoint32 mCurrentPt { 0, 0 };

	vdfastvector<uint32> mSectorInfoIndices;

	static constexpr float kRotPosPerDip = 0.0004f;
};

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorDiskView::SectorShiftTool final : public ToolBase {
public:
	SectorShiftTool(ATUIDiskEditorDiskView& parent)
		: ToolBase(parent)
	{}

	void Move() override;
};

void ATUIDiskEditorDiskView::SectorShiftTool::Move() {
	for(const auto& secLock : LockActiveSectors()) {
		float pos = secLock->mBase.mRotPos + (float)(mCurrentPt.x - mInitialPt.x) * mPixelsToDips * kRotPosPerDip;

		secLock->mOverlay.mRotPos = Frac(pos);
	}
}

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorDiskView::SectorSpreadTool final : public ToolBase {
public:
	SectorSpreadTool(ATUIDiskEditorDiskView& parent)
		: ToolBase(parent)
	{}

	void Begin() override;
	void Move() override;

private:
	float mBasePos = 0;
	float mScalePerPixel = 0;
};

void ATUIDiskEditorDiskView::SectorSpreadTool::Begin() {
	if (!mSectorInfoIndices.empty()) {
		const auto& firstSec = mParent.GetSectorOverlayInfo(mSectorInfoIndices.front());

		mBasePos = firstSec.mRotPos;

		float maxDeltaPos = 0;

		for(uint32 sectorInfoIndex : mSectorInfoIndices) {
			const auto& secInfo = mParent.GetSectorOverlayInfo(sectorInfoIndex);
			const float deltaPos = Frac(secInfo.mRotPos - mBasePos);

			maxDeltaPos = std::max<float>(maxDeltaPos, deltaPos);
		}

		if (maxDeltaPos > 1e-5f)
			mScalePerPixel = mPixelsToDips * kRotPosPerDip / maxDeltaPos;
	}
}

void ATUIDiskEditorDiskView::SectorSpreadTool::Move() {
	const float scale = std::max<float>(1e-5f, 1.0f + mScalePerPixel * (float)(mCurrentPt.x - mInitialPt.x));

	for(const auto& secLock : LockActiveSectors()) {
		secLock->mOverlay.mRotPos = Frac(mBasePos + Frac(secLock->mBase.mRotPos - mBasePos) * scale);
	}
}
////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorDiskView::TrackSkewTool final : public ToolBase {
public:
	TrackSkewTool(ATUIDiskEditorDiskView& parent)
		: ToolBase(parent)
	{}

	void Begin() override;
	void Move() override;

private:
	uint32 mBaseTrack = 0;
};

void ATUIDiskEditorDiskView::TrackSkewTool::Begin() {
	if (!mSectorInfoIndices.empty()) {
		mBaseTrack = mParent.mSectors[mSectorInfoIndices[0]].mTrack;

		for(uint32 sectorInfoIndex : mSectorInfoIndices)
			mBaseTrack = std::min<uint32>(mBaseTrack, mParent.mSectors[sectorInfoIndex].mTrack);
	}
}

void ATUIDiskEditorDiskView::TrackSkewTool::Move() {
	float delta = (float)(mCurrentPt.x - mInitialPt.x) * mPixelsToDips * kRotPosPerDip * (1.0f/1.0f);

	delta = copysignf(powf(fabsf(delta), 2.0f), delta);

	for(const auto& secLock : LockActiveSectors()) {
		float pos = secLock->mBase.mRotPos + delta * (float)(secLock->mpSectorInfo->mTrack - mBaseTrack);

		secLock->mOverlay.mRotPos = pos - floorf(pos);
	}
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskEditorDiskView::ATUIDiskEditorDiskView() {
	SetWantArrowKeys();

	mDiskEditHandler = std::bind_front(&ATUIDiskEditorDiskView::OnDiskImageEdited, this);
}

ATUIDiskEditorDiskView::~ATUIDiskEditorDiskView() {
	if (mpEditableDiskImage)
		mpEditableDiskImage->RemoveDiskEditHandler(&mDiskEditHandler);
}

int ATUIDiskEditorDiskView::AddRef() {
	return ATUINativeControl::AddRef();
}

int ATUIDiskEditorDiskView::Release() {
	return ATUINativeControl::Release();
}

void ATUIDiskEditorDiskView::SetDiskImage(IATDiskImage *image) {
	if (mpDiskImage != image) {
		SetSelectedSectorInfo(-1);

		mpDiskImage = image;

		if (mpEditableDiskImage)
			mpEditableDiskImage->AddDiskEditHandler(&mDiskEditHandler);

		mpEditableDiskImage = vdpoly_cast<IATEditableDiskImage *>(image);

		if (mpEditableDiskImage)
			mpEditableDiskImage->AddDiskEditHandler(&mDiskEditHandler);

		Refresh();
	}
}

void ATUIDiskEditorDiskView::RefreshImage() {
	Refresh();
}

void ATUIDiskEditorDiskView::SetToolMode(ATUIDiskEditorToolMode mode) {
	mToolMode = mode;
}

void ATUIDiskEditorDiskView::SetViewMode(ATDiskEditorViewMode viewMode) {
	if (mViewMode != viewMode) {
		mViewMode = viewMode;

		OnSize();
		ReprocessDiskImage();
	}
}

sint32 ATUIDiskEditorDiskView::GetSelectedVirtIndex() const {
	if (mSelectedSectorInfoIndex < 0 || (uint32)mSelectedSectorInfoIndex >= mSectors.size())
		return -1;

	return mSectors[mSelectedSectorInfoIndex].mVSecIndex;
}

sint32 ATUIDiskEditorDiskView::GetSelectedPhysIndex() const {
	if (mSelectedSectorInfoIndex < 0 || (uint32)mSelectedSectorInfoIndex >= mSectors.size())
		return -1;

	return mSectors[mSelectedSectorInfoIndex].mPSecIndex;
}

bool ATUIDiskEditorDiskView::HasSelection() const {
	return mSelectedSectorInfoIndex >= 0;
}

void ATUIDiskEditorDiskView::ClearSelection() {
	SetSelectedSectorInfo(-1);
}

void ATUIDiskEditorDiskView::SetSelectedPhysIndex(uint32 physIndex) {
	for(const SectorInfo& si : mSectors) {
		if (si.mPSecIndex == physIndex) {
			SetSelectedSectorInfo((sint32)(&si - mSectors.data()));
			return;
		}
	}

	SetSelectedSectorInfo(-1);
}

void ATUIDiskEditorDiskView::SetOnSelectionChanged(vdfunction<void(sint32, sint32)> fn) {
	mpOnSelectionChanged = std::move(fn);
}

void ATUIDiskEditorDiskView::SetOnPushUndo(vdfunction<void(vdrefptr<ATUIDiskEditorAction>)> fn) {
	mpOnPushUndo = std::move(fn);
}

void ATUIDiskEditorDiskView::SetOnEditSector(vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> fn) {
	mpOnEditSector = std::move(fn);
}

void ATUIDiskEditorDiskView::SetSectorMode(ATDiskEditorSectorMode sectorMode) {
	mSectorMode = sectorMode;
}

void ATUIDiskEditorDiskView::SetSectorOrderColoringEnabled(bool enabled) {
	if (mbSectorOrderColoringEnabled != enabled) {
		mbSectorOrderColoringEnabled = enabled;

		InvalidateDiskImage();
	}
}

void ATUIDiskEditorDiskView::SetSectorErrorColoringEnabled(bool enabled) {
	if (mbSectorErrorColoringEnabled != enabled) {
		mbSectorErrorColoringEnabled = enabled;

		InvalidateDiskImage();
	}
}

void ATUIDiskEditorDiskView::Refresh() {
	CancelCurrentTool();
	ReprocessDiskImage();
}

void ATUIDiskEditorDiskView::OnCreate() {
	VDCreateDisplaySystemFont(12.0f, false, "MS Shell Dlg", ~mpTextFont);
}

void ATUIDiskEditorDiskView::OnDestroy() {
}

void ATUIDiskEditorDiskView::OnSize() {
	const vdsize32 sz = GetClientSize();
	mPixelsToDips = 96.0f / (float)ATUIGetWindowDpiW32(GetWindowHandle());

	vdrect32 newDiskArea;
	if (mViewMode == ATDiskEditorViewMode::Disk) {
		const sint32 minsz = std::min<sint32>(sz.w, sz.h);
		newDiskArea.left = (sz.w - minsz) >> 1;
		newDiskArea.top = (sz.h - minsz) >> 1;
		newDiskArea.right = newDiskArea.left + minsz;
		newDiskArea.bottom = newDiskArea.top + minsz;
	} else {
		newDiskArea.left = 0;
		newDiskArea.top = 0;
		newDiskArea.right = sz.w;
		newDiskArea.bottom = sz.h;
	}

	if (mDiskArea != newDiskArea) {
		mDiskArea = newDiskArea;

		InvalidateDiskImage();
	}

	RecomputeGridGeometry();

	Invalidate();
}

void ATUIDiskEditorDiskView::OnPaint(IVDDisplayRenderer& rdr) {
	switch(mViewMode) {
		case ATDiskEditorViewMode::Disk:
		case ATDiskEditorViewMode::Linear:
			PaintDisc(rdr);
			break;

		case ATDiskEditorViewMode::Grid:
			PaintGrid(rdr);
			break;
	}

	if (!mHoverTipText.empty()) {
		IVDDisplayRendererGDI& rdr2 = static_cast<IVDDisplayRendererGDI&>(rdr);

		rdr.SetColorRGB(0xFF404040);
		rdr.FillRect(mHoverTipArea.left, mHoverTipArea.top, mHoverTipArea.width(), mHoverTipArea.height());

		rdr2.SetTextFont(*mpTextFont);
		rdr2.SetTextBkTransp();
		rdr2.SetTextColorRGB(0xFFFFFF);
		rdr2.SetTextAlignment();
		rdr2.DrawTextSpan(mHoverTipArea.left + 2, mHoverTipArea.top + 2, mHoverTipText.c_str(), (uint32)mHoverTipText.size());
	}
}

struct ATUIDiskEditorDiskView::SectorColorizer {
	SectorColorizer(const ATUIDiskEditorDiskView& parent)
		: mbDoHighlighting(parent.mpCurrentTool != nullptr)
		, mbSectorOrderColoringEnabled(parent.mbSectorOrderColoringEnabled && parent.mViewMode != ATDiskEditorViewMode::Grid)
		, mbSectorErrorColoringEnabled(parent.mbSectorErrorColoringEnabled && parent.mViewMode != ATDiskEditorViewMode::Grid)
		, mbSectorParityColoringEnabled(parent.mbSectorOrderColoringEnabled && parent.mViewMode == ATDiskEditorViewMode::Grid)
	{
	}

	uint32 operator()(const SectorInfo& sectorInfo) const {
		static constexpr VDPackedColorARGB8 kColor1 { 0xFF006B05 };
		static constexpr VDPackedColorARGB8 kColor2 { 0xFFABCC00 };

		uint32 c = (uint32)kColor1;

		if (mbSectorParityColoringEnabled) {
			static constexpr uint32 kParityColorTable[2][2] {
				(uint32)kColor1,
				(uint32)VDPackedColorARGB8::Lerp(kColor1, kColor2, 0.20f),
				(uint32)VDPackedColorARGB8::Lerp(kColor1, kColor2, 0.80f),
				(uint32)kColor2,
			};

			c = kParityColorTable[sectorInfo.mTrack & 1][sectorInfo.mVSecIndex & 1];
		} else {
			c = (uint32)VDPackedColorARGB8::Lerp(
				kColor1,
				kColor2,
				mbSectorOrderColoringEnabled ? sectorInfo.mSectorColorFade : 0.5f
			);
		}

		if (sectorInfo.mPhysInfo.mFDCStatus != 0xFF && mbSectorErrorColoringEnabled)
			c = 0xFFFF0000;

		if (mbDoHighlighting) {
			switch(sectorInfo.mHighlightMode) {
				case HighlightMode::None:
					break;

				case HighlightMode::Base:
					c = (c & 0x7F7F7F) + 0xFF808080;
					break;

				case HighlightMode::Secondary:
					c = ((c & 0xFC00FC) >> 2)
						+ ((c & 0xFE0000) >> 1)
						+ 0xFF0080C0;
					break;
			}
		}

		return c;
	}

	const bool mbDoHighlighting;
	const bool mbSectorOrderColoringEnabled;
	const bool mbSectorErrorColoringEnabled;
	const bool mbSectorParityColoringEnabled;
};

void ATUIDiskEditorDiskView::PaintGrid(IVDDisplayRenderer& rdr) {
	rdr.SetColorRGB(0);
	rdr.Clear();

	if (mGridCellSize <= 0)
		return;

	sint32 gridX = 0;
	sint32 gridY = 0;
	const SectorColorizer sectorColorizer(*this);

	sint32 secInfoIndex = 0;
	for(const auto& sectorInfo : mSectors) {
		uint32 c = sectorColorizer(sectorInfo);

		if (secInfoIndex == mHighlightedSectorInfo && !mpCurrentTool)
			c = ((c & 0xFEFEFE) >> 1) + 0x808080;

		rdr.SetColorRGB(c);
		rdr.FillRectF(
			vdfloat2 { (float)gridX + 0.05f, (float)gridY + 0.05f } * mGridCellSize,
			vdfloat2 { 0.90f, 0.90f } * mGridCellSize
		);

		if (++gridX >= mGridWidth) {
			gridX = 0;
			++gridY;
		}

		++secInfoIndex;
	}

	if ((uint32)mSelectedSectorInfoIndex < mSectors.size()) {
		const uint32 strokeColor = 0xFFFF0000;

		sint32 selX = mSelectedSectorInfoIndex % mGridWidth;
		sint32 selY = mSelectedSectorInfoIndex / mGridWidth;

		vdfloat2 selPos {
			(float)selX + 0.05f, (float)selY + 0.05f
		};

		rdr.SetColorRGB(strokeColor);
		rdr.DrawRectF(selPos * mGridCellSize, vdfloat2 { 0.90f, 0.90f } * mGridCellSize);
	}
}

void ATUIDiskEditorDiskView::PaintDisc(IVDDisplayRenderer& rdr) {
	const sint32 discAreaW = mDiskArea.width();
	const sint32 discAreaH = mDiskArea.height();

	if (discAreaW <= 0 || discAreaH <= 0) {
		rdr.SetColorRGB(0);
		rdr.Clear();
		return;
	}

	UpdateDiskImage();

	rdr.Blt(mDiskArea.left, mDiskArea.top, mDiskImageBufferView);

	rdr.SetColorRGB(0xFF000000);
	rdr.FillRect(0, 0, mWidth, mDiskArea.top);
	rdr.FillRect(0, mDiskArea.top, mDiskArea.left, mDiskArea.bottom - mDiskArea.top);
	rdr.FillRect(mDiskArea.right, mDiskArea.top, mWidth - mDiskArea.right, mDiskArea.bottom - mDiskArea.top);
	rdr.FillRect(0, mDiskArea.bottom, mWidth, mHeight - mDiskArea.bottom);
}

bool ATUIDiskEditorDiskView::OnMouseDown(const vdpoint32& pt, int button) {
	Focus();

	if (button == 1) {
		const sint32 siIndex = FindSectorInfoByPoint(pt);

		if (mpOnEditSector && siIndex >= 0) {
			const SectorInfo& si = mSectors[siIndex];

			mpOnEditSector(si.mVSecIndex, si.mPSecIndex);
		}

		return true;
	}

	if (button == 0) {
		sint32 siIndex = FindSectorInfoByPoint(pt);

		if (siIndex >= 0) {
			SetSelectedSectorInfo(siIndex);

			switch(mToolMode) {
				case ATUIDiskEditorToolMode::Select:
				default:
					mpCurrentTool = nullptr;
					break;

				case ATUIDiskEditorToolMode::Shift:
					mpCurrentTool = new SectorShiftTool(*this);
					break;

				case ATUIDiskEditorToolMode::Spread:
					mpCurrentTool = new SectorSpreadTool(*this);
					break;

				case ATUIDiskEditorToolMode::Skew:
					mpCurrentTool = new TrackSkewTool(*this);
					break;
			}

			if (mpCurrentTool) {
				GetSectorsForSelectionMode(mpCurrentTool->mSectorInfoIndices, siIndex);

				mpCurrentTool->mInitialPt = pt;
				mpCurrentTool->mLastPt = pt;
				mpCurrentTool->mCurrentPt = pt;
				mpCurrentTool->Begin();

				SetCapture();

				InvalidateDiskImage();
			}
		} else {
			SetSelectedSectorInfo(-1);
		}

		return true;
	}

	return false;
}

bool ATUIDiskEditorDiskView::OnMouseDblClk(const vdpoint32& pt, int button) {
	Focus();

	if (button == 0) {
		const sint32 siIndex = FindSectorInfoByPoint(pt);

		if (mpOnEditSector && siIndex >= 0) {
			const SectorInfo& si = mSectors[siIndex];

			mpOnEditSector(si.mVSecIndex, si.mPSecIndex);
		}

		return true;
	}

	return false;
}

bool ATUIDiskEditorDiskView::OnMouseUp(const vdpoint32& pt, int button) {
	if (button == 0) {
		if (mpCurrentTool) {
			mpCurrentTool->mLastPt = mpCurrentTool->mCurrentPt;
			mpCurrentTool->mCurrentPt = pt;
			mpCurrentTool->End();

			CommitCurrentTool();
		}
	}

	return false;
}

void ATUIDiskEditorDiskView::OnMouseMove(const vdpoint32& pt) {
	if (mpCurrentTool) {
		mpCurrentTool->mLastPt = mpCurrentTool->mCurrentPt;
		mpCurrentTool->mCurrentPt = pt;
		mpCurrentTool->Move();
	} else {
		SetHighlightedSector(FindSectorInfoByPoint(pt));
	}
}

void ATUIDiskEditorDiskView::OnMouseLeave() {
	SetHighlightedSector(-1);
}

void ATUIDiskEditorDiskView::OnCaptureLost() {
	CancelCurrentTool();
}

bool ATUIDiskEditorDiskView::OnKeyDown(const ATUIKeyEvent& event) {
	switch(event.mVirtKey) {
		case kATUIVK_Left:
			if (!HasSelection())
				SelectFirstSector();
			else {
				SelectBestSector(
					[&cur = mSectors[mSelectedSectorInfoIndex]](const SectorInfo& si) -> int {
						if (cur.mTrack != si.mTrack || &cur == &si)
							return 0;

						float distance = si.mAngPos - cur.mAngPos;
						distance -= floorf(distance);

						return 1 + (int)(0x1p20f * distance);
					}
				);
			}
			break;

		case kATUIVK_Right:
			if (!HasSelection())
				SelectFirstSector();
			else {
				SelectBestSector(
					[&cur = mSectors[mSelectedSectorInfoIndex]](const SectorInfo& si) -> int {
						if (cur.mTrack != si.mTrack || &cur == &si)
							return 0;

						float distance = cur.mAngPos - si.mAngPos;
						distance -= floorf(distance);

						return 1 + (int)(0x1p20f * distance);
					}
				);
			}
			break;

		case kATUIVK_Up:
			if (!HasSelection())
				SelectFirstSector();
			else {
				SelectBestSector(
					[&cur = mSectors[mSelectedSectorInfoIndex]](const SectorInfo& si) -> int {
						if (cur.mTrack <= si.mTrack || &cur == &si)
							return 0;

						float distance = si.mAngPos - cur.mAngPos;
						distance -= floorf(distance);

						if (distance > 0.5f)
							distance = 1.0f - distance;

						return 1 + (int)(0x1p20f * (1.0f - distance)) + ((1023 - cur.mTrack + si.mTrack) << 21);
					}
				);
			}
			break;

		case kATUIVK_Down:
			if (!HasSelection())
				SelectFirstSector();
			else {
				SelectBestSector(
					[&cur = mSectors[mSelectedSectorInfoIndex]](const SectorInfo& si) -> int {
						if (cur.mTrack >= si.mTrack || &cur == &si)
							return 0;

						float distance = si.mAngPos - cur.mAngPos;
						distance -= floorf(distance);

						if (distance > 0.5f)
							distance = 1.0f - distance;

						return 1 + (int)(0x1p20f * (1.0f - distance)) + ((1023 - si.mTrack + cur.mTrack) << 21);
					}
				);
			}
			return true;
	}
	return false;
}

void ATUIDiskEditorDiskView::OnDiskImageEdited(ATDiskEditEvent event, uint32 vsecIndex, uint32 psecIndex) {
	if (mInhibitDiskImageEditHandler || event != ATDiskEditEvent::PhysSectorChanged)
		return;

	const auto it = mPSecIndexToSectorInfo.find(psecIndex);

	if (it == mPSecIndexToSectorInfo.end())
		return;

	SectorInfo& si = mSectors[it->second];

	ATDiskPhysicalSectorInfo psi {};
	mpEditableDiskImage->GetPhysicalSectorInfo(psecIndex, psi);

	if (si.mPhysInfo != psi)
		UpdateSectorInfoFromPhysSector(it->second, psi);
}

void ATUIDiskEditorDiskView::CancelCurrentTool() {
	CancelSectorChanges();

	ReleaseCapture();
	mpCurrentTool = nullptr;
	Invalidate();
}

void ATUIDiskEditorDiskView::CommitCurrentTool() {
	CommitSectorChanges();

	mpCurrentTool = nullptr;
	Invalidate();

	ReleaseCapture();
}

void ATUIDiskEditorDiskView::SelectFirstSector() {
	SelectBestSector(
		[](const SectorInfo& si) -> int {
			return si.mSector + (si.mTrack << 7);
		}
	);
}

void ATUIDiskEditorDiskView::SelectBestSector(vdfunction<int(const SectorInfo&)> scoringFn) {
	sint32 bestIdx = -1;
	int bestScore = 0;

	for(const SectorInfo& si : mSectors) {
		int score = scoringFn(si);

		if (score <= 0)
			continue;

		if (score > bestScore) {
			bestScore = score;
			bestIdx = (sint32)(&si - mSectors.data());
		}
	}

	if (bestIdx >= 0)
		SetSelectedSectorInfo(bestIdx);
}

void ATUIDiskEditorDiskView::SetSelectedSectorInfo(sint32 sectorInfoIndex) {
	if (!mpDiskImage || (uint32)sectorInfoIndex >= mSectors.size())
		sectorInfoIndex = -1;

	if (mSelectedSectorInfoIndex != sectorInfoIndex) {
		InvalidateDiskImageForSector(mSelectedSectorInfoIndex, 3.0f);

		mSelectedSectorInfoIndex = sectorInfoIndex;

		InvalidateDiskImageForSector(mSelectedSectorInfoIndex, 3.0f);

		if (mpOnSelectionChanged) {
			if (sectorInfoIndex >= 0) {
				const SectorInfo& si = mSectors[sectorInfoIndex];

				mpOnSelectionChanged(si.mVSecIndex, si.mPSecIndex);
			} else {
				mpOnSelectionChanged(-1, -1);
			}
		}
	}
}

sint32 ATUIDiskEditorDiskView::FindSectorInfoByPoint(const vdpoint32& pt) const {
	switch(mViewMode) {
		case ATDiskEditorViewMode::Disk:
			return FindSectorInfoByPointDiskView(pt);

		case ATDiskEditorViewMode::Linear:
			return FindSectorInfoByPointLinearView(pt);

		case ATDiskEditorViewMode::Grid:
			return FindSectorInfoByPointGridView(pt);

		default:
			return -1;
	}

}

sint32 ATUIDiskEditorDiskView::FindSectorInfoByPointDiskView(const vdpoint32& pt) const {
	if (mDiskArea.empty() || mTrackSpacing == 0)
		return -1;

	const vdfloat2 ptf = ClientToViewport(pt);
	const vdfloat2 discTL { (float)mDiskArea.left, (float)mDiskArea.top };
	const vdfloat2 discBR { (float)mDiskArea.right, (float)mDiskArea.bottom };
	vdfloat2 ptdisc = (ptf - discTL) / (discBR - discTL) * 2.0f - 1.0f;

	float trackf = (ptdisc.length() - mTrackPos0) / mTrackSpacing;
	int track = VDRoundToInt(trackf);

	if (track < 0)
		return -1;

	float angPos = atan2f(ptdisc.y, ptdisc.x) / nsVDMath::kfTwoPi;

	angPos -= floorf(angPos);

	sint32 secInfoIdx = 0;
	for(const SectorInfo& si : mSectors) {
		if (si.mTrack == (uint32)track) {
			float offset = angPos - si.mAngPos;

			if (offset - floorf(offset) < si.mAngLen) {
				return secInfoIdx;
			}
		}

		++secInfoIdx;
	}

	return -1;
}

sint32 ATUIDiskEditorDiskView::FindSectorInfoByPointLinearView(const vdpoint32& pt) const {
	if (mDiskArea.empty() || !mDiskArea.contains(pt) || mTrackSpacing <= 0.0f)
		return -1;

	const vdfloat2 relPt {
		(float)(pt.x - mDiskArea.left) / (float)mDiskArea.width() * 2.0f - 1.0f,
		(float)(pt.y - mDiskArea.top) / (float)mDiskArea.height() * 2.0f - 1.0f
	};

	const sint32 track = VDRoundToInt32((relPt.y - mTrackPos0) / mTrackSpacing);
	const float angPos = relPt.x * 0.5f + 0.5f;

	sint32 secInfoIdx = 0;
	for(const SectorInfo& si : mSectors) {
		if (si.mTrack == (uint32)track) {
			float offset = angPos - si.mAngPos;

			if (offset - floorf(offset) < si.mAngLen) {
				return secInfoIdx;
			}
		}

		++secInfoIdx;
	}

	return -1;
}

sint32 ATUIDiskEditorDiskView::FindSectorInfoByPointGridView(const vdpoint32& pt) const {
	if (mGridCellSize <= 0)
		return -1;

	vdfloat2 ptf = vdfloat2 { (float)pt.x, (float)pt.y } / (float)mGridCellSize;
	sint32 x = (sint32)floorf(ptf.x);
	sint32 y = (sint32)floorf(ptf.y);

	if (x >= mGridWidth || y >= mGridHeight)
		return -1;

	sint32 secIdx = x + y * mGridWidth;
	if (secIdx >= (sint32)mSectors.size())
		return -1;

	return secIdx;
}

// Compute the list of sectors to include for the given selection mode, given a base sector
// selection. Always includes the base sector as the first entry.
void ATUIDiskEditorDiskView::GetSectorsForSelectionMode(vdfastvector<uint32>& sectorInfoIndices, uint32 baseSectorInfoIndex) const {
	sectorInfoIndices.clear();
	sectorInfoIndices.push_back(baseSectorInfoIndex);

	if (mSectorMode == ATDiskEditorSectorMode::Single)
		return;

	const uint32 n = mSectors.size();
	const SectorInfo& baseSectorInfo = mSectors[baseSectorInfoIndex];

	switch(mSectorMode) {
		case ATDiskEditorSectorMode::Single:
			// never actually hit (already handled above)
			break;

		case ATDiskEditorSectorMode::RestOfTrack:
			for(uint32 i = 0; i < n; ++i) {
				const SectorInfo& si2 = mSectors[i];

				if (si2.mTrack == baseSectorInfo.mTrack && si2.mAngPos >= baseSectorInfo.mAngPos && i != baseSectorInfoIndex)
					sectorInfoIndices.push_back(i);
			}
			break;

		case ATDiskEditorSectorMode::EntireTrack:
			for(uint32 i = 0; i < n; ++i) {
				const SectorInfo& si2 = mSectors[i];

				if (si2.mTrack == baseSectorInfo.mTrack && i != baseSectorInfoIndex)
					sectorInfoIndices.push_back(i);
			}
			break;

		case ATDiskEditorSectorMode::RestOfDisk:
			for(uint32 i = 0; i < n; ++i) {
				const SectorInfo& si2 = mSectors[i];

				if (si2.mTrack >= baseSectorInfo.mTrack && i != baseSectorInfoIndex)
					sectorInfoIndices.push_back(i);
			}
			break;

		case ATDiskEditorSectorMode::EntireDisk:
			for(uint32 i = 0; i < n; ++i) {
				if (i != baseSectorInfoIndex)
					sectorInfoIndices.push_back(i);
			}
			break;
	}
}

void ATUIDiskEditorDiskView::SetHighlightedSector(sint32 sectorInfoIndex) {
	if (mHighlightedSectorInfo != sectorInfoIndex) {
		for(uint32 idx : mHighlightedSectorIndices) {
			mSectors[idx].mHighlightMode = HighlightMode::None;

			InvalidateDiskImageForSector(idx);
		}

		mHighlightedSectorInfo = sectorInfoIndex;

		ClearHoverTip();

		mHighlightedSectorIndices.clear();
		if (sectorInfoIndex >= 0) {
			GetSectorsForSelectionMode(mHighlightedSectorIndices, (uint32)sectorInfoIndex);

			auto& priSecInfo = mSectors[(uint32)sectorInfoIndex];
			priSecInfo.mHighlightMode = HighlightMode::Base;
			InvalidateDiskImageForSector(sectorInfoIndex);

			vdpoint32 pt { 0, 0 };

			if (mViewMode == ATDiskEditorViewMode::Grid) {
				if (mGridWidth > 0) {
					sint32 col = sectorInfoIndex % mGridWidth;
					sint32 row = sectorInfoIndex / mGridWidth;
					pt.x = mGridCellSize * col + (mGridCellSize >> 1);
					pt.y = mGridCellSize * row + (mGridCellSize >> 1);
				}
			} else {
				pt = GetClientPtForDiskPos(priSecInfo.mCenterPos);
			}

			SetHoverTipF(pt, L"VSec %u (track %u, sector %u)", priSecInfo.mVSecIndex + 1, priSecInfo.mTrack, priSecInfo.mSector);

			if (!mHighlightedSectorIndices.empty()) {
				for(uint32 idx : vdspan(mHighlightedSectorIndices).subspan(1)) {
					mSectors[idx].mHighlightMode = HighlightMode::Secondary;
					InvalidateDiskImageForSector(idx);
				}
			}
		}
	}
}

void ATUIDiskEditorDiskView::ReprocessDiskImage() {
	mSectors.clear();
	mPSecIndexToSectorInfo.clear();
	mTrackPaths.clear();

	if (mpDiskImage) {
		const auto& geometry = mpDiskImage->GetGeometry();

		static constexpr float kTrackOuterRadius = 0.95;
		static constexpr float kTrackInnerRadius = 0.30f;

		mTrackSpacing = 0.0f;
		if (geometry.mTrackCount > 0) {
			if (mViewMode == ATDiskEditorViewMode::Disk)
				mTrackSpacing = (kTrackInnerRadius - kTrackOuterRadius) / (float)geometry.mTrackCount;
			else
				mTrackSpacing = 2.0f / (float)geometry.mTrackCount;
		}

		if (mViewMode == ATDiskEditorViewMode::Disk)
			mTrackPos0 = kTrackOuterRadius;
		else
			mTrackPos0 = mTrackSpacing * 0.5f - 1.0f;

		mTrackHalfWidth = mTrackSpacing * 0.4f;

		const uint32 vsecCount = mpDiskImage->GetVirtualSectorCount();
		const uint32 numTotalTracks = (mpDiskImage->GetVirtualSectorCount() + geometry.mSectorsPerTrack - 1) / geometry.mSectorsPerTrack;
		const uint32 numTracksPerSide = geometry.mSideCount > 1 ? (numTotalTracks + 1) / 2 : numTotalTracks;

		for(uint32 track = 0; track < numTracksPerSide; ++track) {
			const float r = mTrackPos0 + mTrackSpacing * (float)track;
			const float r1 = r - mTrackHalfWidth;
			const float r2 = r + mTrackHalfWidth;

			VDPixmapPath path;

			if (mViewMode == ATDiskEditorViewMode::Disk) {
				path.Begin(vdfloat2{r1, 0});
				path.ArcTo(vdfloat2{-r1, 0}, vdfloat2{r1, r1}, 0, true, false);
				path.ArcTo(vdfloat2{r1, 0}, vdfloat2{r1, r1}, 0, true, false);
				path.EndClosed();
				path.Begin(vdfloat2{r2, 0});
				path.ArcTo(vdfloat2{-r2, 0}, vdfloat2{r2, r2}, 0, false, false);
				path.ArcTo(vdfloat2{r2, 0}, vdfloat2{r2, r2}, 0, false, false);
				path.EndClosed();
			} else {
				path.Begin(vdfloat2(-1.0f, r1));
				path.RectangleTo(vdfloat2(2.0f, r2), false);
				path.EndClosed();
			}

			path.Finalize();

			mTrackPaths.emplace_back(
				GetDisplayRenderer()->CreatePath(std::move(path))
			);
		}

		for(uint32 vsecIndex = 0; vsecIndex < vsecCount; ++vsecIndex) {
			const uint32 track = vsecIndex / geometry.mSectorsPerTrack;
			const uint32 sector = vsecIndex % geometry.mSectorsPerTrack + 1;

			if (track >= numTracksPerSide)
				break;

			for(const auto& psecInfo : mpDiskImage->GetPhysicalSectorsForVirtualSector(vsecIndex)) {
				const uint32 sectorInfoIndex = (uint32)mSectors.size();

				mPSecIndexToSectorInfo[psecInfo.mPhysIndex] = sectorInfoIndex;

				mSectors.emplace_back();
				SectorInfo& si = mSectors.back();

				si.mVSecIndex = vsecIndex;
				si.mPSecIndex = psecInfo.mPhysIndex;
				si.mTrack = track;
				si.mSector = sector;

				// Estimate sectors per track based on the sector size and density, instead of using
				// the geometry. This works better with mixed tracks. It doesn't work as well for
				// tracks using long sectors for protection instead of storage, but for those tracks
				// we'd normally be highlighting the sectors red anyway.
				const uint32 sectorSize = psecInfo.mPhysInfo.mPhysicalSize;
				uint32 sectorsPerTrack = 0;

				if (psecInfo.mPhysInfo.mbMFM) {
					if (sectorSize <= 128)
						sectorsPerTrack = 26;
					else if (sectorSize <= 256)
						sectorsPerTrack = 18;
					else if (sectorSize <= 512)
						sectorsPerTrack = 9;
					else if (sectorSize <= 1024)
						sectorsPerTrack = 5;
				} else {
					if (sectorSize <= 128)
						sectorsPerTrack = 18;
					else if (sectorSize <= 256)
						sectorsPerTrack = 10;
					else if (sectorSize <= 512)
						sectorsPerTrack = 5;
					else if (sectorSize <= 1024)
						sectorsPerTrack = 2;
				}

				if (geometry.mbHighDensity)
					sectorsPerTrack *= 2;

				uint32 spt = std::max<uint32>(4, sectorsPerTrack);

				si.mSectorColorFade = (float)((sector - 1) % spt) / (float)(spt - 1);

				UpdateSectorInfoFromPhysSector(sectorInfoIndex, psecInfo.mPhysInfo);
			}
		}
	}

	RecomputeGridGeometry();
	InvalidateDiskImage();
	Invalidate();
}

void ATUIDiskEditorDiskView::UpdateSectorInfoFromPhysSector(uint32 sectorInfoIndex, const ATDiskPhysicalSectorInfo& psi) {
	auto& si = mSectors[sectorInfoIndex];
	const auto& geometry = mpDiskImage->GetGeometry();

	static constexpr float kFMSecondsPerByte = 64.0f / 1000000.0f;

	// 4us at 288 RPM
	float angByteLength = kFMSecondsPerByte * (geometry.mbHighDensity ? 0.5f * 360.0f / 60.0f : 288.0f / 60.0f);

	if (geometry.mbMFM)
		angByteLength *= 0.5f;

	const float angSectorLength = angByteLength * (float)(20 + psi.mPhysicalSize);
	float angPos1 = psi.mRotPos;
	float angPos2 = angPos1 + angSectorLength;

	si.mAngPos = angPos1 - floorf(angPos1);
	si.mAngLen = angSectorLength;
	si.mPhysInfo = psi;

	const float r = (mTrackPos0 + mTrackSpacing * (float)si.mTrack);
	const float r1 = r - mTrackHalfWidth;
	const float r2 = r + mTrackHalfWidth;

	VDPixmapPath path;

	if (mViewMode == ATDiskEditorViewMode::Disk) {
		const float angPos3 = (angPos1 + angPos2) * 0.5f;
		si.mCenterPos = vdfloat2 { cosf(angPos3 * nsVDMath::kfTwoPi), sinf(angPos3 * nsVDMath::kfTwoPi) } * ((r1 + r2) * 0.5f);

		vdfloat2 vec1 { cosf(angPos1 * nsVDMath::kfTwoPi), sinf(angPos1 * nsVDMath::kfTwoPi) };
		vdfloat2 vec2 { cosf(angPos2 * nsVDMath::kfTwoPi), sinf(angPos2 * nsVDMath::kfTwoPi) };
		path.Begin(vec1 * r2);
		path.ArcTo(vec2 * r2, vdfloat2 { r2, r2 }, 0, false, false);
		path.LineTo(vec2 * r1);
		path.ArcTo(vec1 * r1, vdfloat2 { r1, r1 }, 0, true, false);
		path.EndClosed();
	} else {
		vdfloat2 rectPos { si.mAngPos * 2.0f - 1.0f, r1 };
		vdfloat2 rectSize { si.mAngLen * 2.0f, mTrackHalfWidth * 2.0f };

		si.mCenterPos = rectPos + rectSize * 0.5f;

		if (si.mCenterPos.x > 1.0f)
			si.mCenterPos.x -= 2.0f;

		path.Begin(rectPos);
		path.RectangleTo(rectPos + rectSize, false);
		path.EndClosed();

		rectPos.x -= 2.0f;
		path.Begin(rectPos);
		path.RectangleTo(rectPos + rectSize, false);
		path.EndClosed();
	}

	path.Finalize();

	InvalidateDiskImageForPath(si.mpPath);

	si.mpPath = GetDisplayRenderer()->CreatePath(std::move(path));

	InvalidateDiskImageForPath(si.mpPath);
}

const ATDiskPhysicalSectorInfo& ATUIDiskEditorDiskView::GetSectorOverlayInfo(sint32 sectorInfoIndex) const {
	auto it = mSectorOverlays.find(sectorInfoIndex);
	if (it != mSectorOverlays.end())
		return it->second.mOverlay;

	return mSectors[sectorInfoIndex].mPhysInfo;
}

ATUIDiskEditorDiskView::SectorOverlay& ATUIDiskEditorDiskView::LockSectorOverlay(sint32 sectorInfoIndex) {
	auto r = mSectorOverlays.insert(sectorInfoIndex);

	if (r.second) {
		r.first->second.mpSectorInfo = &mSectors[sectorInfoIndex];
		r.first->second.mBase = r.first->second.mpSectorInfo->mPhysInfo;
		r.first->second.mOverlay = r.first->second.mBase;
	}

	return r.first->second;
}

void ATUIDiskEditorDiskView::UnlockSectorOverlay(sint32 sectorInfoIndex) {
	auto it = mSectorOverlays.find(sectorInfoIndex);

	UpdateSectorInfoFromPhysSector(sectorInfoIndex, it->second.mOverlay);
}

void ATUIDiskEditorDiskView::CancelSectorChanges() {
	if (!mSectorOverlays.empty()) {
		for(const auto& [sectorInfoIndex, overlay] : mSectorOverlays) {
			UpdateSectorInfoFromPhysSector(sectorInfoIndex, overlay.mBase);
		}

		mSectorOverlays.clear();

		Invalidate();
	}
}

void ATUIDiskEditorDiskView::CommitSectorChanges() {
	if (mpEditableDiskImage && !mSectorOverlays.empty()) {
		vdrefptr<ATUIDiskEditorActionUpdatePSecInfos> undoAction;

		if (mpOnPushUndo)
			undoAction = new ATUIDiskEditorActionUpdatePSecInfos;

		for (const auto& [sectorInfoIndex, overlay] : mSectorOverlays) {
			const SectorInfo& si = mSectors[sectorInfoIndex];
			if (!mpEditableDiskImage->IsValidPhysicalSector(si.mPSecIndex))
				continue;

			ATDiskPhysicalSectorInfo original;
			mpEditableDiskImage->GetPhysicalSectorInfo(si.mPSecIndex, original);
			if (original.mRotPos != overlay.mBase.mRotPos || original.mRotPos == overlay.mOverlay.mRotPos)
				continue;

			auto updated = original;
			updated.mRotPos = overlay.mOverlay.mRotPos;
			++mInhibitDiskImageEditHandler;
			mpEditableDiskImage->UpdatePhysicalSector(si.mPSecIndex, updated);
			--mInhibitDiskImageEditHandler;

			if (undoAction) {
				auto& edit = undoAction->mSectorEdits.emplace_back();
				edit.mVirtIndex = si.mVSecIndex;
				edit.mPhysIndex = si.mPSecIndex;
				edit.mPhysInfo = original;
				mpEditableDiskImage->GetPhysicalSectorInfo(si.mPSecIndex, edit.mExpectedInfo);
			}
		}

		if (mpOnPushUndo && !undoAction->mSectorEdits.empty()) {
			size_t n = undoAction->mSectorEdits.size();

			if (n > 1)
				undoAction->mLabel.sprintf(L"Edit %u Sectors", n);
			else
				undoAction->mLabel.sprintf(L"Edit Sector %zu", undoAction->mSectorEdits.front().mVirtIndex + 1);

			mpOnPushUndo(std::move(undoAction));
		}
	}

	mSectorOverlays.clear();
}

void ATUIDiskEditorDiskView::RecomputeGridGeometry() {
	if (mViewMode != ATDiskEditorViewMode::Grid)
		return;

	const uint32 vsec = mpDiskImage ? mpDiskImage->GetVirtualSectorCount() : 0;

	mGridWidth = 0;
	mGridHeight = 0;
	mGridCellSize = 0;

	if (vsec > 0 && !mDiskArea.empty()) {
		const float diskWidth = mDiskArea.right;
		const float diskHeight = mDiskArea.bottom;
		const float aspect = diskWidth / diskHeight;
		const float estGridWidth = std::clamp<float>(sqrtf((float)vsec * aspect), 1.0f, (float)vsec);

		mGridCellSize = std::clamp<sint32>(diskWidth / VDCeilToInt32(estGridWidth), 1, 1000);
		mGridWidth = (sint32)(diskWidth / mGridCellSize);
		mGridHeight = (sint32)(diskHeight / mGridCellSize);
	}
}

vdpoint32 ATUIDiskEditorDiskView::GetClientPtForDiskPos(const vdfloat2& diskPos) const {
	const sint32 x = mDiskArea.left + VDRoundToInt32((float)mDiskArea.width() * (diskPos.x * 0.5f + 0.5f));
	const sint32 y = mDiskArea.top + VDRoundToInt32((float)mDiskArea.height() * (diskPos.y * 0.5f + 0.5f));

	return vdpoint32(x, y);
}

void ATUIDiskEditorDiskView::ClearHoverTip() {
	if (!mHoverTipArea.empty()) {
		InvalidateArea(mHoverTipArea);
		mHoverTipArea.clear();
	}

	mHoverTipText.clear();
}

void ATUIDiskEditorDiskView::SetHoverTip(const vdpoint32& pt, const wchar_t *msg) {
	ClearHoverTip();

	mHoverTipText = msg;

	UpdateHoverTip(pt);
}

void ATUIDiskEditorDiskView::SetHoverTipF(const vdpoint32& pt, const wchar_t *format, ...) {
	ClearHoverTip();

	va_list val;
	va_start(val, format);
	mHoverTipText.clear();
	mHoverTipText.append_vsprintf(format, val);
	va_end(val);

	UpdateHoverTip(pt);
}

void ATUIDiskEditorDiskView::UpdateHoverTip(const vdpoint32& pt) {
	mHoverTipArea.set(0, 0, 0, 0);

	if (!mpTextFont || mHoverTipText.empty())
		return;

	const auto& sz = mpTextFont->MeasureString(mHoverTipText.c_str(), mHoverTipText.size(), true);

	mHoverTipArea.set(pt.x + 4, pt.y + 4, pt.x + sz.w + 8, pt.y + sz.h + 8);

	InvalidateArea(mHoverTipArea);
}

void ATUIDiskEditorDiskView::InvalidateDiskImage() {
	InvalidateDiskImageArea(vdrect32 { 0, 0, mDiskArea.width(), mDiskArea.height() });
}

void ATUIDiskEditorDiskView::InvalidateDiskImageForSector(sint32 sectorInfoIndex, float strokeWidth) {
	if (sectorInfoIndex < 0 || (size_t)sectorInfoIndex >= mSectors.size())
		return;

	if (mViewMode == ATDiskEditorViewMode::Grid) {
		if (mGridWidth > 0) {
			const sint32 col = sectorInfoIndex % mGridWidth;
			const sint32 row = sectorInfoIndex / mGridWidth;
			const sint32 x1 = mDiskArea.left + mGridCellSize * col;
			const sint32 y1 = mDiskArea.top + mGridCellSize * row;
			const sint32 strokeWidthI = VDCeilToInt32(strokeWidth);

			InvalidateArea(
				vdrect32(
					x1 - strokeWidthI,
					y1 - strokeWidthI,
					x1 + mGridCellSize + strokeWidthI,
					y1 + mGridCellSize + strokeWidthI
				)
			);
		}
	} else {
		InvalidateDiskImageForPath(mSectors[sectorInfoIndex].mpPath, strokeWidth);
	}
}

void ATUIDiskEditorDiskView::InvalidateDiskImageForPath(const IVDDisplayPath *path, float strokeWidth) {
	if (!path)
		return;

	const vdrect32f& rf = path->GetPathData().GetBounds();
	const float hw = 0.5f * (float)mDiskArea.width();
	const float hh = 0.5f * (float)mDiskArea.height();

	vdrect32 r {
		VDCeilToInt32((rf.left*hw + hw) - 0.5f - 1.0f - strokeWidth),
		VDCeilToInt32((rf.top*hh + hh) - 0.5f - 1.0f - strokeWidth),
		VDCeilToInt32((rf.right*hw + hw) - 0.5f + 1.0f + strokeWidth),
		VDCeilToInt32((rf.bottom*hh + hh) - 0.5f + 1.0f + strokeWidth),
	};

	InvalidateDiskImageArea(r);
}

void ATUIDiskEditorDiskView::InvalidateDiskImageArea(const vdrect32& r) {
	if (r.empty())
		return;

	bool changed = false;

	sint32 x1 = std::max<sint32>(r.left, 0);
	sint32 y1 = std::max<sint32>(r.top, 0);
	sint32 x2 = std::min<sint32>(r.right, mDiskArea.width());
	sint32 y2 = std::min<sint32>(r.bottom, mDiskArea.height());

	if (mDiskImageDirtyArea.empty()) {
		mDiskImageDirtyArea.set(x1, y1, x2, y2);
		changed = true;
	} else {
		if (x1 >= x2 || y1 >= y2)
			return;

		if (mDiskImageDirtyArea.left > x1) {
			mDiskImageDirtyArea.left = x1;
			changed = true;
		}

		if (mDiskImageDirtyArea.top > y1) {
			mDiskImageDirtyArea.top = y1;
			changed = true;
		}

		if (mDiskImageDirtyArea.right < x2) {
			mDiskImageDirtyArea.right = x2;
			changed = true;
		}

		if (mDiskImageDirtyArea.bottom < y2) {
			mDiskImageDirtyArea.bottom = y2;
			changed = true;
		}
	}

	if (changed)
		InvalidateArea(mDiskImageDirtyArea.translated(mDiskArea.left, mDiskArea.top));
}

void ATUIDiskEditorDiskView::UpdateDiskImage() {
	if (mDiskImageDirtyArea.empty())
		return;

	const sint32 diskAreaW = mDiskArea.width();
	const sint32 diskAreaH = mDiskArea.height();

	if (diskAreaW <= 0 || diskAreaH <= 0)
		return;

	bool bufferChanged = false;
	if (mDiskImageBuffer.w != diskAreaW || mDiskImageBuffer.h != diskAreaH) {
		mDiskImageBuffer.init(diskAreaW, diskAreaH, nsVDPixmap::kPixFormat_XRGB8888);

		mDiskImageDirtyArea.set(0, 0, diskAreaW, diskAreaH);
		bufferChanged = true;
	}

	vdfloat2x2 orientation {
		vdfloat2 { (float)diskAreaW * 0.5f, 0.0f },
		vdfloat2 { 0.0f, (float)diskAreaH * 0.5f }
	};

	vdfloat2 offset = vdfloat2 { (float)diskAreaW, (float)diskAreaH } * 0.5f;

	VDDisplayRendererSoft softrdr;

	softrdr.Begin(mDiskImageBuffer);

	VDVERIFY(softrdr.PushViewport(mDiskImageDirtyArea, 0, 0));

	softrdr.SetColorRGB(0xFF000000);
	softrdr.Clear();

	softrdr.SetColorRGB(0xFF181818);

	for(const auto& trackPath : mTrackPaths) {
		softrdr.FillPath(*trackPath, orientation, offset);
	}

	sint32 idx = 0;
	const SectorColorizer sectorColorizer(*this);

	for(const auto& sectorInfo : mSectors) {
		if (idx != mHighlightedSectorInfo || mpCurrentTool) {
			const uint32 c = sectorColorizer(sectorInfo);

			softrdr.SetColorRGB(c);
			softrdr.FillPath(*sectorInfo.mpPath, orientation, offset);
		}

		++idx;
	}

	if (mHighlightedSectorInfo >= 0 && (uint32)mHighlightedSectorInfo < mSectors.size() && !mpCurrentTool) {
		const auto& sectorInfo = mSectors[mHighlightedSectorInfo];
		const uint32 c = sectorColorizer(sectorInfo);

		softrdr.SetColorRGB(((c & 0xFEFEFE) >> 1) + 0x808080);
		softrdr.FillPath(*sectorInfo.mpPath, orientation, offset);
	}

	if ((uint32)mSelectedSectorInfoIndex < mSectors.size()) {
		softrdr.SetColorRGB(0xFFFF8080);
		softrdr.DrawPath(*mSectors[mSelectedSectorInfoIndex].mpPath, orientation, offset, 3.0f / (float)diskAreaW);
	}

	if (bufferChanged) {
		mDiskImageBufferView.SetImage(mDiskImageBuffer, true);
	} else {
		mDiskImageBufferView.Invalidate(&mDiskImageDirtyArea, 1);
	}

	softrdr.PopViewport();

	mDiskImageDirtyArea.clear();
}
