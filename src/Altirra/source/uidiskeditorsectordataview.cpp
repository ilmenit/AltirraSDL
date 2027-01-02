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
#include <vd2/VDDisplay/font.h>
#include <vd2/VDDisplay/renderer.h>
#include <vd2/VDDisplay/renderergdi.h>
#include <at/atio/diskimage.h>
#include <at/atnativeui/genericdialog.h>
#include "oshelper.h"
#include "resource.h"
#include "uidiskeditorsectordataview.h"

ATUIDiskEditorHexView::ATUIDiskEditorHexView() {
	mLineHeight = 1;

	mSectorOriginalData.resize(256);

	for(int i=0; i<256; ++i)
		mSectorOriginalData[i] = (uint8)i;

	mSectorData = mSectorOriginalData;

	SetWantArrowKeys();
	SetWantChars();
	SetWantTab();
	SetWantEnter();
}

vdspan<const uint8> ATUIDiskEditorHexView::GetSectorData() const {
	return mSectorData;
}

void ATUIDiskEditorHexView::SetSectorData(vdspan<const uint8> data) {
	mSectorOriginalData.assign(data.begin(), data.end());
	mSectorData = mSectorOriginalData;

	SetCursorPos(0, false, false);
	RebuildLines();
	OnSize();
	Invalidate();
}

bool ATUIDiskEditorHexView::IsModified() const {
	return mSectorData != mSectorOriginalData;
}

void ATUIDiskEditorHexView::SetCursorPos(sint32 pos, bool secondDigit, bool text) {
	if (pos >= (sint32)mSectorData.size())
		pos = (sint32)mSectorData.size() - 1;

	if (mCursorPos != pos || mbCursorDigit != secondDigit || mbCursorText != text) {
		sint32 oldPos = mCursorPos;

		mCursorPos = pos;
		mbCursorDigit = secondDigit;
		mbCursorText = text;

		InvalidateLineWithByte(oldPos);
		InvalidateLineWithByte(pos);
	}
}

void ATUIDiskEditorHexView::OnCreate() {
	RebuildLines();

	OnSize();
}

void ATUIDiskEditorHexView::OnSize() {
	const vdsize32 sz = GetClientSize();
	const float dpi = GetWindowDpi();
	const sint32 fontHeight = VDRoundToInt32((14.0f / 96.0f) * dpi);

	if (mFontHeight != fontHeight) {
		mFontHeight = fontHeight;

		VDCreateDisplaySystemFont(fontHeight, false, "Lucida Console", ~mpHexFont);

		if (mpHexFont) {
			VDDisplayFontMetrics metrics;
			mpHexFont->GetMetrics(metrics);

			mLineHeight = metrics.mAscent + metrics.mDescent;
			mCharWidth = mpHexFont->MeasureString(L"0", 1, false).w;
		}

		Invalidate();
	}

	mCanvasHeight = mLineHeight * mLineCount;

	SetScrollParams(false, std::nullopt, std::pair<sint32, sint32>(0, std::max<sint32>(mScrollX + sz.w - 1, 1000)), sz.w);
	UpdateVScroll();

	SetScrollVisible(false, true);
	SetScrollVisible(true, true);
}

void ATUIDiskEditorHexView::OnPaint(IVDDisplayRenderer& rdr0) {
	IVDDisplayRendererGDI& rdr = static_cast<IVDDisplayRendererGDI&>(rdr0);

	rdr.SetColorRGB(0);
	rdr.Clear();

	rdr.AddOffset(-mScrollX, -mScrollY);

	if (!mCursorRect.empty()) {
		rdr.SetColorRGB(0xFFE0E0E0);
		rdr.FillRectF(vdfloat2 { mCursorRect.left, mCursorRect.top }, vdfloat2 { mCursorRect.width(), mCursorRect.height() });
	}

	if (mpHexFont) {
		rdr.SetTextFont(*mpHexFont);
		rdr.SetTextBkTransp();

		static constexpr uint32 kTextColorDefault = 0xD8D8D8;
		static constexpr uint32 kTextColorHighlighted = 0x080808;
		static constexpr uint32 kTextColorModified = 0xFF0000;
		static constexpr uint32 kBgColorHighlighted = 0xE0E0E0;

		for(int i=0; i<mLineCount; ++i) {
			const sint32 y = mLineHeight * i;
			const sint32 byteRange1 = i*16;
			const sint32 byteRange2 = byteRange1 + 16;
			uint32 normalMask = UINT32_C(0xFFFFFFFF);
			uint32 highlightMask = 0;
			uint32 modifiedMask = 0;

			if (mCursorPos >= byteRange1 && mCursorPos < byteRange2) {
				rdr.SetColorRGB(kBgColorHighlighted);

				if (mbCursorText)
					rdr.FillRect(mCharWidth * (55 + (mCursorPos & 15)), y, mCharWidth, mLineHeight);
				else
					rdr.FillRect(mCharWidth * (6 + 3*(mCursorPos & 15)), y, mCharWidth * 2, mLineHeight);

				highlightMask = UINT32_C(1) << ((mCursorPos & 15) + (mbCursorText ? 16 : 0));
			}

			if (mHighlightedPos >= byteRange1 && mHighlightedPos < byteRange2 && mHighlightedPos != mCursorPos) {
				rdr.SetColorRGB(kBgColorHighlighted);

				if (mbHighlightedText)
					rdr.FillRect(mCharWidth * (55 + (mHighlightedPos & 15)), y, mCharWidth, mLineHeight);
				else
					rdr.FillRect(mCharWidth * (6 + 3*(mHighlightedPos & 15)), y, mCharWidth * 2, mLineHeight);

				highlightMask |= UINT32_C(1) << ((mHighlightedPos & 15) + (mbHighlightedText ? 16 : 0));
			}

			const auto currentLineData = vdspan(mSectorData).subspan(i * 16, 16);
			const auto originalLineData = vdspan(mSectorOriginalData).subspan(i * 16, 16);
			const size_t n = std::min(currentLineData.size(), originalLineData.size());

			for(size_t j = 0; j < n; ++j) {
				if (currentLineData[j] != originalLineData[j])
					modifiedMask |= UINT32_C(0x10001) << j;
			}

			normalMask &= ~modifiedMask;
			normalMask &= ~highlightMask;
			modifiedMask &= ~highlightMask;

			rdr.SetTextColorRGB(kTextColorDefault);

			BuildLine(i, true, normalMask);
			rdr.DrawTextSpan(0, y, mTempLine);

			if (modifiedMask) {
				rdr.SetTextColorRGB(kTextColorModified);

				BuildLine(i, false, modifiedMask);
				rdr.DrawTextSpan(0, y, mTempLine);
			}

			if (highlightMask) {
				rdr.SetTextColorRGB(kTextColorHighlighted);

				BuildLine(i, false, highlightMask);
				rdr.DrawTextSpan(0, y, mTempLine);
			}
		}
	}
}

bool ATUIDiskEditorHexView::OnMouseDown(const vdpoint32& pt, int button) {
	if (button < 2) {
		auto ht = HitTestByte(pt);

		if (ht.mPos >= 0)
			SetCursorPos((uint32)ht.mPos, false, ht.mbText);

		return true;
	}

	return false;
}

void ATUIDiskEditorHexView::OnMouseMove(const vdpoint32& pt) {
	auto ht = HitTestByte(pt);
	SetHighlightedPos(ht.mPos, ht.mbText);
}

void ATUIDiskEditorHexView::OnMouseWheel(const ATUIMouseWheelEvent& event) {
	mScrollYAccum += event.mLineDelta * (float)mLineHeight;

	sint32 deltaPixels = (sint32)mScrollYAccum;
	mScrollYAccum -= (float)deltaPixels;

	deltaPixels += event.mPageDelta * std::max<sint32>(1, mHeight / mLineHeight) * mLineHeight;

	OnVScroll(mScrollY - deltaPixels);
}

void ATUIDiskEditorHexView::OnMouseLeave() {
	SetHighlightedPos(-1, false);
}

void ATUIDiskEditorHexView::OnHScroll(sint32 pos) {
	if (pos < 0)
		pos = 0;

	sint32 delta = mScrollX - pos;
	if (delta) {
		mScrollX = pos;

		ScrollArea(delta, 0);
	}
}

void ATUIDiskEditorHexView::OnVScroll(sint32 pos) {
	pos = std::clamp<sint32>(pos, 0, std::max<sint32>(std::max<sint32>(mCanvasHeight - mHeight, 0), mScrollY));

	sint32 delta = mScrollY - pos;
	if (mScrollY != pos) {
		mScrollY = pos;

		ScrollArea(0, delta);

		UpdateVScroll();
	}
}

bool ATUIDiskEditorHexView::OnKeyDown(const ATUIKeyEvent& event) {
	switch(event.mVirtKey) {
		case kATUIVK_Home:
			SetCursorPos(mCursorPos & ~(uint32)15, false, mbCursorText);
			break;

		case kATUIVK_End:
			SetCursorPos(mCursorPos | 15, false, mbCursorText);
			break;

		case kATUIVK_Left:
			if (mCursorPos > 0)
				SetCursorPos(mCursorPos - 1, false, mbCursorText);
			return true;

		case kATUIVK_Right:
			SetCursorPos(mCursorPos + 1, false, mbCursorText);
			return true;

		case kATUIVK_Up:
			if (mCursorPos >= 16)
				SetCursorPos(mCursorPos - 16, false, mbCursorText);
			return true;

		case kATUIVK_Down:
			SetCursorPos(mCursorPos + 16, false, mbCursorText);
			return true;

		case kATUIVK_Tab:
			SetCursorPos(mCursorPos, false, !mbCursorText);
			return true;
	}

	return false;
}

bool ATUIDiskEditorHexView::OnChar(const ATUICharEvent& event) {
	if (mbCursorText) {
		if (event.mCh >= 0x20 && event.mCh < 0x7F) {
			mSectorData[mCursorPos] = (uint8)event.mCh;

			InvalidateLine(mCursorPos >> 4);

			SetCursorPos((mCursorPos + 1) % mSectorData.size(), false, true);
			return true;
		}
	} else {
		if ((event.mCh >= 0x30 && event.mCh <= 0x39)
			|| (event.mCh >= 0x41 && event.mCh <= 0x46)
			|| (event.mCh >= 0x61 && event.mCh <= 0x66))
		{
			uint8 digit = (uint8)((event.mCh - 0x10) & 0x1F);

			if (digit >= 10)
				digit -= 7;

			const uint8 mask = mbCursorDigit ? 0x0F : 0xF0;
			uint8 v = mSectorData[mCursorPos];

			mSectorData[mCursorPos] = v ^ (mask & (v ^ (digit * 0x11)));

			InvalidateLine(mCursorPos >> 4);

			if (mbCursorDigit)
				SetCursorPos((mCursorPos + 1) % mSectorData.size(), false, false);
			else
				SetCursorPos(mCursorPos, true, false);

			return true;
		}
	}

	return false;
}

void ATUIDiskEditorHexView::SetHighlightedPos(sint32 pos, bool text) {
	if (pos < 0 || pos >= 256)
		pos = -1;

	if (mHighlightedPos != pos || mbHighlightedText != text) {
		sint32 oldPos = mHighlightedPos;
		mHighlightedPos = pos;
		mbHighlightedText = text;

		InvalidateLineWithByte(oldPos);
		InvalidateLineWithByte(pos);
	}
}

void ATUIDiskEditorHexView::UpdateVScroll() {
	SetScrollParams(
		true,
		mScrollY,
		std::pair<sint32, sint32>(
			0,
			std::max<sint32>(mScrollY + mHeight - 1, mCanvasHeight - 1)
		),
		mHeight
	);
}

ATUIDiskEditorHexView::HitTestResult ATUIDiskEditorHexView::HitTestByte(const vdpoint32& pt) {
	const sint32 x = pt.x + mScrollX;
	const sint32 y = pt.y + mScrollY;

	HitTestResult htResult;

	if (x >= 0 && y >= 0) {
		const sint32 lineIndex = y / mLineHeight;

		if (lineIndex < mLineCount) {
			const sint32 charPos = x / mCharWidth;

			if (charPos >= 6 && charPos < 53) {
				htResult.mPos = lineIndex * 16 + (charPos - 6)/3;
				htResult.mbText = false;
			} else if (charPos >= 55 && charPos < 71) {
				htResult.mPos = lineIndex * 16 + (charPos - 55);
				htResult.mbText = true;
			}
		}
	}

	return htResult;
}

void ATUIDiskEditorHexView::RebuildLines() {
	const size_t lines = (mSectorData.size() + 15) >> 4;
	if (mLineCount != lines) {
		mLineCount = lines;

		OnSize();
	}
}

void ATUIDiskEditorHexView::InvalidateLineWithByte(int byteIndex) {
	if (byteIndex >= 0) {
		int lineIndex = byteIndex >> 4;

		if (lineIndex < mLineCount)
			InvalidateLine(lineIndex);
	}
}

void ATUIDiskEditorHexView::InvalidateLine(int lineIndex) {
	sint32 y1 = mLineHeight * lineIndex - mScrollY;
	sint32 y2 = y1 + mLineHeight;

	if (y2 > 0 && y1 < mHeight)
		InvalidateArea(vdrect32(0, y1, mWidth, y2));
}

void ATUIDiskEditorHexView::BuildLine(int lineIndex, bool includeStructure, uint32 byteMask) {
	if (includeStructure)
		mTempLine.sprintf(L"%04X:", lineIndex * 16);
	else
		mTempLine = L"     ";

	int rowStart = 16*lineIndex;
	int rowLen = std::min<int>(16, (int)mSectorData.size() - rowStart);
	for(int j=0; j<rowLen; ++j) {
		uint8 v = mSectorData[rowStart + j];

		if (byteMask & (UINT32_C(1) << j))
			mTempLine.append_sprintf(L" %02X", v);
		else
			mTempLine += L"   ";
	}

	mTempLine.append(3 * (16 - rowLen), L' ');

	if (includeStructure)
		mTempLine += L" |";
	else
		mTempLine += L"  ";

	for(int j=0; j<16; ++j) {
		uint8 v = mSectorData[rowStart + j] & 0x7F;

		if (v < 0x20 || v >= 0x7F)
			v = (uint8)'.';

		if (!(byteMask & (UINT32_C(0x10000) << j)))
			v = (uint8)' ';

		mTempLine += (wchar_t)v;
	}

	mTempLine.append(16 - rowLen, L' ');

	if (includeStructure)
		mTempLine += L"|";
}

////////////////////////////////////////////////////////////////////////////////

ATUIDiskEditorSectorDataDialog::ATUIDiskEditorSectorDataDialog(vdspan<const uint8> sectorData, const wchar_t *label)
	: VDDialogFrameW32(IDD_DISKEDITOR_SECTORDATA)
	, mSectorData(sectorData.begin(), sectorData.end())
	, mLabel(label)
{
	ATUINativeWindow::RegisterForClass<ATUIDiskEditorHexView>(L"ATUIDiskEditorHexView");
}

vdspan<const uint8> ATUIDiskEditorSectorDataDialog::GetSectorData() const {
	return mSectorData;
}

bool ATUIDiskEditorSectorDataDialog::OnLoaded() {
	SetCaption((GetCaption() + L" - " + mLabel).c_str());

	mpHexView = ATUINativeWindow::FromHandle<ATUIDiskEditorHexView>(GetControl(IDC_HEXVIEW));

	if (mpHexView) {
		mResizer.Add(mpHexView->GetWindowHandle(), mResizer.kMC | mResizer.kAvoidFlicker);

		try {
			mpHexView->SetSectorData(mSectorData);
		} catch(const VDException& e) {
			ShowError(e);
			End(0);
			return true;
		}
	}

	mResizer.Add(IDCANCEL, mResizer.kBR);
	mResizer.Add(IDOK, mResizer.kBR);

	ATUIRestoreWindowPlacement(GetWindowHandle(), "DiskEditorSectorData", -1, true);

	SetFocusToControl(IDC_HEXVIEW);
	return true;
}

void ATUIDiskEditorSectorDataDialog::OnDestroy() {
	ATUISaveWindowPlacement(GetWindowHandle(), "DiskEditorSectorData");

	mpHexView = nullptr;

	VDDialogFrameW32::OnDestroy();
}

bool ATUIDiskEditorSectorDataDialog::OnOK() {
	// if there are no modifications, just close cancelled silently
	if (!mpHexView || !mpHexView->IsModified()) {
		End(false);
		return true;
	}

	ATUIGenericDialogOptions opts;
	opts.mhParent = (VDGUIHandle)GetWindowHandle();
	opts.mIconType = kATUIGenericIconType_Info;
	opts.mpTitle = L"Sector Changed";
	opts.mpMessage = L"Save modified sector?";
	opts.mpIgnoreTag = "DiskEditorSaveSector";
	opts.mValidIgnoreMask = kATUIGenericResultMask_Yes;
	opts.mResultMask = kATUIGenericResultMask_YesNoCancel;

	auto result = ATUIShowGenericDialog(opts);
	if (result == kATUIGenericResult_Cancel)
		return true;

	if (result == kATUIGenericResult_Yes) {
		if (mpHexView)
			mSectorData.assign_range(mpHexView->GetSectorData());

		End(true);
	} else {
		End(false);
	}

	return true;
}

bool ATUIDiskEditorSectorDataDialog::OnCancel() {
	return OnOK();
}
