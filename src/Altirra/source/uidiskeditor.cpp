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
#include <vd2/Dita/services.h>
#include <vd2/system/color.h>
#include <vd2/system/w32assist.h>
#include <at/atio/diskimage.h>
#include <at/atnativeui/genericdialog.h>
#include <at/atnativeui/messageloop.h>
#include "diskinterface.h"
#include "oshelper.h"
#include "resource.h"
#include "simulator.h"
#include "uiaccessors.h"
#include "uidiskeditor.h"
#include "uidiskeditoractions.h"
#include "uidiskeditordiskview.h"
#include "uidiskeditorsectordataview.h"
#include "uidiskeditorsectorpropview.h"
#include "uifilefilters.h"
#include "uinewdisk.h"

ATUIDiskEditorDialog *g_pATUIDiskEditorDialog;

void ATUIShowDialogDiskExplorer(VDGUIHandle h, IATDiskImage *image, const wchar_t *imageName, bool writeEnabled, bool autoFlush, ATDiskInterface *di);

////////////////////////////////////////////////////////////////////////////////

void ATUIDiskEditorSelectMountedImageDialog::ImageEntry::GetText(int subItem, VDStringW& s) const {
	if (subItem == 0)
		s = mLabel;
	else {
		s = mImageDesc;
	}
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskEditorSelectMountedImageDialog::ATUIDiskEditorSelectMountedImageDialog(ATSimulator& sim)
	: VDDialogFrameW32(IDD_DISKEDITOR_SELIMAGE)
	, mSim(sim)
{
}

bool ATUIDiskEditorSelectMountedImageDialog::OnLoaded() {
	AddProxy(&mListView, IDC_LIST);

	mListView.SetFullRowSelectEnabled(true);
	mListView.InsertColumn(0, L"Drive", 100);
	mListView.InsertColumn(1, L"Image Description", -1);

	OnDataExchange(false);

	mListView.SetSelectedIndex(0);
	SetFocusToControl(IDC_LIST);

	return true;
}

void ATUIDiskEditorSelectMountedImageDialog::OnDataExchange(bool write) {
	if (!write) {
		mListView.SetRedraw(false);
		mListView.Clear();

		for(int i=0; i<15; ++i) {
			ATDiskInterface& diskIf = mSim.GetDiskInterface(i);
			IATDiskImage *image = diskIf.GetDiskImage();

			if (image) {
				VDStringW label;
				VDStringW imageDesc;

				label.sprintf(L"D%u:", i + 1);
				imageDesc = diskIf.GetPath();

				mListView.AddVirtualItem(*vdmakerefcounted<ImageEntry>(label.c_str(), imageDesc.c_str(), *image, i));
			}
		}

		mListView.AutoSizeColumns(true);
		mListView.SetRedraw(true);
	} else {
		ImageEntry *entry = mListView.GetSelectedVirtualItemAs<ImageEntry>();

		if (entry) {
			mpSelectedImage = entry->mpDiskImage;
			mSelectedDiskInterface = entry->mDiskInterface;
		}
	}
}

////////////////////////////////////////////////////////////////////////////////

void ATUIDiskEditorTabularView::SectorItem::GetText(int subItem, VDStringW& s) const {
	switch(subItem) {
		case 0:
			s.sprintf(L"%u", mVSecIndex + 1);
			break;

		case 1:
			s.sprintf(L"%u", mVSecIndex / 18);
			break;

		case 2:
			s.sprintf(L"%u", mVSecIndex % 18 + 1);
			break;

		case 3:
			s.sprintf(L"%5.3f", mPhysInfo.mRotPos);
			break;

		case 4:
			s.sprintf(L"%u", mPhysInfo.mPhysicalSize);
			break;

		case 5:
			if (mPhysInfo.mFDCStatus == 0xFF)
				s = L"-";
			else {
				if (!(mPhysInfo.mFDCStatus & 0x04))
					s += L"Lost Data, ";

				if (!(mPhysInfo.mFDCStatus & 0x08)) {
					if (!(mPhysInfo.mFDCStatus & 0x10))
						s += L"Address CRC, ";
					else
						s += L"CRC, ";
				} else if (!(mPhysInfo.mFDCStatus & 0x10))
					s += L"RNF, ";

				if (!(mPhysInfo.mFDCStatus & 0x20))
					s += L"Deleted, ";

				if (mPhysInfo.mWeakDataOffset >= 0)
					s.append_sprintf(L"Weak(%d)", mPhysInfo.mWeakDataOffset);
				else if (!s.empty()) {
					s.pop_back();
					s.pop_back();
				}
			}
			break;
	}
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskEditorTabularView::ATUIDiskEditorTabularView()
	: VDDialogFrameW32(IDD_DISKEDITOR_TABULARVIEW)
{
	mListView.SetOnItemDoubleClicked(
		[this](int) {
			if (mpOnEditSector) {
				SectorItem *si = mListView.GetSelectedVirtualItemAs<SectorItem>();
				if (si) {
					mpOnEditSector(si->mVSecIndex, si->mPSecIndex);
				}
			}
		}
	);
}

void ATUIDiskEditorTabularView::SetDiskImage(IATDiskImage *image) {
	if (mpDiskImage == image)
		return;

	mpDiskImage = image;

	RefreshSectorList();
}

void ATUIDiskEditorTabularView::RefreshImage() {
	RefreshSectorList();
}

void ATUIDiskEditorTabularView::SetOnEditSector(vdfunction<void(uint32 vsecIndex, uint32 psecIndex)> fn) {
	mpOnEditSector = std::move(fn);
}

void ATUIDiskEditorTabularView::OnNCCreate() {
	AddRef();
}

void ATUIDiskEditorTabularView::PostNCDestroy() {
	Release();
}

bool ATUIDiskEditorTabularView::OnLoaded() {
	AddProxy(&mListView, IDC_LIST);
	mResizer.Add(mListView.GetWindowHandle(), mResizer.kMC | mResizer.kAvoidFlicker);

	mListView.SetFullRowSelectEnabled(true);
	mListView.InsertColumn(0, L"VSec", 100);
	mListView.InsertColumn(1, L"Track", 100);
	mListView.InsertColumn(2, L"Sector", 100);
	mListView.InsertColumn(3, L"Pos", 100);
	mListView.InsertColumn(4, L"Size", 100);
	mListView.InsertColumn(5, L"Status", 100);

	return false;
}

void ATUIDiskEditorTabularView::RefreshSectorList() {
	mListView.SetRedraw(false);
	mListView.Clear();

	if (mpDiskImage) {
		const uint32 vsecCount = mpDiskImage->GetVirtualSectorCount();

		for(uint32 vsec = 0; vsec < vsecCount; ++vsec) {
			for(const auto& psInfo : mpDiskImage->GetPhysicalSectorsForVirtualSector(vsec)) {
				mListView.AddVirtualItem(*vdmakerefcounted<SectorItem>(vsec, psInfo.mPhysIndex, psInfo.mPhysInfo));
			}
		}
	}

	mListView.AutoSizeColumns();
	mListView.SetRedraw(true);
}

////////////////////////////////////////////////////////////////////////////////

constexpr const wchar_t *ATUIDiskEditorDialog::kSectorModeNames[] {
	L"Single sector",
	L"Rest of track",
	L"Entire track",
	L"Rest of disk",
	L"Entire disk",
	nullptr
};

constexpr const wchar_t *ATUIDiskEditorDialog::kViewModeNames[] {
	L"Disk view",
	L"Linear view",
	L"Grid view",
	L"Table view",
	nullptr
};

ATUIDiskEditorDialog::ATUIDiskEditorDialog(ATSimulator *sim)
	: VDDialogFrameW32(IDD_DISKEDITOR)
	, mpSim(sim)
{
	mToolbar.SetOnClicked(std::bind_front(&ATUIDiskEditorDialog::OnToolbarItemClicked, this));

	mDiskEditHandler = std::bind_front(&ATUIDiskEditorDialog::OnDiskImageEdited, this);

	mDiskChangingHandler = [this](bool changing) {
		if (changing)
			SetDiskImage(nullptr, nullptr, mDiskInterfaceNo);
		else
			SetDiskImage(mpDiskInterface->GetDiskImage(), nullptr, mDiskInterfaceNo);
	};
}

ATUIDiskEditorDialog::~ATUIDiskEditorDialog() {
	SetDiskImage(nullptr);
}

bool ATUIDiskEditorDialog::OnLoaded() {
	mBaseCaption = GetCaption();

	auto menu = GetAttachedMenu();
	if (menu) {
		VDEnableMenuItemByCommandW32(menu, ID_FILE_OPENMOUNTEDIMAGE, mpSim != nullptr);

		mBaseUndoCmdText = VDGetMenuItemTextByCommandW32(menu, ID_EDIT_UNDO);
		mBaseRedoCmdText = VDGetMenuItemTextByCommandW32(menu, ID_EDIT_REDO);
	}

	g_pATUIDiskEditorDialog = this;
	ATUIRegisterModelessDialog(mhdlg);
	SetCurrentSizeAsMinSize();

	LoadAcceleratorTable(IDR_DISKEDITOR_ACCEL);

	AddProxy(&mToolbar, IDC_TOOLBAR);
	AddProxy(&mStatusBar, IDC_STATUS);

	mToolbar.SetDarkModeEnabled(true);
	mToolbar.AddButton(ToolbarId::Select, -1, L"Select");
	mToolbar.AddButton(ToolbarId::Shift, -1, L"Shift");
	mToolbar.AddButton(ToolbarId::Spread, -1, L"Spread");
	mToolbar.AddButton(ToolbarId::Skew, -1, L"Skew");
	mToolbar.AddSeparator();
	mToolbar.AddButton(ToolbarId::Delete, -1, L"Delete");
	mToolbar.AddButton(ToolbarId::Duplicate, -1, L"Duplicate");
	mToolbar.AddSeparator();
	mToolbar.AddDropdownButton(ToolbarId::SectorMode, -1, L"");
	mToolbar.AddSeparator();
	mToolbar.AddDropdownButton(ToolbarId::ViewMode, -1, L"");

	ATUIRestoreWindowPlacement(mhdlg, "DiskEditor");

	UpdateView();
	UpdateViewModeLabel();
	UpdateSectorModeLabel();

	return false;
}

void ATUIDiskEditorDialog::OnDestroy() {
	ATUISaveWindowPlacement(mhdlg, "DiskEditor");

	SetDiskImage(nullptr);

	ClearUndoStack(0);

	VDDialogFrameW32::OnDestroy();
}

bool ATUIDiskEditorDialog::PreNCDestroy() {
	ATUIUnregisterModelessDialog(mhdlg);
	g_pATUIDiskEditorDialog = nullptr;
	return true;
}

void ATUIDiskEditorDialog::OnSize() {
	const auto sz = GetClientArea().size();

	mToolbar.SetPosition(vdpoint32(0, 0));
	mToolbar.AutoSize();

	mStatusBar.AutoLayout();

	const sint32 th = mToolbar.GetWindowArea().height();
	const sint32 sh = mStatusBar.GetWindowArea().height();
	vdrect32 rView1(0, th, (2*sz.w) / 3, sz.h - sh);
	vdrect32 rView2(rView1.right, th, sz.w, sz.h - sh);

	if (mpTabularView)
		mpTabularView->SetArea(rView1);
	else if (mpDiskView)
		mpDiskView->SetArea(rView1);

	if (mpPropertyView)
		mpPropertyView->SetArea(rView2);
}

bool ATUIDiskEditorDialog::OnCommand(uint32 id, uint32 extcode) {
	switch(id) {
		case ID_FILE_NEW:
			OnCmdNew();
			return true;

		case ID_FILE_OPEN:
			OnCmdOpen();
			return true;

		case ID_FILE_OPENMOUNTEDIMAGE:
			OnCmdOpenMountedImage();
			return true;

		case ID_FILE_CLOSE:
			OnCmdClose();
			return true;

		case ID_FILE_SAVE:
			OnCmdSave();
			return true;

		case ID_FILE_SAVEAS:
			OnCmdSaveAs();
			return true;

		case ID_EDIT_UNDO:
			OnCmdUndo();
			return true;

		case ID_EDIT_REDO:
			OnCmdRedo();
			return true;

		case ID_EDIT_DELETE:
			OnCmdDelete();
			return true;

		case ID_EDIT_DUPLICATE:
			OnCmdDuplicate();
			return true;

		case ID_EDIT_EXPLORE:
			OnCmdExplore();
			return true;

		case ID_VIEW_SHOWSECTORORDERCOLORS:
			mbSectorOrderColoringEnabled = !mbSectorOrderColoringEnabled;
			if (mpDiskView)
				mpDiskView->SetSectorOrderColoringEnabled(mbSectorOrderColoringEnabled);
			return true;

		case ID_VIEW_SHOWSECTORERRORCOLORS:
			mbSectorErrorColoringEnabled = !mbSectorErrorColoringEnabled;
			if (mpDiskView)
				mpDiskView->SetSectorErrorColoringEnabled(mbSectorErrorColoringEnabled);
			return true;
	}

	return false;
}

bool ATUIDiskEditorDialog::OnOK() {
	return true;
}

bool ATUIDiskEditorDialog::OnCancel() {
	return true;
}

bool ATUIDiskEditorDialog::OnClose() {
	if (!UnloadDiskImageWithConfirmation())
		return true;

	Destroy();
	return true;
}

void ATUIDiskEditorDialog::OnInitMenu(VDZHMENU hmenu) {
	VDEnableMenuItemByCommandW32(hmenu, ID_FILE_CLOSE, mpDiskImage != nullptr);
	VDEnableMenuItemByCommandW32(hmenu, ID_FILE_SAVE, mpEditableDiskImage != nullptr);
	VDEnableMenuItemByCommandW32(hmenu, ID_FILE_SAVEAS, mpEditableDiskImage != nullptr);

	const bool canUndo = CanUndo();
	const bool canRedo = CanRedo();

	VDStringW label = mBaseUndoCmdText;
	if (canUndo) {
		auto pos = std::min<size_t>(label.find(L'\t'), label.size());

		label.insert(pos, L' ');
		label.insert(pos + 1, mUndoStack[mUndoLevel - 1]->mLabel);
	}
	VDSetMenuItemTextByCommandW32(hmenu, ID_EDIT_UNDO, label.c_str());

	label = mBaseRedoCmdText;
	if (canRedo) {
		auto pos = std::min<size_t>(label.find(L'\t'), label.size());

		label.insert(pos, L' ');
		label.insert(pos + 1, mUndoStack[mUndoLevel]->mLabel);
	}
	VDSetMenuItemTextByCommandW32(hmenu, ID_EDIT_REDO, label.c_str());

	VDEnableMenuItemByCommandW32(hmenu, ID_EDIT_UNDO, canUndo);
	VDEnableMenuItemByCommandW32(hmenu, ID_EDIT_REDO, canRedo);

	const bool haveSelection = mpImageView && mpImageView->HasSelection();
	VDEnableMenuItemByCommandW32(hmenu, ID_EDIT_DELETE, haveSelection);
	VDEnableMenuItemByCommandW32(hmenu, ID_EDIT_DUPLICATE, haveSelection);

	VDCheckMenuItemByCommandW32(hmenu, ID_VIEW_SHOWSECTORORDERCOLORS, mbSectorOrderColoringEnabled);
	VDCheckMenuItemByCommandW32(hmenu, ID_VIEW_SHOWSECTORERRORCOLORS, mbSectorErrorColoringEnabled);
}

void ATUIDiskEditorDialog::OnToolbarItemClicked(uint32 id) {
	if (id == ToolbarId::SectorMode) {
		sint32 id = mToolbar.ShowDropDownMenu(ToolbarId::SectorMode, kSectorModeNames);

		if (id >= 0) {
			SetSectorMode((SectorMode)id);
		}
	} else if (id == ToolbarId::Select) {
		if (mpDiskView)
			mpDiskView->SetToolMode(ATUIDiskEditorToolMode::Select);
	} else if (id == ToolbarId::Shift) {
		if (mpDiskView)
			mpDiskView->SetToolMode(ATUIDiskEditorToolMode::Shift);
	} else if (id == ToolbarId::Spread) {
		if (mpDiskView)
			mpDiskView->SetToolMode(ATUIDiskEditorToolMode::Spread);
	} else if (id == ToolbarId::Skew) {
		if (mpDiskView)
			mpDiskView->SetToolMode(ATUIDiskEditorToolMode::Skew);
	} else if (id == ToolbarId::Delete) {
		OnCmdDelete();
	} else if (id == ToolbarId::Duplicate) {
		OnCmdDuplicate();
	} else if (id == ToolbarId::ViewMode) {
		if (!mpDiskImage)
			return;

		ATUIPopupMenuBuilder builder;

		static_assert(vdcountof(kViewModeNames) == 4 + 1);

		// disable disc and linear views if HDD geometry
		const bool isHdd = mpDiskImage->GetGeometry().mTrackCount == 1;

		if (isHdd)
			builder.SetNextItemDisabled();

		builder.AddItem(kViewModeNames[0]);

		if (isHdd)
			builder.SetNextItemDisabled();

		builder.AddItem(kViewModeNames[1]);
		builder.AddItem(kViewModeNames[2]);
		builder.AddItem(kViewModeNames[3]);

		sint32 id = mToolbar.ShowDropDownMenu(ToolbarId::ViewMode, builder.GetPopupMenu());

		if (id >= 1) {
			SetViewMode((ATDiskEditorViewMode)(id - 1));
		}
	}
}

void ATUIDiskEditorDialog::OnCmdNew() {
	if (!UnloadDiskImageWithConfirmation())
		return;

	vdrefptr<IATDiskImage> image;

	if (mDiskInterfaceNo >= 0)
		image = ATUIShowNewDiskDialog((VDGUIHandle)GetWindowHandle(), &mpSim->GetDiskInterface(mDiskInterfaceNo), &mpSim->GetDiskDrive(mDiskInterfaceNo));
	else
		image = ATUIShowNewDiskDialog((VDGUIHandle)GetWindowHandle(), nullptr, nullptr);

	if (image)
		SetDiskImage(image, nullptr, mDiskInterfaceNo);
}

void ATUIDiskEditorDialog::OnCmdOpen() {
	if (!UnloadDiskImageWithConfirmation())
		return;

	const VDStringW& s = VDGetLoadFileName("DiskEditor"_vdtypeid, (VDGUIHandle)GetWindowHandle(), L"Open Disk Image", g_ATUIFileFilter_Disk, nullptr);

	if (!s.empty()) {
		vdrefptr<IATDiskImage> newImage;
		ATLoadDiskImage(s.c_str(), ~newImage);

		if (!vdpoly_cast<IATEditableDiskImage *>(newImage)) {
			ShowError(L"The selected disk image is not an editable disk image type.", L"Cannot Edit Image");
			return;
		}

		SetDiskImage(newImage, s.c_str(), -1);
	}
}

void ATUIDiskEditorDialog::OnCmdOpenMountedImage() {
	if (!UnloadDiskImageWithConfirmation())
		return;

	if (mpSim) {
		if (vdautoptr dlg(new ATUIDiskEditorSelectMountedImageDialog(*mpSim)); dlg->ShowDialog(this)) {
			SetDiskImage(dlg->GetSelectedImage(), nullptr, dlg->GetSelectedDiskInterface());
		}
	}
}

void ATUIDiskEditorDialog::OnCmdClose() {
	if (UnloadDiskImageWithConfirmation())
		SetDiskImage(nullptr);
}

void ATUIDiskEditorDialog::OnCmdSave() {
	if (!mpEditableDiskImage)
		return;

	if (mDiskInterfaceNo >= 0) {
		ATDiskInterface& diskIf = mpSim->GetDiskInterface(mDiskInterfaceNo);

		if (!diskIf.IsDiskBacked() || !mpEditableDiskImage->IsUpdatable())
			return OnCmdSaveAs();

		diskIf.SaveDisk();
		UpdateCaption();
	} else {
		auto format = mpEditableDiskImage->GetImageFormat();

		if (mDiskImagePath.empty() || format == kATDiskImageFormat_None || !mpEditableDiskImage->IsUpdatable())
			return OnCmdSaveAs();

		mpEditableDiskImage->Save(mDiskImagePath.c_str(), format);
		UpdateCaption();
	}
}

void ATUIDiskEditorDialog::OnCmdSaveAs() {
	if (!mpEditableDiskImage)
		return;

	const auto image = mpEditableDiskImage;
	const sint32 diskInterfaceNo = mDiskInterfaceNo;

	VDFileDialogOption opts[]={
		{ VDFileDialogOption::kSelectedFilter, 0 },
		{ VDFileDialogOption::kEnd }
	};

	int optVals[1] = { 0 };

	VDStringW path(VDGetSaveFileName(
			"DiskEditor"_vdtypeid,
			(VDGUIHandle)mhdlg,
			L"Save disk image",
			g_ATUIFileFilter_SaveDisk,
			L"atr",
			opts,
			optVals));

	if (path.empty())
		return;

	if (mpEditableDiskImage.get() != image.get() || mDiskInterfaceNo != diskInterfaceNo)
		throw VDException("The disk image changed while Save As was open.");

	const ATDiskImageFormat format = ATUIGetSaveDiskImageFormatFromFilterIndex(optVals[0]);

	if (mDiskInterfaceNo >= 0) {
		ATDiskInterface& diskIf = mpSim->GetDiskInterface(mDiskInterfaceNo);

		diskIf.SaveDiskAs(path.c_str(), format);
	} else {
		mpEditableDiskImage->Save(path.c_str(), format);
	}

	mDiskImagePath = path;
	UpdateCaption();
}

void ATUIDiskEditorDialog::OnCmdUndo() {
	if (!mpEditableDiskImage || !CanUndo())
		return;

	auto*& undoEntry = mUndoStack[mUndoLevel - 1];
	vdrefptr<ATUIDiskEditorAction> nextAction(undoEntry);
	nextAction->Execute(*mpEditableDiskImage, nextAction);

	if (nextAction != undoEntry) {
		vdrefptr<ATUIDiskEditorAction> prevAction;
		prevAction.set(undoEntry);

		undoEntry = nextAction.release();
	}

	--mUndoLevel;

	if (mpDiskView)
		mpDiskView->Refresh();

	UpdateCaption();
}

void ATUIDiskEditorDialog::OnCmdRedo() {
	if (!mpEditableDiskImage || !CanRedo())
		return;

	auto*& undoEntry = mUndoStack[mUndoLevel];
	vdrefptr<ATUIDiskEditorAction> nextAction(undoEntry);
	nextAction->Execute(*mpEditableDiskImage, nextAction);

	if (nextAction != undoEntry) {
		vdrefptr<ATUIDiskEditorAction> prevAction;
		prevAction.set(undoEntry);

		undoEntry = nextAction.release();
	}

	++mUndoLevel;

	if (mpDiskView)
		mpDiskView->Refresh();

	UpdateCaption();
}

void ATUIDiskEditorDialog::OnCmdDelete() {
	if (!mpEditableDiskImage || !mpDiskView)
		return;

	const sint32 psec = mpDiskView->GetSelectedPhysIndex();

	if (psec >= 0 && (uint32)psec < mpDiskImage->GetPhysicalSectorCount()) {
		mpDiskView->ClearSelection();

		mpEditableDiskImage->RemovePhysicalSector(psec);
		if (mpDiskInterface)
			mpDiskInterface->OnDiskChanged(false);

		mpDiskView->Refresh();
		UpdateCaption();
	}
}

void ATUIDiskEditorDialog::OnCmdDuplicate() {
	if (!mpEditableDiskImage || !mpDiskView)
		return;

	const sint32 vsec = mpDiskView->GetSelectedVirtIndex();
	const sint32 psec = mpDiskView->GetSelectedPhysIndex();

	if (psec >= 0 && (uint32)psec < mpDiskImage->GetPhysicalSectorCount()) {
		mpDiskView->ClearSelection();

		ATDiskPhysicalSectorInfo psi;
		mpDiskImage->GetPhysicalSectorInfo(psec, psi);

		vdfastvector<uint8> sectorBuf;
		if (psi.mPhysicalSize) {
			sectorBuf.resize(psi.mPhysicalSize);

			mpDiskImage->ReadPhysicalSector(psec, sectorBuf.data(), psi.mPhysicalSize);
		}

		psi.mRotPos += 0.02f;
		psi.mRotPos -= floorf(psi.mRotPos);

		const uint32 newPsec = mpEditableDiskImage->AddPhysicalSector(vsec, psi, true, sectorBuf.data(), sectorBuf.size());
		if (mpDiskInterface)
			mpDiskInterface->OnDiskChanged(false);

		mpDiskView->Refresh();
		mpDiskView->SetSelectedPhysIndex(newPsec);
		UpdateCaption();
	}
}

void ATUIDiskEditorDialog::OnCmdExplore() {
	if (!mpDiskImage)
		return;

	bool write = true;
	bool autoFlush = false;
	ATDiskInterface *diskIf = nullptr;

	if (mDiskInterfaceNo >= 0)
		diskIf = &mpSim->GetDiskInterface(mDiskInterfaceNo);

	ATUIShowDialogDiskExplorer((VDGUIHandle)mhdlg, mpDiskImage, L"Disk Editor Image", write, autoFlush, diskIf);

	if (mpTabularView)
		mpTabularView->RefreshImage();
	else if (mpDiskView)
		mpDiskView->RefreshImage();

	UpdateCaption();

}

bool ATUIDiskEditorDialog::UnloadDiskImageWithConfirmation() {
	if (mpDiskImage && mpDiskImage->IsDirty() && !Confirm2("DiskEditorUnsaved", L"The changes to the current disk image will be discarded.", L"Unsaved Disk Image"))
		return false;

	return true;
}

void ATUIDiskEditorDialog::SetDiskImage(IATDiskImage *image, const wchar_t *path, sint32 diskIfNo) {
	IATEditableDiskImage *editableImage = vdpoly_cast<IATEditableDiskImage *>(image);

	if (image && !editableImage) {
		image = nullptr;
		diskIfNo = -1;
	}

	if (mDiskInterfaceNo != diskIfNo) {
		ATDiskInterface *diskIf = nullptr;

		if (diskIfNo >= 0 && diskIfNo < 15)
			diskIf = &mpSim->GetDiskInterface(diskIfNo);

		if (mpDiskInterface)
			mpDiskInterface->RemoveDiskChangingHandler(&mDiskChangingHandler);

		mpDiskInterface = diskIf;
		mDiskInterfaceNo = diskIfNo;

		if (mpDiskInterface)
			mpDiskInterface->AddDiskChangingHandler(&mDiskChangingHandler);
	}

	if (mpDiskImage == image)
		return;

	ClearUndoRedo();
	mPropertyViewVSecIndex = -1;
	mPropertyViewPSecIndex = -1;

	// unmount existing image
	if (mpTabularView)
		mpTabularView->SetDiskImage(nullptr);
	else if (mpDiskView)
		mpDiskView->SetDiskImage(nullptr);

	if (mpEditableDiskImage) {
		mpEditableDiskImage->RemoveDiskEditHandler(&mDiskEditHandler);
		mpEditableDiskImage = nullptr;
	}

	mpDiskImage = nullptr;

	if (path)
		mDiskImagePath = path;
	else
		mDiskImagePath.clear();

	// mount new image
	mpDiskImage = image;
	mpEditableDiskImage = editableImage;

	if (mpEditableDiskImage)
		mpEditableDiskImage->AddDiskEditHandler(&mDiskEditHandler);

	UpdateCaption();

	// switch view mode (current view mode may be invalid)
	SetViewMode(mViewMode);
	UpdateViewModeLabel();

	if (mpTabularView)
		mpTabularView->SetDiskImage(image);
	else if (mpDiskView)
		mpDiskView->SetDiskImage(image);
}

void ATUIDiskEditorDialog::SetViewMode(ATDiskEditorViewMode mode) {
	switch(mode) {
		case ATDiskEditorViewMode::Disk:
		case ATDiskEditorViewMode::Linear:
			if (mpDiskImage && mpDiskImage->GetGeometry().mTrackCount == 1) {
				mode = ATDiskEditorViewMode::Grid;
			}
			break;

		default:
			break;
	}

	if (mViewMode == mode)
		return;

	mViewMode = mode;
	UpdateView();
	UpdateViewModeLabel();
}

void ATUIDiskEditorDialog::UpdateViewModeLabel() {
	size_t i = (size_t)mViewMode;

	if (i >= vdcountof(kViewModeNames) - 1)
		i = 0;

	mToolbar.SetItemText(ToolbarId::ViewMode, kViewModeNames[i]);
}

void ATUIDiskEditorDialog::UpdateView() {
	if (!mpPropertyView) {
		mpPropertyView = new ATUIDiskSectorPropertyView;
		mpPropertyView->Create(this);
		mpPropertyView->BringToFront();
		mpPropertyView->SetOnPropertyChanged(std::bind_front(&ATUIDiskEditorDialog::OnSectorPropertyChanged, this));
	}

	if (mViewMode == ATDiskEditorViewMode::Table) {
		if (!mpTabularView) {
			mpTabularView = new ATUIDiskEditorTabularView;
			mpImageView = mpTabularView;

			mpTabularView->Create(this);
			mpTabularView->SetDiskImage(mpDiskImage);
			mpTabularView->SetOnEditSector(std::bind_front(&ATUIDiskEditorDialog::OnEditSector, this));
		}
	} else {
		if (mpTabularView) {
			mpTabularView->Destroy();
			mpTabularView = nullptr;
			mpImageView = nullptr;
		}
	}

	if (mViewMode != ATDiskEditorViewMode::Table) {
		if (!mpDiskView) {
			mpDiskView = new ATUIDiskEditorDiskView;
			mpImageView = mpDiskView;

			mpDiskView->CreateChild(*this, 0, 0, 0, 0, 0, true);
			mpDiskView->BringToFront();
			mpDiskView->SetTabStop(true);
			mpDiskView->SetSectorOrderColoringEnabled(mbSectorOrderColoringEnabled);
			mpDiskView->SetViewMode(mViewMode);
			mpDiskView->SetDiskImage(mpDiskImage);
			mpDiskView->SetOnSelectionChanged(std::bind_front(&ATUIDiskEditorDialog::OnSelectedSectorChanged, this));
			mpDiskView->SetOnPushUndo(std::bind_front(&ATUIDiskEditorDialog::OnPushUndo, this));
			mpDiskView->SetOnEditSector(std::bind_front(&ATUIDiskEditorDialog::OnEditSector, this));
			mpDiskView->SetSectorMode(mSectorMode);
		}

		mpDiskView->SetViewMode(mViewMode);
	} else {
		if (mpDiskView) {
			mpDiskView->Destroy();
			mpDiskView = nullptr;
			mpImageView = nullptr;
		}
	}

	OnSize();
}

void ATUIDiskEditorDialog::SetSectorMode(SectorMode mode) {
	if (mSectorMode != mode) {
		mSectorMode = mode;

		if (mpDiskView)
			mpDiskView->SetSectorMode(mode);

		UpdateSectorModeLabel();
	}
}

void ATUIDiskEditorDialog::UpdateSectorModeLabel() {
	size_t i = (size_t)mSectorMode;

	if (i >= vdcountof(kSectorModeNames) - 1)
		i = 0;

	mToolbar.SetItemText(ToolbarId::SectorMode, kSectorModeNames[i]);
}

void ATUIDiskEditorDialog::OnDiskImageEdited(ATDiskEditEvent event, uint32 vsecIndex, uint32 psecIndex) {
	if (mInhibitDiskEditHandler || !mpEditableDiskImage)
		return;

	if (event != ATDiskEditEvent::PhysSectorChanged)
		ClearUndoRedo();

	if (!mpPropertyView || mPropertyViewPSecIndex != (sint32)psecIndex)
		return;
	if (event == ATDiskEditEvent::PhysSectorRemoving) {
		mPropertyViewVSecIndex = -1;
		mPropertyViewPSecIndex = -1;
		return;
	}

	ATDiskPhysicalSectorInfo psi;
	mpDiskImage->GetPhysicalSectorInfo(psecIndex, psi);

	mpPropertyView->SetSector(vsecIndex, psecIndex, psi, mpDiskImage->GetGeometry());
}

void ATUIDiskEditorDialog::OnSelectedSectorChanged(sint32 vsecIndex, sint32 psecIndex) {
	mPropertyViewVSecIndex = vsecIndex;
	mPropertyViewPSecIndex = psecIndex;
	if (mpPropertyView && vsecIndex >= 0 && psecIndex >= 0) {
		ATDiskPhysicalSectorInfo psi;
		mpDiskImage->GetPhysicalSectorInfo((uint32)psecIndex, psi);

		mpPropertyView->SetSector(vsecIndex, psecIndex, psi, mpDiskImage->GetGeometry());
	}
}

void ATUIDiskEditorDialog::OnSectorPropertyChanged(uint32 vsecIndex, uint32 psecIndex, const ATDiskPhysicalSectorInfo& psi, ATUIDiskEditorSectorProperty prop) {
	if (!mpEditableDiskImage || mPropertyViewPSecIndex != (sint32)psecIndex ||
		mPropertyViewVSecIndex != (sint32)vsecIndex || !mpEditableDiskImage->IsValidPhysicalSector(psecIndex))
		return;

	ATDiskPhysicalSectorInfo psiOld;
	mpEditableDiskImage->GetPhysicalSectorInfo(psecIndex, psiOld);

	ATDiskPhysicalSectorInfo psiNew = psiOld;
	switch(prop) {
		case ATUIDiskEditorSectorProperty::RotPos:
			psiNew.mRotPos = psi.mRotPos;
			break;

		case ATUIDiskEditorSectorProperty::FDCStatus:
			psiNew.mFDCStatus = psi.mFDCStatus;
			break;
	}

	if (psiNew != psiOld) {
		++mInhibitDiskEditHandler;
		mpEditableDiskImage->UpdatePhysicalSector(psecIndex, psiNew);
		--mInhibitDiskEditHandler;

		// push undo action
		vdrefptr action { new ATUIDiskEditorActionUpdatePSecInfos };
		auto& sectorEdit = action->mSectorEdits.emplace_back();

		sectorEdit.mVirtIndex = vsecIndex;
		sectorEdit.mPhysIndex = psecIndex;
		sectorEdit.mPhysInfo = psiOld;
		mpEditableDiskImage->GetPhysicalSectorInfo(psecIndex, sectorEdit.mExpectedInfo);

		OnPushUndo(std::move(action));
	}
}

void ATUIDiskEditorDialog::OnPushUndo(vdrefptr<ATUIDiskEditorAction> action) {
	UpdateCaption();
	ClearRedo();

	mUndoStack.push_back(action.get());
	action.release();

	if (mUndoLevel >= kUndoLimit) {
		mUndoStack.front()->Release();
		mUndoStack.erase(mUndoStack.begin());
	} else {
		++mUndoLevel;
	}
}

void ATUIDiskEditorDialog::OnEditSector(uint32 vsecIndex, uint32 psecIndex) {
	if (mpEditableDiskImage) {
		const auto& geo = mpEditableDiskImage->GetGeometry();

		const uint32 track = vsecIndex / geo.mSectorsPerTrack;
		const uint32 sector = vsecIndex % geo.mSectorsPerTrack + 1;

		VDStringW label;
		label.sprintf(L"Sector %u (track %u, sector %u)", vsecIndex, track, sector);

		try {
			ATDiskPhysicalSectorInfo psi;
			mpEditableDiskImage->GetPhysicalSectorInfo(psecIndex, psi);

			if (!(psi.mFDCStatus & 0x10))
				throw VDException("The selected sector does not have a data field.");

			vdfastvector<uint8> buf(psi.mPhysicalSize, 0);
			mpEditableDiskImage->ReadPhysicalSector(psecIndex, buf.data(), psi.mPhysicalSize);

			const auto image = mpEditableDiskImage;
			ATUIDiskEditorSectorDataDialog dlg(buf, label.c_str());
			if (dlg.ShowDialog((VDGUIHandle)GetWindowHandle())) {
				if (mpEditableDiskImage.get() != image.get())
					throw VDException("The disk image changed while the sector editor was open.");
				const auto newSectorData = dlg.GetSectorData();

				auto updateAction = vdmakerefcounted<ATUIDiskEditorActionUpdatePSecData>();
				updateAction->mPhysIndex = psecIndex;
				updateAction->mFDCStatus = psi.mFDCStatus;
				updateAction->mOldSectorData = std::move(buf);
				updateAction->mNewSectorData.assign_range(newSectorData);
				updateAction->mLabel.sprintf(L"Edit sector %u data", vsecIndex + 1);

				vdrefptr<ATUIDiskEditorAction> undoAction = updateAction;
				updateAction->Execute(*mpEditableDiskImage, undoAction);

				OnPushUndo(std::move(undoAction));
				UpdateCaption();
			}
		} catch(...) {
			ShowCurrentException();
		}
	}
}

bool ATUIDiskEditorDialog::CanUndo() const {
	return mUndoLevel > 0;
}

bool ATUIDiskEditorDialog::CanRedo() const {
	return mUndoLevel < mUndoStack.size();
}

void ATUIDiskEditorDialog::ClearUndoRedo() {
	ClearUndoStack(0);
}

void ATUIDiskEditorDialog::ClearRedo() {
	ClearUndoStack(mUndoLevel);
}

void ATUIDiskEditorDialog::ClearUndoStack(size_t limit) {
	while(mUndoStack.size() > limit) {
		mUndoStack.back()->Release();
		mUndoStack.pop_back();
	}

	if (mUndoLevel > limit)
		mUndoLevel = limit;
}

void ATUIDiskEditorDialog::UpdateCaption() {
	if (mpDiskImage) {
		VDStringW s;

		if (mpDiskImage->IsDirty())
			s = L"*";

		s += mBaseCaption;
		s += L" - ";

		if (mDiskInterfaceNo >= 0)
			s.append_sprintf(L"D%u: ", mDiskInterfaceNo + 1);

		s += L'[';

		if (mDiskInterfaceNo >= 0)
			s += mpSim->GetDiskInterface(mDiskInterfaceNo).GetPath();
		else if (!mDiskImagePath.empty())
			s += mDiskImagePath;

		s += L']';

		SetCaption(s.c_str());
	} else {
		SetCaption(mBaseCaption.c_str());
	}
}

////////////////////////////////////////////////////////////////////////////////

extern ATSimulator g_sim;

void ATUIShowDialogDiskEditor() {
	if (!g_pATUIDiskEditorDialog) {
		vdautoptr ed { new ATUIDiskEditorDialog(&g_sim) };

		if (!ed->Create(ATUIGetMainWindow()))
			return;

		ed->Show();
		ed.release();
	}

	g_pATUIDiskEditorDialog->Show();
	g_pATUIDiskEditorDialog->Activate();
}

void ATUIShowDialogDiskEditorStandalone(const wchar_t *pathOpt) {
	// will auto-destroy itself
	auto *ed = new ATUIDiskEditorDialog(nullptr);

	ed->ShowDialog(nullptr);
}
