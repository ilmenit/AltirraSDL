//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2009-2016 Avery Lee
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

#include <stdafx.h>
#include <at/atnativeui/dialog.h>
#include <at/atnativeui/uiproxies.h>
#include "compatdb.h"
#include "compatengine.h"
#include "uicompat.h"
#include "resource.h"

const wchar_t *ATUICompatGetKnownTagDisplayName(ATCompatKnownTag knownTag) {
	static constexpr const wchar_t *kKnownTagNames[] = {
		L"Requires BASIC",
		L"Requires Atari BASIC revision A",
		L"Requires Atari BASIC revision B",
		L"Requires Atari BASIC revision C",
		L"Requires BASIC disabled",
		L"Requires OS-A",
		L"Requires OS-B",
		L"Requires XL/XE OS",
		L"Requires accurate disk timing",
		L"Requires no additional CIO devices",
		L"Requires no expanded memory",
		L"Requires CTIA",
		L"Incompatible with Ultimate1MB",
		L"Requires 6502 undocumented opcodes",
		L"Incompatible with 65C816 24-bit addressing",
		L"Requires writable disk",
		L"Incompatible with floating data bus",
		L"Cart: Use 5200 8K mapper",
		L"Cart: Use 5200 one-chip 16K mapper",
		L"Cart: Use 5200 two-chip 16K mapper",
		L"Cart: Use 5200 32K mapper",
		L"Cart: Use OSS 034M mapper",
		L"Cart: Use OSS 043M mapper",
		L"Cart: Use OSS M091 mapper",
		L"Requires 60Hz (NTSC ANTIC)",
		L"Requires 50Hz (PAL ANTIC)",
		L"Program has a known serious bug",
		L"Bad dump"
	};

	static_assert(vdcountof(kKnownTagNames) == (size_t)kATCompatKnownTagCount - 1);

	const size_t index = (size_t)knownTag - 1;
	if (index < vdcountof(kKnownTagNames))
		return kKnownTagNames[index];

	return L"<Unknown tag>";
}

class ATUIDialogCompatWarning final : public VDDialogFrameW32 {
public:
	ATUIDialogCompatWarning(const ATCompatDBTitle *title, vdspan<const ATCompatFoundIssue> issues);

private:
	bool OnLoaded() override;
	void OnDataExchange(bool write) override;

	void OnAutoAdjust();
	void OnPause();
	void OnIgnore();

	vdspan<const ATCompatFoundIssue> mIssues;
	const ATCompatDBTitle *mpTitle;
	bool mbCanAdjust = false;

	VDUIProxyButtonControl mButtonAutoAdjust;
	VDUIProxyButtonControl mButtonPause;
	VDUIProxyButtonControl mButtonIgnore;
	VDUIProxyRichEditControl mDiagnosisView;
};

ATUIDialogCompatWarning::ATUIDialogCompatWarning(const ATCompatDBTitle *title, vdspan<const ATCompatFoundIssue> issues)
	: VDDialogFrameW32(IDD_COMPATIBILITY)
	, mIssues(issues)
	, mpTitle(title)
{
	mButtonAutoAdjust.SetOnClicked([this] { OnAutoAdjust(); });
	mButtonPause.SetOnClicked([this] { OnPause(); });
	mButtonIgnore.SetOnClicked([this] { OnIgnore(); });

	for(const auto& issue : mIssues) {
		if (ATCompatIsKnownTagFixableByConfig(issue.mKnownTag)) {
			mbCanAdjust = true;
			break;
		}
	}
}

bool ATUIDialogCompatWarning::OnLoaded() {
	AddProxy(&mButtonAutoAdjust, IDC_AUTOADJUST);
	AddProxy(&mButtonPause, IDC_PAUSE);
	AddProxy(&mButtonIgnore, IDC_IGNORE);
	AddProxy(&mDiagnosisView, IDC_DIAGNOSIS);

	mButtonAutoAdjust.SetVisible(mbCanAdjust);

	VDStringW textw;
	VDStringA rtf;
	
	rtf = R"---({\rtf1\ansi\ansicpg1252 )---";

	textw.sprintf(
		mbCanAdjust
			? L"The title \"%ls\" being booted has compatibility issues with current settings:"
			: L"The title \"%ls\" being booted has compatibility issues:"
		, VDTextU8ToW(VDStringSpanA(mpTitle->mName.c_str())).c_str()
	);

	mDiagnosisView.AppendEscapedRTF(rtf, textw.c_str());

	rtf += "\\par ";
	rtf += "\\par ";

	rtf.append("{{\\*\\pn\\pnlvlblt\\pnindent0{\\pntxtb\\u183?}}\\fi-240\\li340 ");

	for(const ATCompatFoundIssue& issue : mIssues) {
		if (!issue.mExtendedDescription.empty())
			mDiagnosisView.AppendEscapedRTF(rtf, issue.mExtendedDescription.c_str());
		else
			mDiagnosisView.AppendEscapedRTF(rtf, ATUICompatGetKnownTagDisplayName(issue.mKnownTag));

		rtf += "\\par";
	}

	rtf += "}";

	if (mbCanAdjust) {
		rtf += "\\par ";
		mDiagnosisView.AppendEscapedRTF(rtf, L"Do you want to automatically adjust emulation settings for better compatibility?");
	}
	
	rtf += "}";
	
	mDiagnosisView.SetReadOnlyBackground();
	mDiagnosisView.SetTextRTF(rtf.c_str());

	SetFocusToControl(IDC_PAUSE);
	return true;
}

void ATUIDialogCompatWarning::OnDataExchange(bool write) {
	if (write) {
		if (IsButtonChecked(IDC_IGNOREALL))
			ATCompatSetAllMuted(true);
		else if (IsButtonChecked(IDC_IGNORETHISTITLE))
			ATCompatSetTitleMuted(mpTitle, true);
	} else {
		CheckButton(IDC_IGNOREALL, ATCompatIsAllMuted());
		CheckButton(IDC_IGNORETHISTITLE, ATCompatIsTitleMuted(mpTitle));
	}
}

void ATUIDialogCompatWarning::OnAutoAdjust() {
	if (!mbCanAdjust)
		return;

	OnDataExchange(true);
	End(kATUICompatAction_AutoAdjust);
}

void ATUIDialogCompatWarning::OnPause() {
	OnDataExchange(true);
	End(kATUICompatAction_Pause);
}

void ATUIDialogCompatWarning::OnIgnore() {
	OnDataExchange(true);
	End(kATUICompatAction_Ignore);
}

///////////////////////////////////////////////////////////////////////////

ATUICompatAction ATUIShowDialogCompatWarning(VDGUIHandle hParent, const ATCompatDBTitle *title, const ATCompatFoundIssue *issues, size_t numIssues) {
	ATUIDialogCompatWarning dlg(title, vdspan(issues, numIssues));

	return (ATUICompatAction)dlg.ShowDialog(hParent);
}
