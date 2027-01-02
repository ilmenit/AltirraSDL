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

#ifndef f_AT_UIDISKEDITORSECTORPROPVIEW_H
#define f_AT_UIDISKEDITORSECTORPROPVIEW_H

#include <at/atnativeui/dialog.h>
#include "uidiskeditordefs.h"

class ATUIDiskSectorPropertyView;
struct ATDiskPhysicalSectorInfo;
struct ATDiskGeometryInfo;

class ATUIDiskSectorPropertyBaseView : public VDDialogFrameW32, public vdrefcount {
public:
	ATUIDiskSectorPropertyBaseView(uint32 dialogId, ATUIDiskSectorPropertyView& parent);

	void PostNCDestroy() override;

protected:
	ATUIDiskSectorPropertyView& mParent;
};

class ATUIDiskSectorPropertyEditView final : public ATUIDiskSectorPropertyBaseView {
public:
	ATUIDiskSectorPropertyEditView(ATUIDiskSectorPropertyView& parent);

	void SetText(const wchar_t *s);
	std::optional<float> TryGetFloat() const;

private:
	bool OnLoaded() override;

	void OnFocusLost();
	void OnTabPressed();
	void OnEnterPressed();
	bool OnArrowKeyPressed(uint32 vk);

	VDUIProxyEditControl mEditView;
};

class ATUIDiskSectorPropertyComboView final : public ATUIDiskSectorPropertyBaseView {
public:
	ATUIDiskSectorPropertyComboView(ATUIDiskSectorPropertyView& parent, ATUIDiskEditorSectorProperty property);

private:
	bool OnLoaded() override;

	void OnFocusLost();

	VDUIProxyComboBoxControl mComboView;

	ATUIDiskEditorSectorProperty mProperty;
};

class ATUIDiskSectorPropertyMenuView final : public ATUIDiskSectorPropertyBaseView {
public:
	ATUIDiskSectorPropertyMenuView(ATUIDiskSectorPropertyView& parent, ATUIDiskEditorSectorProperty property, uint32 value);

	uint32 GetValue() const { return mValue; }

private:
	bool OnLoaded() override;
	void OnDataExchange(bool write) override;

	void OnDropDown();

	VDUIProxyButtonControl mButtonView;

	ATUIDiskEditorSectorProperty mProperty;
	uint32 mValue = 0;
};

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskSectorPropertyView final : public VDDialogFrameW32 {
	friend class ATUIDiskSectorPropertyEditView;
	friend class ATUIDiskSectorPropertyMenuView;
	friend class ATUIDiskSectorPropertyComboView;

public:
	ATUIDiskSectorPropertyView();
	~ATUIDiskSectorPropertyView();

	void SetSector(uint32 vsecIndex, uint32 psecIndex, const ATDiskPhysicalSectorInfo& psi, const ATDiskGeometryInfo& geo);

	using PropertyChangedFn = vdfunction<void(uint32 vsecIndex, uint32 psecIndex, const ATDiskPhysicalSectorInfo&, ATUIDiskEditorSectorProperty)>;
	void SetOnPropertyChanged(PropertyChangedFn fn);

	static VDStringW GetLabelForFDCStatus(uint8 fdcStatus);

private:
	class PropertyItem;

	bool OnLoaded() override;

	void OnListEnterPressed();

	void OnItemSelectionChanged(VDUIProxyListView *sender, int item);
	void OnSubItemSelected(uint32 item, uint32 subItem);
	void OnSubItemEditCompleted();
	void OnSubItemEditUpdated();
	void OnSubItemEditCancelled();
	void OnSubItemEditMoveUp();
	void OnSubItemEditMoveDown();
	void OnSubItemEditMove2(int delta);

	void EditItem(uint32 item);
	void CommitItem();
	void OnFailedCommit();
	void RefreshItem(ATUIDiskEditorSectorProperty prop);

	VDUIProxyListView mListView;

	sint32 mCurrentPropertyEditItem = -1;
	vdrefptr<ATUIDiskSectorPropertyBaseView> mpEditView;

	vdrefptr<PropertyItem> mpPropItemVSec;
	vdrefptr<PropertyItem> mpPropItemTrack;
	vdrefptr<PropertyItem> mpPropItemSector;
	vdrefptr<PropertyItem> mpPropItemSize;
	vdrefptr<PropertyItem> mpPropItemEncoding;
	vdrefptr<PropertyItem> mpPropItemRotPos;
	vdrefptr<PropertyItem> mpPropItemFDCStatus;
	vdrefptr<PropertyItem> mpPropItemWeakDataOffset;

	uint32 mPSecIndex = 0;
	uint32 mVSecIndex = 0;
	ATDiskGeometryInfo mGeometryInfo;
	ATDiskPhysicalSectorInfo mPhysInfo;
	PropertyChangedFn mpOnPropertyChanged;

	VDDelegate mDelSelectionChanged;
};

#endif
