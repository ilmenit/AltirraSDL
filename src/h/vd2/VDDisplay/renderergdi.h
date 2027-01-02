//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2026 Avery Lee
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

#ifndef f_VD2_VDDISPLAY_RENDERERGDI_H
#define f_VD2_VDDISPLAY_RENDERERGDI_H

#include <vd2/system/win32/miniwindows.h>
#include <vd2/VDDisplay/renderer.h>

class IVDDisplayFont;

class IVDDisplayRendererGDI : public IVDDisplayRenderer {
public:
	virtual ~IVDDisplayRendererGDI() = default;

	virtual bool Begin(VDZHDC hdc, sint32 w, sint32 h) = 0;
	virtual void End() = 0;

	virtual void FillTri(const vdpoint32 *pts) = 0;

	// This is a cheat to get around us not being able to support the generic
	// text rendering API properly yet with GDI.
	virtual void SetTextFont(VDZHFONT hfont) = 0;
	virtual void SetTextFont(IVDDisplayFont& gdiFont) = 0;
	virtual void SetTextColorRGB(uint32 c) = 0;
	virtual void SetTextBkTransp() = 0;
	virtual void SetTextBkColorRGB(uint32 c) = 0;

	enum class TextAlign : uint8 { Left, Center, Right };
	enum class TextVAlign : uint8 { Top, Baseline, Bottom };

	virtual void SetTextAlignment(TextAlign align = TextAlign::Left, TextVAlign valign = TextVAlign::Top) = 0;
	virtual void DrawTextSpan(sint32 x, sint32 y, const wchar_t *text, uint32 numChars) = 0;
	virtual void DrawTextSpan(sint32 x, sint32 y, VDStringSpanW text) = 0;
};

IVDDisplayRendererGDI *VDDisplayCreateRendererGDI();

#endif
