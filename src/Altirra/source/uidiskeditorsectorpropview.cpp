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
#include <at/atio/diskimage.h>
#include <at/atui/constants.h>
#include "resource.h"
#include "uidiskeditorsectorpropview.h"

ATUIDiskSectorPropertyBaseView::ATUIDiskSectorPropertyBaseView(uint32 dialogId, ATUIDiskSectorPropertyView& parent)
	: VDDialogFrameW32(dialogId)
	, mParent(parent)
{
}

void ATUIDiskSectorPropertyBaseView::PostNCDestroy() {
	Release();
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskSectorPropertyEditView::ATUIDiskSectorPropertyEditView(ATUIDiskSectorPropertyView& parent)
	: ATUIDiskSectorPropertyBaseView(IDD_DISKEDITOR_PROPEDIT, parent)
{
	mEditView.SetOnFocusLost(std::bind_front(&ATUIDiskSectorPropertyEditView::OnFocusLost, this));
	mEditView.SetOnTabPressed(std::bind_front(&ATUIDiskSectorPropertyEditView::OnTabPressed, this));
	mEditView.SetOnEnterPressed(std::bind_front(&ATUIDiskSectorPropertyEditView::OnEnterPressed, this));
	mEditView.SetOnArrowKeyPressed(std::bind_front(&ATUIDiskSectorPropertyEditView::OnArrowKeyPressed, this));
}

void ATUIDiskSectorPropertyEditView::SetText(const wchar_t *s) {
	mEditView.SetCaption(s);
	mEditView.SelectAll();
}

std::optional<float> ATUIDiskSectorPropertyEditView::TryGetFloat() const {
	const VDStringW s = mEditView.GetCaption();
	wchar_t dummy = 0;
	float val = 0;

	if (1 == swscanf(s.c_str(), L" %g %lc", &val, &dummy))
		return val;
	else
		return std::nullopt;
}

bool ATUIDiskSectorPropertyEditView::OnLoaded() {
	AddRef();

	AddProxy(&mEditView, IDC_EDIT);
	mResizer.Add(mEditView.GetWindowHandle(), mResizer.kMC);

	SetFocusToControl(IDC_EDIT);
	return true;
}

void ATUIDiskSectorPropertyEditView::OnFocusLost() {
	mParent.OnSubItemEditCancelled();
}

void ATUIDiskSectorPropertyEditView::OnTabPressed() {
}

void ATUIDiskSectorPropertyEditView::OnEnterPressed() {
	mParent.OnSubItemEditCompleted();
}

bool ATUIDiskSectorPropertyEditView::OnArrowKeyPressed(uint32 vk) {
	if (vk == kATUIVK_Up) {
		mParent.OnSubItemEditMoveUp();
		return true;
	} else if (vk == kATUIVK_Down) {
		mParent.OnSubItemEditMoveDown();
		return true;
	}

	return false;
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskSectorPropertyComboView::ATUIDiskSectorPropertyComboView(ATUIDiskSectorPropertyView& parent, ATUIDiskEditorSectorProperty property)
	: ATUIDiskSectorPropertyBaseView(IDD_DISKEDITOR_PROPCOMBO, parent)
	, mProperty(property)
{
	mComboView.SetOnFocusLost(std::bind_front(&ATUIDiskSectorPropertyComboView::OnFocusLost, this));
}

bool ATUIDiskSectorPropertyComboView::OnLoaded() {
	AddRef();

	AddProxy(&mComboView, IDC_COMBO);
	mResizer.Add(mComboView.GetWindowHandle(), mResizer.kMC);

	if (mProperty == ATUIDiskEditorSectorProperty::Encoding) {
		mComboView.AddItem(L"FM");
		mComboView.AddItem(L"MFM");
		mComboView.AddItem(L"FM (300 RPM)");
		mComboView.AddItem(L"MFM (300 RPM)");
		mComboView.AddItem(L"FM HD (360 RPM)");
		mComboView.AddItem(L"FM HD (300 RPM)");
		mComboView.AddItem(L"MFM HD (360 RPM)");
		mComboView.AddItem(L"MFM HD (300 RPM)");
	}

	SetFocusToControl(IDC_COMBO);
	return true;
}

void ATUIDiskSectorPropertyComboView::OnFocusLost() {
	mParent.OnSubItemEditCancelled();
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskSectorPropertyMenuView::ATUIDiskSectorPropertyMenuView(ATUIDiskSectorPropertyView& parent, ATUIDiskEditorSectorProperty property, uint32 value)
	: ATUIDiskSectorPropertyBaseView(IDD_DISKEDITOR_PROPMENU, parent)
	, mProperty(property)
	, mValue(value)
{
	mButtonView.SetOnDropDown(std::bind_front(&ATUIDiskSectorPropertyMenuView::OnDropDown, this));
	mButtonView.SetOnClicked(std::bind_front(&ATUIDiskSectorPropertyMenuView::OnDropDown, this));
}

bool ATUIDiskSectorPropertyMenuView::OnLoaded() {
	AddRef();

	AddProxy(&mButtonView, IDC_BUTTON);
	mResizer.Add(mButtonView.GetWindowHandle(), mResizer.kMC);

	OnDataExchange(false);

	SetFocusToControl(IDC_BUTTON);
	return true;
}

void ATUIDiskSectorPropertyMenuView::OnDataExchange(bool write) {
	if (write) {
	} else {
		mButtonView.SetCaption(ATUIDiskSectorPropertyView::GetLabelForFDCStatus((uint8)mValue).c_str());
	}
}

void ATUIDiskSectorPropertyMenuView::OnDropDown() {
	uint8 fdcStatus = (uint8)mValue;

	ATUIPopupMenuBuilder menuBuilder;
	if ((fdcStatus & 0x70) == 0x70)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"Normal Record");

	if ((fdcStatus & 0x60) == 0x00)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"Deleted Record\tRT6+RT5");

	if ((fdcStatus & 0x60) == 0x20)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"User Record 2\tRT6");

	if ((fdcStatus & 0x60) == 0x40)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"User Record 1\tRT5");

	if ((fdcStatus & 0x18) == 0x00)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"Address CRC Error\tCRC+RNF");

	if ((fdcStatus & 0x18) == 0x08)
		menuBuilder.SetNextItemRadioChecked();
	menuBuilder.AddItem(L"No Data Field\tRNF");

	menuBuilder.AddSeparator();

	if ((fdcStatus & 0x18) == 0x10)
		menuBuilder.SetNextItemChecked();
	menuBuilder.AddItem(L"Data CRC Error\tCRC");

	if (!(fdcStatus & 0x04))
		menuBuilder.SetNextItemChecked();
	menuBuilder.AddItem(L"Lost Data (Long Sector)\tLD");

	switch(ActivateCommandPopupMenuReturnId(mButtonView, menuBuilder.GetPopupMenu(), nullptr)) {
		case 1:		// normal
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;
			fdcStatus |= 0x60;
			break;

		case 2:		// deleted
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;

			fdcStatus &= 0x9F;
			break;

		case 3:		// user 2
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;

			fdcStatus &= 0x9F;
			fdcStatus |= 0x20;
			break;

		case 4:		// user 1
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;

			fdcStatus &= 0x9F;
			fdcStatus |= 0x40;
			break;

		case 5:		// address CRC
			fdcStatus = 0xE7;
			break;

		case 6:		// missing data field
			fdcStatus = 0xEF;
			break;

		case 7:		// data CRC
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;
			fdcStatus ^= 0x08;

			// Data CRC error requires that the operation finished, so DRQ+BSY cannot be set.
			if (!(fdcStatus & 0x08))
				fdcStatus |= 0x03;
			break;

		case 8:		// long sector
			// This status applies to the data field, so clear RNF or RNF+CRC statuses.
			if (!(fdcStatus & 0x10))
				fdcStatus |= 0x18;

			fdcStatus ^= 0x04;

			// if we cleared long sector, also clear DRQ+BSY
			if (fdcStatus & 0x04)
				fdcStatus |= 0x03;
			break;
	}

	if (mValue != fdcStatus) {
		mValue = fdcStatus;

		OnDataExchange(false);

		mParent.OnSubItemEditUpdated();
	}
}

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskSectorPropertyView::PropertyItem final : public vdrefcounted<IVDUIListViewVirtualItem> {
public:
	PropertyItem(ATUIDiskEditorSectorProperty property)
		: mProperty(property)
	{
	}

	void GetText(int subItem, VDStringW& s) const override;

	ATUIDiskEditorSectorProperty mProperty;
	VDStringW mValue;
};

void ATUIDiskSectorPropertyView::PropertyItem::GetText(int subItem, VDStringW& s) const {
	if (subItem == 0) {
		switch(mProperty) {
			case ATUIDiskEditorSectorProperty::VSec:
				s = L"VSec";
				break;

			case ATUIDiskEditorSectorProperty::Track:
				s = L"Track";
				break;

			case ATUIDiskEditorSectorProperty::Sector:
				s = L"Sector";
				break;

			case ATUIDiskEditorSectorProperty::Size:
				s = L"Size";
				break;

			case ATUIDiskEditorSectorProperty::Encoding:
				s = L"Encoding";
				break;

			case ATUIDiskEditorSectorProperty::RotPos:
				s = L"Rot. position";
				break;

			case ATUIDiskEditorSectorProperty::FDCStatus:
				s = L"FDC status";
				break;

			case ATUIDiskEditorSectorProperty::WeakDataOffset:
				s = L"Weak data offset";
				break;
		}

		return;
	}

	s = mValue;
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskSectorPropertyView::ATUIDiskSectorPropertyView()
	: VDDialogFrameW32(IDD_DISKSECTORPROPS)
{
	mListView.OnItemSelectionChanged() += mDelSelectionChanged.Bind(this, &ATUIDiskSectorPropertyView::OnItemSelectionChanged);
	mListView.SetOnSubItemSelected(std::bind_front(&ATUIDiskSectorPropertyView::OnSubItemSelected, this));
	mListView.SetOnEnterPressed(std::bind_front(&ATUIDiskSectorPropertyView::OnListEnterPressed, this));
}

ATUIDiskSectorPropertyView::~ATUIDiskSectorPropertyView() {
}

void ATUIDiskSectorPropertyView::SetSector(uint32 vsec, uint32 psec, const ATDiskPhysicalSectorInfo& psi, const ATDiskGeometryInfo& geo) {
	OnSubItemEditCancelled();

	mVSecIndex = vsec;
	mPSecIndex = psec;
	mPhysInfo = psi;
	mGeometryInfo = geo;

	mListView.SetRedraw(false);

	if (!mpPropItemVSec) {
		mpPropItemVSec = new PropertyItem(ATUIDiskEditorSectorProperty::VSec);
		mpPropItemTrack = new PropertyItem(ATUIDiskEditorSectorProperty::Track);
		mpPropItemSector = new PropertyItem(ATUIDiskEditorSectorProperty::Sector);
		mpPropItemSize = new PropertyItem(ATUIDiskEditorSectorProperty::Size);
		mpPropItemEncoding = new PropertyItem(ATUIDiskEditorSectorProperty::Encoding);
		mpPropItemRotPos = new PropertyItem(ATUIDiskEditorSectorProperty::RotPos);
		mpPropItemFDCStatus = new PropertyItem(ATUIDiskEditorSectorProperty::FDCStatus);
		mpPropItemWeakDataOffset = new PropertyItem(ATUIDiskEditorSectorProperty::WeakDataOffset);

		mListView.InsertVirtualItem(-1, mpPropItemVSec);
		mListView.InsertVirtualItem(-1, mpPropItemTrack);
		mListView.InsertVirtualItem(-1, mpPropItemSector);
		mListView.InsertVirtualItem(-1, mpPropItemSize);
		mListView.InsertVirtualItem(-1, mpPropItemEncoding);
		mListView.InsertVirtualItem(-1, mpPropItemRotPos);
		mListView.InsertVirtualItem(-1, mpPropItemFDCStatus);
		mListView.InsertVirtualItem(-1, mpPropItemWeakDataOffset);
	}

	RefreshItem(ATUIDiskEditorSectorProperty::VSec);
	RefreshItem(ATUIDiskEditorSectorProperty::Track);
	RefreshItem(ATUIDiskEditorSectorProperty::Sector);
	RefreshItem(ATUIDiskEditorSectorProperty::Size);
	RefreshItem(ATUIDiskEditorSectorProperty::Encoding);
	RefreshItem(ATUIDiskEditorSectorProperty::RotPos);
	RefreshItem(ATUIDiskEditorSectorProperty::FDCStatus);
	RefreshItem(ATUIDiskEditorSectorProperty::WeakDataOffset);

	mListView.AutoSizeColumns();
	mListView.SetRedraw(true);
}

void ATUIDiskSectorPropertyView::SetOnPropertyChanged(PropertyChangedFn fn) {
	mpOnPropertyChanged = std::move(fn);
}

VDStringW ATUIDiskSectorPropertyView::GetLabelForFDCStatus(uint8 fdcStatus) {
	VDStringW s;

	s.sprintf(L"$%02X (", fdcStatus);

	if (fdcStatus == 0xFF) {
		s += L"Normal)";
	} else {
		// check for RNF, which indicates no data field
		if (!(fdcStatus & 0x10)) {
			if (!(fdcStatus & 0x08))
				s += L"Address CRC)";
			else
				s += L"No Data Field)";
		} else {
			switch(fdcStatus & 0x60) {
				case 0x60:
					break;

				case 0x40:
					s += L"User Record 1, ";
					break;

				case 0x20:
					s += L"User Record 2, ";
					break;

				case 0x00:
					s += L"Deleted, ";
					break;
			}

			if ((fdcStatus & 0x08) != 0x08)
				s += L"Data CRC, ";

			if ((fdcStatus & 0x04) != 0x04)
				s += L"Lost Data, ";

			if (s.back() == ' ') {
				s.pop_back();
				s.pop_back();
			}

			s += L')';
		}
	}
	return s;
}

bool ATUIDiskSectorPropertyView::OnLoaded() {
	AddProxy(&mListView, IDC_LIST);

	mResizer.Add(mListView.GetHandle(), mResizer.kMC | mResizer.kAvoidFlicker);

	mListView.SetClipSiblings(true);
	mListView.SetFullRowSelectEnabled(true);
	mListView.InsertColumn(0, L"Property", 100);
	mListView.InsertColumn(1, L"Value", -1);

	return false;
}

void ATUIDiskSectorPropertyView::OnListEnterPressed() {
	int item = mListView.GetSelectedIndex();

	if (item >= 0) {
		EditItem((uint32)item);
	}
}

void ATUIDiskSectorPropertyView::OnItemSelectionChanged(VDUIProxyListView *sender, int item) {
	if (mpEditView && item != mCurrentPropertyEditItem)
		OnSubItemEditCancelled();
}

void ATUIDiskSectorPropertyView::OnSubItemSelected(uint32 item, uint32 subItem) {
	if (subItem == 1) {
		EditItem(item);
	}
}

void ATUIDiskSectorPropertyView::OnSubItemEditCompleted() {
	CommitItem();
	OnSubItemEditCancelled();
}

void ATUIDiskSectorPropertyView::OnSubItemEditUpdated() {
	CommitItem();
}

void ATUIDiskSectorPropertyView::OnSubItemEditCancelled() {
	if (mpEditView) {
		mpEditView->Destroy();
		mpEditView = nullptr;
		mCurrentPropertyEditItem = -1;

		mListView.Focus();
	}
}

void ATUIDiskSectorPropertyView::OnSubItemEditMoveUp() {
	PostCall(std::bind_front(&ATUIDiskSectorPropertyView::OnSubItemEditMove2, this, -1));
}

void ATUIDiskSectorPropertyView::OnSubItemEditMoveDown() {
	PostCall(std::bind_front(&ATUIDiskSectorPropertyView::OnSubItemEditMove2, this, +1));
}

void ATUIDiskSectorPropertyView::OnSubItemEditMove2(int delta) {
	int sel = mListView.GetSelectedIndex();

	if (sel < 0)
		return;

	mListView.SetSelectedIndex(std::clamp<int>(sel + delta, 0, mListView.GetItemCount() - 1));
}

void ATUIDiskSectorPropertyView::EditItem(uint32 item) {
	if (mCurrentPropertyEditItem != (sint32)item) {
		mCurrentPropertyEditItem = (sint32)item;

		if (mpEditView) {
			// disconnect edit view first so it doesn't try to hijack focus
			vdrefptr p = std::move(mpEditView);
			mpEditView = nullptr;

			p->Destroy();
		}

		auto *propItem = static_cast<PropertyItem *>(mListView.GetVirtualItem(item));
		if (propItem) {
			bool isMenu = false;

			if (propItem->mProperty == ATUIDiskEditorSectorProperty::Encoding) {
				vdrefptr p { new ATUIDiskSectorPropertyComboView(*this, propItem->mProperty) };
				p->Create((VDGUIHandle)GetWindowHandle());

				mpEditView = std::move(p);
			} else if (propItem->mProperty == ATUIDiskEditorSectorProperty::FDCStatus) {
				vdrefptr p { new ATUIDiskSectorPropertyMenuView(*this, propItem->mProperty, mPhysInfo.mFDCStatus) };
				p->Create((VDGUIHandle)GetWindowHandle());

				mpEditView = std::move(p);
				isMenu = true;
			} else {
				vdrefptr p { new ATUIDiskSectorPropertyEditView(*this) };
				p->Create((VDGUIHandle)GetWindowHandle());
				p->SetText(propItem->mValue.c_str());

				mpEditView = std::move(p);
			}

			if (mpEditView) {
				mpEditView->BringToFront();

				vdrect32 r = mListView.GetSubItemArea(item, 1);

				// expand the height of the ield slightly if it's a menu field
				if (isMenu) {
					const sint32 yEdge = GetDpiScaledMetricYEdge();

					r.top -= yEdge*2;
					r.bottom += yEdge*2;
				}

				mpEditView->SetArea(r);

				if (!mpEditView->HasNestedFocus())
					mpEditView->Focus();
			}
		}
	}
}

void ATUIDiskSectorPropertyView::CommitItem() {
	if (!mpEditView || mCurrentPropertyEditItem < 0 || !mpOnPropertyChanged)
		return;

	auto *propItem = static_cast<PropertyItem *>(mListView.GetVirtualItem(mCurrentPropertyEditItem));
	if (!propItem)
		return;

	const auto prop = propItem->mProperty;
	switch(prop) {
		case ATUIDiskEditorSectorProperty::RotPos:
			if (auto parsedPos = static_cast<ATUIDiskSectorPropertyEditView *>(mpEditView.get())->TryGetFloat();
				parsedPos.has_value())
			{
				float pos = parsedPos.value();
				pos -= floorf(pos);

				// ATX precision is 1/26K and we don't really need more than ~1/100K.
				if (fabsf(mPhysInfo.mRotPos - pos) >= 1.0f / 131072.0f) {
					mPhysInfo.mRotPos = pos;
					RefreshItem(ATUIDiskEditorSectorProperty::RotPos);

					mpOnPropertyChanged(mVSecIndex, mPSecIndex, mPhysInfo, prop);
				}
			} else {
				OnFailedCommit();
			}
			break;

		case ATUIDiskEditorSectorProperty::FDCStatus: {
			const uint8 fdcStatus = (uint8)static_cast<ATUIDiskSectorPropertyMenuView *>(mpEditView.get())->GetValue();

			if (mPhysInfo.mFDCStatus != fdcStatus) {
				mPhysInfo.mFDCStatus = fdcStatus;

				RefreshItem(ATUIDiskEditorSectorProperty::FDCStatus);

				mpOnPropertyChanged(mVSecIndex, mPSecIndex, mPhysInfo, prop);
			}
			break;
		}

		default:
			break;
	}
}

void ATUIDiskSectorPropertyView::OnFailedCommit() {
	PlayAlert();
}

void ATUIDiskSectorPropertyView::RefreshItem(ATUIDiskEditorSectorProperty prop) {
	switch(prop) {
		case ATUIDiskEditorSectorProperty::VSec:
			mpPropItemVSec->mValue.sprintf(L"%u", mVSecIndex + 1);
			break;

		case ATUIDiskEditorSectorProperty::Track:
			mpPropItemTrack->mValue.sprintf(L"%u", mVSecIndex / 18);
			break;

		case ATUIDiskEditorSectorProperty::Sector:
			mpPropItemSector->mValue.sprintf(L"%u", mVSecIndex % 18 + 1);
			break;

		case ATUIDiskEditorSectorProperty::Size:
			mpPropItemSize->mValue.sprintf(L"%u", mPhysInfo.mPhysicalSize);
			break;

		case ATUIDiskEditorSectorProperty::Encoding:
			mpPropItemEncoding->mValue = mPhysInfo.mbMFM ? L"MFM" : L"FM";

			if (mGeometryInfo.mbHighDensity)
				mpPropItemEncoding->mValue += L" High Density";

			break;

		case ATUIDiskEditorSectorProperty::RotPos:
			mpPropItemRotPos->mValue.sprintf(L"%.5f", mPhysInfo.mRotPos);
			break;

		case ATUIDiskEditorSectorProperty::FDCStatus:
			mpPropItemFDCStatus->mValue = GetLabelForFDCStatus(mPhysInfo.mFDCStatus);
			break;

		case ATUIDiskEditorSectorProperty::WeakDataOffset:
			mpPropItemWeakDataOffset->mValue.sprintf(L"%d", mPhysInfo.mWeakDataOffset);
			break;
	}

	mListView.RefreshItem((int)prop);
}
