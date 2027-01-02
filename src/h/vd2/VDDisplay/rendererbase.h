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

#ifndef f_VD2_VDDISPLAY_RENDERERBASE_H
#define f_VD2_VDDISPLAY_RENDERERBASE_H

#include <vd2/system/refcount.h>
#include <vd2/VDDisplay/renderer.h>

class VDPixmapPath;

class VDDisplayRendererBase {
protected:
	vdrect32f GetViewportRectFImpl(const IVDDisplayRenderer& rdr) const;

	void DrawRectFImpl(IVDDisplayRenderer& rdr, const vdfloat2& pos, const vdfloat2& size);
	void PolyLineFImpl(IVDDisplayRenderer& rdr, const vdfloat2 *points, uint32 numLines, bool antialiased);
	vdrefptr<IVDDisplayPath> CreatePathImpl(const VDPixmapPath& path);
	vdrefptr<IVDDisplayPath> CreatePathImpl(VDPixmapPath&& path);
	void DrawPathImpl(IVDDisplayRenderer& rdr, IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset, float strokeWidth);
	void FillPathImpl(IVDDisplayRenderer& rdr, IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset);
};

template<typename T, typename T_Interface>
class VDDisplayRendererBaseT : public T_Interface, public VDDisplayRendererBase {
public:
	vdrect32f GetViewportRectF() const override {
		return GetViewportRectFImpl(*this);
	}

	void DrawRectF(const vdfloat2& pos, const vdfloat2& size) override {
		DrawRectFImpl(*this, pos, size);
	}

	void PolyLineF(const vdfloat2 *points, uint32 numLines, bool antialiased) override {
		PolyLineFImpl(*this, points, numLines, antialiased);
	}

	vdrefptr<IVDDisplayPath> CreatePath(const VDPixmapPath& path) override {
		return CreatePathImpl(path);
	}

	vdrefptr<IVDDisplayPath> CreatePath(VDPixmapPath&& path) override {
		return CreatePathImpl(std::move(path));
	}

	void DrawPath(IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset, float strokeWidth) override {
		return DrawPathImpl(*this, path, orientation, offset, strokeWidth);
	}

	void FillPath(IVDDisplayPath& path, const vdfloat2x2& orientation, const vdfloat2& offset) override {
		return FillPathImpl(*this, path, orientation, offset);
	}
};

#endif
