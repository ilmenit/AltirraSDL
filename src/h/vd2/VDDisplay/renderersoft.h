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

#ifndef f_VD2_VDDISPLAY_RENDERERSOFT_H
#define f_VD2_VDDISPLAY_RENDERERSOFT_H

#include <vd2/VDDisplay/textrenderer.h>
#include <vd2/VDDisplay/rendererbase.h>

class VDDisplayCachedImageSoft;

class VDDisplayRendererSoft final : public VDDisplayRendererBaseT<VDDisplayRendererSoft, IVDDisplayRenderer> {
	VDDisplayRendererSoft(const VDDisplayRendererSoft&) = delete;
	VDDisplayRendererSoft& operator=(const VDDisplayRendererSoft&) = delete;
public:
	VDDisplayRendererSoft();
	~VDDisplayRendererSoft();

	void Init();

	bool Begin(const VDPixmap& primary);

	const VDDisplayRendererCaps& GetCaps() override;
	VDDisplayTextRenderer *GetTextRenderer() override { return &mTextRenderer; }

	vdfloat2 GetViewportOffsetF() const override;
	vdfloat2 GetTargetSizeF() const override;

	void SetColorRGB(uint32 color) override;
	void Clear() override;
	void FillRect(sint32 x, sint32 y, sint32 w, sint32 h) override;
	void FillRectF(const vdfloat2& pos, const vdfloat2& size) override;
	void MultiFillRect(const vdrect32 *rects, uint32 n) override;

	void AlphaFillRect(sint32 x, sint32 y, sint32 w, sint32 h, uint32 alphaColor) override {}
	void AlphaTriStrip(const vdfloat2 *pts, uint32 numPts, uint32 alphaColor) override {}

	void FillPath(IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset) override;

	void Blt(sint32 x, sint32 y, VDDisplayImageView& imageView) override;
	void Blt(sint32 x, sint32 y, VDDisplayImageView& imageView, sint32 sx, sint32 sy, sint32 w, sint32 h) override;
	void StretchBlt(sint32 dx, sint32 dy, sint32 dw, sint32 dh, VDDisplayImageView& imageView, sint32 sx, sint32 sy, sint32 sw, sint32 sh, const VDDisplayBltOptions& opts) override;
	void MultiBlt(const VDDisplayBlt *blts, uint32 n, VDDisplayImageView& imageView, BltMode bltMode) override;

	void PolyLine(const vdpoint32 *points, uint32 numLines) override;
	void PolyLineF(const vdfloat2 *points, uint32 numLines, bool antialiased) override {}

	bool PushViewport(const vdrect32& r, sint32 x, sint32 y) override;
	void PopViewport() override;

	void AddOffset(sint32 dx, sint32 dy) override;

	IVDDisplayRenderer *BeginSubRender(const vdrect32& r, VDDisplaySubRenderCache& cache) override;
	void EndSubRender() override;

protected:
	void DrawLine(sint32 x1, sint32 y1, sint32 x2, sint32 y2);

	VDDisplayCachedImageSoft *GetCachedImage(VDDisplayImageView& imageView);

	uint32	mColor;
	uint32	mNativeColor;
	int		mBytesPerPixel;

	VDPixmap	mPrimary;
	sint32 mOffsetX;
	sint32 mOffsetY;

	void (*mpFillSpan)(void *, uint32, uint32, uint32);
	void (*mpFontBlt)(void *, ptrdiff_t, const void *, ptrdiff_t, uint32, uint32, uint32);
	void (*mpColorFontBlt)(void *, ptrdiff_t, const void *, ptrdiff_t, uint32, uint32, uint32);

	struct SubRenderEntry {
		uint32 mColor;
		uint32 mNativeColor;
	};

	typedef vdfastvector<SubRenderEntry> SubRenderStack;
	SubRenderStack mSubRenderStack;

	struct Viewport {
		VDPixmap mPrimary;
		sint32 mOffsetX;
		sint32 mOffsetY;
	};

	typedef vdfastvector<Viewport> ViewportStack;
	ViewportStack mViewportStack;

	VDDisplayTextRenderer mTextRenderer;
};

#endif
