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

#ifndef f_AT_UIDISKEDITORDISKVIEW_H
#define f_AT_UIDISKEDITORDISKVIEW_H

#include <vd2/VDDisplay/renderer.h>
#include <at/atio/diskimage.h>
#include <at/atnativeui/uinativecontrol.h>
#include "uidiskeditordefs.h"

class ATUIDiskEditorAction;
class IATDiskImage;
class IVDDisplayPath;
class IVDDisplayFont;

class ATUIDiskEditorDiskView final : public ATUINativeControl<
		ATUINativeControlDisplayRenderHandler,
		ATUINativeControlMouseInputHandler,
		ATUINativeControlKeyboardInputHandler
	>,
	public IATUIDiskEditorImageView
{
public:
	ATUIDiskEditorDiskView();
	~ATUIDiskEditorDiskView();

	int AddRef() override;
	int Release() override;

	void SetDiskImage(IATDiskImage *image);
	void RefreshImage();

	void SetToolMode(ATUIDiskEditorToolMode mode);
	void SetViewMode(ATDiskEditorViewMode viewMode);

	sint32 GetSelectedVirtIndex() const;
	sint32 GetSelectedPhysIndex() const;

	bool HasSelection() const override;
	void ClearSelection();
	void SetSelectedPhysIndex(uint32 physIndex);
	void SetOnSelectionChanged(vdfunction<void(sint32 /*vsec*/, sint32 /*psec*/)> fn);
	void SetOnPushUndo(vdfunction<void(vdrefptr<ATUIDiskEditorAction>)> fn);
	void SetOnEditSector(vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> fn);

	void SetSectorMode(ATDiskEditorSectorMode sectorMode);
	void SetSectorOrderColoringEnabled(bool enabled);
	void SetSectorErrorColoringEnabled(bool enabled);

	void Refresh();

private:
	class ToolBase;
	class SectorShiftTool;
	class SectorSpreadTool;
	class TrackSkewTool;
	struct SectorInfo;
	struct SectorColorizer;

	void OnCreate() override;
	void OnDestroy() override;
	void OnSize() override;
	void OnPaint(IVDDisplayRenderer& draw) override;
	void PaintGrid(IVDDisplayRenderer& draw);
	void PaintDisc(IVDDisplayRenderer& draw);

	bool OnMouseDown(const vdpoint32& pt, int button) override;
	bool OnMouseDblClk(const vdpoint32& pt, int button) override;
	bool OnMouseUp(const vdpoint32& pt, int button) override;
	void OnMouseMove(const vdpoint32& pt) override;
	void OnMouseLeave() override;
	void OnCaptureLost() override;

	bool OnKeyDown(const ATUIKeyEvent& event) override;

	void OnDiskImageEdited(ATDiskEditEvent, uint32 vsecIndex, uint32 psecIndex);

	void CancelCurrentTool();
	void CommitCurrentTool();

	void SelectFirstSector();
	void SelectBestSector(vdfunction<int(const SectorInfo&)> scoringFn);
	void SetSelectedSectorInfo(sint32 sectorInfoIndex);
	sint32 FindSectorInfoByPoint(const vdpoint32& pt) const;
	sint32 FindSectorInfoByPointDiskView(const vdpoint32& pt) const;
	sint32 FindSectorInfoByPointLinearView(const vdpoint32& pt) const;
	sint32 FindSectorInfoByPointGridView(const vdpoint32& pt) const;
	void GetSectorsForSelectionMode(vdfastvector<uint32>& sectorInfoIndices, uint32 baseSectorInfoIndex) const;

	void SetHighlightedSector(sint32 sectorInfoIndex);
	void ReprocessDiskImage();

	void UpdateSectorInfoFromPhysSector(uint32 sectorInfoIndex, const ATDiskPhysicalSectorInfo& psi);

	struct SectorOverlay {
		SectorInfo *mpSectorInfo = nullptr;
		ATDiskPhysicalSectorInfo mBase {};
		ATDiskPhysicalSectorInfo mOverlay {};
	};

	const ATDiskPhysicalSectorInfo& GetSectorOverlayInfo(sint32 sectorInfoIndex) const;
	SectorOverlay& LockSectorOverlay(sint32 sectorInfoIndex);
	void UnlockSectorOverlay(sint32 sectorInfoIndex);
	void CancelSectorChanges();
	void CommitSectorChanges();
	void RecomputeGridGeometry();

	vdpoint32 GetClientPtForDiskPos(const vdfloat2& diskPos) const;

	void ClearHoverTip();
	void SetHoverTip(const vdpoint32& pt, const wchar_t *msg);
	void SetHoverTipF(const vdpoint32& pt, const wchar_t *format, ...);
	void UpdateHoverTip(const vdpoint32& pt);

	void InvalidateDiskImage();
	void InvalidateDiskImageArea(const vdrect32& r);
	void InvalidateDiskImageForSector(sint32 sectorInfoIndex, float strokeWidth = 0.0f);
	void InvalidateDiskImageForPath(const IVDDisplayPath *path, float strokeWidth = 0.0f);

	void UpdateDiskImage();

	enum class HighlightMode : uint8 {
		None,
		Base,
		Secondary
	};

	struct SectorInfo {
		uint32 mVSecIndex = 0;
		uint32 mPSecIndex = 0;
		uint32 mTrack = 0;
		uint32 mSector = 0;
		float mAngPos = 0;
		float mAngLen = 0;

		ATDiskPhysicalSectorInfo mPhysInfo {};

		HighlightMode mHighlightMode = HighlightMode::None;
		float mSectorColorFade = 0;
		vdfloat2 mCenterPos { 0.0f, 0.0f };
		vdrefptr<IVDDisplayPath> mpPath;
	};

	vdrefptr<IATDiskImage> mpDiskImage;
	vdrefptr<IATEditableDiskImage> mpEditableDiskImage;
	float mTrackPos0 = 0;
	float mTrackHalfWidth = 0;
	float mTrackSpacing = 0;
	float mPixelsToDips = 1.0f;
	vdrect32 mDiskArea { 0, 0, 0, 0 };
	sint32 mHighlightedSectorInfo = -1;
	vdfastvector<uint32> mHighlightedSectorIndices;
	vdvector<SectorInfo> mSectors;
	vdhashmap<uint32, uint32> mPSecIndexToSectorInfo;

	vdrect32 mHoverTipArea { 0, 0, 0, 0 };
	VDStringW mHoverTipText;

	sint32 mGridWidth = 0;
	sint32 mGridHeight = 0;
	sint32 mGridCellSize = 0;

	ATDiskEditorViewMode mViewMode = ATDiskEditorViewMode::Disk;
	bool mbSectorOrderColoringEnabled = true;
	bool mbSectorErrorColoringEnabled = true;

	uint32 mInhibitDiskImageEditHandler = 0;

	vdvector<vdrefptr<IVDDisplayPath>> mTrackPaths;

	sint32 mSelectedSectorInfoIndex = -1;
	vdfunction<void(sint32, sint32)> mpOnSelectionChanged;
	vdfunction<void(vdrefptr<ATUIDiskEditorAction>)> mpOnPushUndo;
	vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> mpOnEditSector;

	vdautoptr<ToolBase> mpCurrentTool;
	ATDiskEditorSectorMode mSectorMode {};
	ATUIDiskEditorToolMode mToolMode = ATUIDiskEditorToolMode::Select;

	vdhashmap<uint32, SectorOverlay> mSectorOverlays;

	vdrefptr<IVDDisplayFont> mpTextFont;

	vdrect32 mDiskImageDirtyArea;
	VDPixmapBuffer mDiskImageBuffer;
	VDDisplayImageView mDiskImageBufferView;

	vdfunction<void(ATDiskEditEvent, uint32, uint32)> mDiskEditHandler;
};

#endif
