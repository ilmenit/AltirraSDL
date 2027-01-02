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

#ifndef f_AT_UIDISKEDITORSECTORVIEW_H
#define f_AT_UIDISKEDITORSECTORVIEW_H

#include <at/atnativeui/dialog.h>
#include <at/atnativeui/uinativecontrol.h>

class IATEditableDiskImage;

class ATUIDiskEditorHexView final : public ATUINativeControl<
	ATUINativeControlDisplayRenderHandler,
	ATUINativeControlScrollHandler,
	ATUINativeControlMouseInputHandler,
	ATUINativeControlKeyboardInputHandler
> {
public:
	ATUIDiskEditorHexView();

	vdspan<const uint8> GetSectorData() const;
	void SetSectorData(vdspan<const uint8> data);

	bool IsModified() const;

	void SetCursorPos(sint32 pos, bool secondDigit, bool text);

private:
	void OnCreate() override;
	void OnSize() override;
	void OnPaint(IVDDisplayRenderer& rdr) override;
	bool OnMouseDown(const vdpoint32& pt, int button) override;
	void OnMouseMove(const vdpoint32& pt) override;
	void OnMouseWheel(const ATUIMouseWheelEvent& event) override;
	void OnMouseLeave() override;
	void OnHScroll(sint32 pos) override;
	void OnVScroll(sint32 pos) override;
	bool OnKeyDown(const ATUIKeyEvent& event) override;
	bool OnChar(const ATUICharEvent& event) override;

	void SetHighlightedPos(sint32 pos, bool text);

	void UpdateVScroll();

	struct HitTestResult {
		sint32 mPos = -1;
		bool mbText = false;
	};

	HitTestResult HitTestByte(const vdpoint32& pt);

	void RebuildLines();
	void InvalidateLineWithByte(int byteIndex);
	void InvalidateLine(int lineIndex);
	void BuildLine(int lineIndex, bool includeStructure, uint32 byteMask);

	sint32 mCursorPos = 0;
	bool mbCursorDigit = false;
	bool mbCursorText = false;
	sint32 mHighlightedPos = 0;
	bool mbHighlightedText = false;

	sint32 mScrollX = 0;
	sint32 mScrollY = 0;
	float mScrollYAccum = 0;

	sint32 mLineCount = 0;
	sint32 mLineHeight = 0;
	sint32 mCanvasHeight = 0;
	sint32 mFontHeight = 0;
	sint32 mCharWidth = 0;

	vdrect32f mCursorRect {};

	vdfastvector<uint8> mSectorData;
	vdfastvector<uint8> mSectorOriginalData;

	vdrefptr<IVDDisplayFont> mpHexFont;
	VDStringW mTempLine;
};

////////////////////////////////////////////////////////////////////////////////

class ATUIDiskEditorSectorDataDialog final : public VDDialogFrameW32 {
public:
	ATUIDiskEditorSectorDataDialog(vdspan<const uint8> sectorData, const wchar_t *label);

	vdspan<const uint8> GetSectorData() const;

private:
	bool OnLoaded() override;
	void OnDestroy() override;
	bool OnOK() override;
	bool OnCancel() override;

	vdfastvector<uint8> mSectorData;
	vdrefptr<ATUIDiskEditorHexView> mpHexView;
	VDStringW mLabel;
};

#endif
