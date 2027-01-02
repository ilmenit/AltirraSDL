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

#ifndef f_VD2_VDDISPLAY_INTERNAL_RENDERERGDI_H
#define f_VD2_VDDISPLAY_INTERNAL_RENDERERGDI_H

#include <vd2/VDDisplay/renderer.h>
#include <vd2/VDDisplay/rendererbase.h>
#include <vd2/VDDisplay/renderersoft.h>
#include <vd2/VDDisplay/renderergdi.h>

class VDDisplayCachedImageGDI;

class VDDisplayRendererGDI final : public VDDisplayRendererBaseT<VDDisplayRendererGDI, IVDDisplayRendererGDI> {
public:
	VDDisplayRendererGDI();
	~VDDisplayRendererGDI();

	void Init();
	void Shutdown();

	bool Begin(HDC hdc, sint32 w, sint32 h) override;
	void End() override;

	void FillTri(const vdpoint32 *pts) override;

	void SetTextFont(VDZHFONT hfont) override;
	void SetTextFont(IVDDisplayFont& gdiFont) override;
	void SetTextColorRGB(uint32 c) override;
	void SetTextBkTransp() override;
	void SetTextBkColorRGB(uint32 c) override;
	void SetTextAlignment(TextAlign align = TextAlign::Left, TextVAlign valign = TextVAlign::Top) override;
	void DrawTextSpan(sint32 x, sint32 y, const wchar_t *text, uint32 numChars) override;
	void DrawTextSpan(sint32 x, sint32 y, VDStringSpanW text) override;

	const VDDisplayRendererCaps& GetCaps() override;
	VDDisplayTextRenderer *GetTextRenderer() override { return NULL; }

	vdfloat2 GetViewportOffsetF() const override;
	vdfloat2 GetTargetSizeF() const override;

	void SetColorRGB(uint32 color) override;
	void Clear() override;
	void FillRect(sint32 x, sint32 y, sint32 w, sint32 h) override;
	void FillRectF(const vdfloat2& pos, const vdfloat2& size) override;
	void MultiFillRect(const vdrect32 *rects, uint32 n) override;

	void AlphaFillRect(sint32 x, sint32 y, sint32 w, sint32 h, uint32 alphaColor) override;
	void AlphaTriStrip(const vdfloat2 *pts, uint32 numPts, uint32 alphaColor) override {}

	void FillPath(IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset) override;

	void Blt(sint32 x, sint32 y, VDDisplayImageView& imageView) override;
	void Blt(sint32 x, sint32 y, VDDisplayImageView& imageView, sint32 sx, sint32 sy, sint32 w, sint32 h) override;
	void StretchBlt(sint32 dx, sint32 dy, sint32 dw, sint32 dh, VDDisplayImageView& imageView, sint32 sx, sint32 sy, sint32 sw, sint32 sh, const VDDisplayBltOptions& opts) override;
	void MultiBlt(const VDDisplayBlt *blts, uint32 n, VDDisplayImageView& imageView, BltMode bltMode) override;

	void PolyLine(const vdpoint32 *points, uint32 numLines) override;

	bool PushViewport(const vdrect32& r, sint32 x, sint32 y) override;
	void PopViewport() override;

	void AddOffset(sint32 dx, sint32 dy) override;

	IVDDisplayRenderer *BeginSubRender(const vdrect32& r, VDDisplaySubRenderCache& cache) override;
	void EndSubRender() override;

protected:
	void UpdateViewport();
	void UpdatePen();
	void UpdateBrush();

	VDDisplayCachedImageGDI *GetCachedImage(VDDisplayImageView& imageView);

	HDC		mhdc;
	HDC		mhdc1x1;
	HBITMAP	mhbm1x1;
	HGDIOBJ	mhbm1x1Old;
	int		mSavedDC;
	uint32	mColor;
	uint32	mPenColor;
	HPEN	mhPen;
	uint32	mBrushColor;
	HBRUSH	mhBrush;
	sint32	mWidth;
	sint32	mHeight;
	sint32	mOffsetX;
	sint32	mOffsetY;
	vdrect32	mClipRect;

	static constexpr uint32 kInvalidTextColor = 0x01000000;
	uint32	mLastTextColor = kInvalidTextColor;
	uint32	mLastTextBkColor = kInvalidTextColor;

	VDDisplaySubRenderCache *mpCurrentSubRender;
	sint32	mSubRenderX;
	sint32	mSubRenderY;

	vdlist<VDDisplayCachedImageGDI> mCachedImages;

	struct Viewport {
		vdrect32 mClipRect;
		sint32 mOffsetX;
		sint32 mOffsetY;
	};

	vdfastvector<Viewport> mViewportStack;

	VDDisplayRendererSoft mFallback;
};

#endif
