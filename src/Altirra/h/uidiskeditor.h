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

#ifndef f_AT_UIDISKEDITOR_H
#define f_AT_UIDISKEDITOR_H

#include <vd2/system/refcount.h>
#include <at/atnativeui/dialog.h>
#include <at/atnativeui/uinativecontrol.h>
#include <at/atnativeui/uiproxies.h>
#include "uidiskeditordefs.h"

class ATSimulator;
class ATUIDiskEditorAction;
class ATUIDiskEditorDiskView;
class ATUIDiskSectorPropertyView;

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorSelectMountedImageDialog final : public VDDialogFrameW32 {
public:
	ATUIDiskEditorSelectMountedImageDialog(ATSimulator& sim);

	IATDiskImage *GetSelectedImage() const { return mpSelectedImage; }
	sint32 GetSelectedDiskInterface() const { return mSelectedDiskInterface; }

private:
	class ImageEntry final : public vdrefcounted<IVDUIListViewVirtualItem> {
	public:
		ImageEntry(const wchar_t *label, const wchar_t *imageDesc, IATDiskImage& image, sint32 diskIf)
			: mLabel(label), mImageDesc(imageDesc), mpDiskImage(&image), mDiskInterface(diskIf) {}

		void GetText(int subItem, VDStringW& s) const override;

		VDStringW mLabel;
		VDStringW mImageDesc;
		vdrefptr<IATDiskImage> mpDiskImage;
		sint32 mDiskInterface = -1;
	};

	bool OnLoaded() override;
	void OnDataExchange(bool write) override;

	sint32 mSelectedDiskInterface = -1;
	vdrefptr<IATDiskImage> mpSelectedImage;
	ATSimulator& mSim;

	VDUIProxyListView mListView;
};

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorTabularView final : public VDDialogFrameW32, public vdrefcounted<IATUIDiskEditorImageView> {
public:
	ATUIDiskEditorTabularView();

	void SetDiskImage(IATDiskImage *image);
	void RefreshImage();

	void SetOnEditSector(vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> fn);

	bool HasSelection() const override {
		return false;
	}

private:
	class SectorItem final : public vdrefcounted<IVDUIListViewVirtualItem> {
	public:
		SectorItem(uint32 vsecIndex, uint32 psecIndex, const ATDiskPhysicalSectorInfo& psi)
			: mVSecIndex(vsecIndex)
			, mPSecIndex(psecIndex)
			, mPhysInfo(psi)
		{
		}

		void GetText(int subItem, VDStringW& s) const override;

		uint32 mVSecIndex;
		uint32 mPSecIndex;
		ATDiskPhysicalSectorInfo mPhysInfo;
	};

	void OnNCCreate() override;
	void PostNCDestroy() override;
	bool OnLoaded() override;

	void RefreshSectorList();

	vdrefptr<IATDiskImage> mpDiskImage;

	vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> mpOnEditSector;

	VDUIProxyListView mListView;
};

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorDialog final : public VDDialogFrameW32 {
public:
	ATUIDiskEditorDialog(ATSimulator *sim);
	~ATUIDiskEditorDialog();

private:
	using SectorMode = ATDiskEditorSectorMode;

	static const wchar_t *const kSectorModeNames[];
	static const wchar_t *const kViewModeNames[];

	struct ToolbarId {
		enum {
			SectorMode = 10000,
			Select,
			Shift,
			Spread,
			Skew,
			Delete,
			Duplicate,
			ViewMode
		};
	};


	bool OnLoaded() override;
	void OnDestroy() override;
	bool PreNCDestroy() override;
	void OnSize() override;
	bool OnCommand(uint32 id, uint32 extcode) override;
	bool OnOK() override;
	bool OnCancel() override;
	bool OnClose() override;
	void OnInitMenu(VDZHMENU hmenu) override;

	void OnToolbarItemClicked(uint32 id);

	void OnCmdNew();
	void OnCmdOpen();
	void OnCmdOpenMountedImage();
	void OnCmdClose();
	void OnCmdSave();
	void OnCmdSaveAs();
	void OnCmdUndo();
	void OnCmdRedo();
	void OnCmdDelete();
	void OnCmdDuplicate();
	void OnCmdExplore();

	bool UnloadDiskImageWithConfirmation();
	void SetDiskImage(IATDiskImage *image, const wchar_t *path = nullptr, sint32 diskIfNo = -1);

	void SetViewMode(ATDiskEditorViewMode mode);
	void UpdateViewModeLabel();
	void UpdateView();

	void SetSectorMode(ATDiskEditorSectorMode mode);
	void UpdateSectorModeLabel();

	void OnDiskImageEdited(ATDiskEditEvent, uint32 vsecIndex, uint32 psecIndex);

	void OnSelectedSectorChanged(sint32 vsecIndex, sint32 psecIndex);
	void OnSectorPropertyChanged(uint32 vsecIndex, uint32 psecIndex, const ATDiskPhysicalSectorInfo& psi, ATUIDiskEditorSectorProperty prop);
	void OnPushUndo(vdrefptr<ATUIDiskEditorAction> action);
	void OnEditSector(uint32 vsecIndex, uint32 psecIndex);

	bool CanUndo() const;
	bool CanRedo() const;
	void ClearUndoRedo();
	void ClearRedo();
	void ClearUndoStack(size_t limit);

	void UpdateCaption();

	ATDiskEditorViewMode mViewMode = ATDiskEditorViewMode::Disk;
	SectorMode mSectorMode = SectorMode::Single;

	vdrefptr<IATDiskImage> mpDiskImage;
	vdrefptr<IATEditableDiskImage> mpEditableDiskImage;
	vdrefptr<IATUIDiskEditorImageView> mpImageView;
	vdrefptr<ATUIDiskEditorTabularView> mpTabularView;
	vdrefptr<ATUIDiskEditorDiskView> mpDiskView;

	sint32 mDiskInterfaceNo = -1;
	ATDiskInterface *mpDiskInterface = nullptr;
	VDStringW mDiskImagePath;
	VDStringW mBaseCaption;
	VDStringW mBaseUndoCmdText;
	VDStringW mBaseRedoCmdText;

	bool mbSectorOrderColoringEnabled = true;
	bool mbSectorErrorColoringEnabled = true;
	uint32 mInhibitDiskEditHandler = 0;

	vdautoptr<ATUIDiskSectorPropertyView> mpPropertyView;
	sint32 mPropertyViewVSecIndex = -1;
	sint32 mPropertyViewPSecIndex = -1;

	vdfunction<void(bool)> mDiskChangingHandler;

	static constexpr size_t kUndoLimit = 50;
	vdfastvector<ATUIDiskEditorAction *> mUndoStack;
	size_t mUndoLevel = 0;

	ATSimulator *const mpSim;

	VDUIProxyToolbarControl mToolbar;
	VDUIProxyStatusBarControl mStatusBar;

	vdfunction<void(ATDiskEditEvent, uint32, uint32)> mDiskEditHandler;
};

#endif
