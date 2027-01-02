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

#include <stdafx.h>
#include <vd2/Kasumi/region.h>
#include <vd2/VDDisplay/rendererbase.h>

class VDDisplayPath final : public vdrefcounted<IVDDisplayPath> {
public:
	template<typename... T_Args>
	VDDisplayPath(T_Args&&... args) : mPath(std::forward<T_Args>(args)...) {}

	const VDPixmapPath& GetPathData() const override {
		return mPath;
	}

	VDPixmapPath mPath;
};

////////////////////////////////////////////////////////////////////////////////

vdrect32f VDDisplayRendererBase::GetViewportRectFImpl(const IVDDisplayRenderer& rdr) const {
	const auto& sz = rdr.GetTargetSizeF();

	return vdrect32f(0.0f, 0.0f, sz.x, sz.y);
}

void VDDisplayRendererBase::DrawRectFImpl(IVDDisplayRenderer& rdr, const vdfloat2& pos, const vdfloat2& size) {
	vdfloat2 pos2 = pos + size;

	const vdfloat2 pts[] {
		pos,
		vdfloat2 { pos.x, pos2.y },
		pos2,
		vdfloat2 { pos2.x, pos.y },
		pos
	};

	rdr.PolyLineF(pts, 4, false);
}

void VDDisplayRendererBase::PolyLineFImpl(IVDDisplayRenderer& rdr, const vdfloat2 *points, uint32 numLines, bool antialiased) {
	if (!numLines)
		return;

	vdfastvector<vdpoint32> ipoints(numLines + 1);
	for(size_t i = 0; i <= numLines; ++i) {
		ipoints[i] = vdpoint32(
			VDFloorToInt32(points[i].x),
			VDFloorToInt32(points[i].y)
		);
	}

	rdr.PolyLine(ipoints.data(), numLines);
}

vdrefptr<IVDDisplayPath> VDDisplayRendererBase::CreatePathImpl(const VDPixmapPath& path) {
	return vdrefptr<IVDDisplayPath>(new VDDisplayPath(path));
}

vdrefptr<IVDDisplayPath> VDDisplayRendererBase::CreatePathImpl(VDPixmapPath&& path) {
	return vdrefptr<IVDDisplayPath>(new VDDisplayPath(std::move(path)));
}

void VDDisplayRendererBase::DrawPathImpl(IVDDisplayRenderer& rdr, IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset, float strokeWidth) {
	const VDPixmapPath& pathData = path.GetPathData();

	if (!pathData.IntersectsRect(rdr.GetViewportRectF(), orientation, offset + rdr.GetViewportOffsetF(), strokeWidth * 0.5f))
		return;

	VDDisplayPath strokePath;
	strokePath.mPath.WidenFrom(pathData, strokeWidth);

	rdr.FillPath(strokePath, orientation, offset);
}

void VDDisplayRendererBase::FillPathImpl(IVDDisplayRenderer& rdr, IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset) {
	VDDisplayPath& pathImpl = static_cast<VDDisplayPath&>(path);

	VDPixmapRegion region;

	{
		VDPixmapPathRasterizer rasterizer;

		rasterizer.Path(pathImpl.mPath, orientation, offset);
		rasterizer.ScanConvert(region);
	}

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	const uint32 *pSpan = region.mSpans.data();
	const uint32 *pEnd  = pSpan + n;

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		sint32 y = (sint32)(span0 >> 16) - 0x8000;
		sint32 x1 = (sint32)((span0 & 0xFFFF) - 0x8000);
		sint32 x2 = (sint32)((span1 & 0xFFFF) - 0x8000);

		if (x2 > x1)
			rdr.FillRect(x1, y, x2 - x1, 1);
	}
}
