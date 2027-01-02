//	VirtualDub - Video processing and capture application
//	Graphics support library
//	Copyright (C) 1998-2009 Avery Lee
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
#include <float.h>
#include <vd2/Kasumi/pixmap.h>
#include <vd2/Kasumi/pixmaputils.h>
#include <vd2/Kasumi/region.h>
#include <vd2/system/binary.h>
#include <vd2/system/cpuaccel.h>
#include <vd2/system/math.h>
#include <vd2/system/vdstl.h>

#ifdef VD_COMPILER_MSVC
#pragma runtime_checks("", off)
#pragma optimize("gt", on)
#endif

void VDPixmapRegion::swap(VDPixmapRegion& x) {
	mSpans.swap(x.mSpans);
	std::swap(mBounds, x.mBounds);
}

////////////////////////////////////////////////////////////////////////////////

VDPixmapPath::VDPixmapPath() = default;
VDPixmapPath::VDPixmapPath(const VDPixmapPath&) = default;
vdnothrow VDPixmapPath::VDPixmapPath(VDPixmapPath&&) noexcept = default;
VDPixmapPath::~VDPixmapPath() = default;

VDPixmapPath& VDPixmapPath::operator=(const VDPixmapPath&) = default;
vdnothrow VDPixmapPath& VDPixmapPath::operator=(VDPixmapPath&&) noexcept = default;

void VDPixmapPath::WidenFrom(const VDPixmapPath& src, float strokeWidth) {
	Clear();

	const float halfStrokeWidth = strokeWidth * 0.5f;
	const size_t numCmds = src.mCommands.size();
	size_t contourEndPt = 0;
	size_t contourEndCmd = 0;

	vdfastvector<vdfloat2> normals;

	while(contourEndCmd < numCmds) {
		size_t contourStartPt = contourEndPt;
		size_t contourStartCmd = contourEndCmd;
		bool contourClosed = false;

		while(contourEndCmd < numCmds) {
			const Command cmd = src.mCommands[contourEndCmd];

			++contourEndCmd;

			if (cmd == Command::EndClosed) {
				contourClosed = true;
				break;
			}

			if (cmd == Command::EndOpen) {
				break;
			}

			switch(cmd) {
				case Command::Begin:
				case Command::Line:
					++contourEndPt;
					break;

				case Command::QuadraticBezier:
					contourEndPt += 2;
					break;

				case Command::CubicBezier:
					contourEndPt += 3;
					break;

				default:
					break;
			}
		}

		// skip this contour if it's empty
		if (contourEndPt <= contourStartPt)
			continue;

		// compute raw normals
		const size_t numContourPoints = contourEndPt - contourStartPt;
		normals.clear();
		normals.resize(numContourPoints + 1, vdfloat2 { 0.0f, 0.0f });

		vdfloat2 ptPrev = src.mPoints[contourEndPt - 1];
		vdfloat2 lastNormal;
		bool validContour = false;

		for(size_t i = 0; i < numContourPoints; ++i) {
			const vdfloat2& ptNext = src.mPoints[contourStartPt + i];
			vdfloat2 ptVec = ptNext - ptPrev;
			const float lensq = ptVec.lensq();

			if (lensq >= 1e-10f) {
				vdfloat2 tmp = nsVDMath::normalize(ptVec);

				lastNormal = vdfloat2 { -tmp.y, tmp.x };
				normals[i] = lastNormal;

				validContour = true;
			}

			ptPrev = ptNext;
		}

		if (!validContour) {
			// all points in the contour are on top of each other -- just drop
			// a point
			Begin(ptPrev - vdfloat2 { halfStrokeWidth * 0.5f, halfStrokeWidth * 0.5f });
			RectangleTo(ptPrev + vdfloat2 { halfStrokeWidth * 0.5f, halfStrokeWidth * 0.5f }, true);
			continue;
		}

		// fill in any missing normals
		for(vdfloat2& normal : vdspan(normals).first(numContourPoints)) {
			if (normal == vdfloat2 {0.0f, 0.0f})
				normal = lastNormal;
			else
				lastNormal = normal;
		}

		// wrap ending normal
		if (contourClosed)
			normals.back() = normals.front();
		else
			normals.back() = normals.end()[-2];

		// contour 1
		const auto midNormal = [](const vdfloat2& v1, const vdfloat2& v2) {
			vdfloat2 vsum = v1 + v2;

			return vsum.lensq() > 1e-10f ? nsVDMath::normalize(vsum) : vdfloat2{ 0.0f, 0.0f };
		};

		{
			const vdfloat2 *pt0 = src.mPoints.data() + contourStartPt;
			const vdfloat2 *nor0 = normals.data();
			const vdfloat2 *pt = pt0;
			const vdfloat2 *nor = nor0;

			for(size_t i = contourStartCmd; i < contourEndCmd; ++i) {
				Command cmd = src.mCommands[i];
				size_t numPoints = 0;

				switch(cmd) {
					case Command::Begin:
						mPoints.push_back(pt[0] + nor[1] * halfStrokeWidth);
						++pt;
						++nor;
						break;

					case Command::EndOpen:
						cmd = Command::EndClosed;
						break;

					case Command::EndClosed:
						pt = pt0;
						nor = nor0;
						numPoints = 1;
						cmd = Command::Line;
						break;

					case Command::Line:
						numPoints = 1;
						break;

					case Command::QuadraticBezier:
						numPoints = 2;
						break;

					case Command::CubicBezier:
						numPoints = 3;
						break;
				}

				if (cmd != Command::EndClosed)
					mCommands.push_back(cmd);

				if (numPoints) {
					for(size_t i = 1; i < numPoints; ++i) {
						mPoints.push_back(pt[0] + midNormal(nor[0], nor[1]) * halfStrokeWidth);
						++pt;
						++nor;
					}

					mPoints.push_back(pt[0] + nor[0] * halfStrokeWidth);
					mPoints.push_back(pt[0] + midNormal(nor[0], nor[1]) * halfStrokeWidth);
					mPoints.push_back(pt[0] + nor[1] * halfStrokeWidth);
					++pt;
					++nor;

					mCommands.push_back(Command::Line);
					mCommands.push_back(Command::Line);
				}
			}

			mCommands.push_back(Command::EndClosed);
		}

		{
			const vdfloat2 *pt0 = src.mPoints.data() + contourEndPt;
			const vdfloat2 *nor0 = normals.data() + numContourPoints + 1;
			const vdfloat2 *pt = pt0;
			const vdfloat2 *nor = nor0;

			for(size_t i = contourEndCmd; i > contourStartCmd; --i) {
				Command cmd = src.mCommands[i-1];
				size_t numPoints = 0;

				switch(cmd) {
					case Command::EndOpen:
					case Command::EndClosed:
						mPoints.push_back(pt[-1] - nor[-2] * halfStrokeWidth);
						mCommands.push_back(Command::Begin);
						--pt;
						--nor;
						continue;

					case Command::Begin:
						if (contourClosed) {
							pt = pt0;
							nor = nor0;
							numPoints = 1;
							cmd = Command::Line;
						}
						break;

					case Command::Line:
						numPoints = 1;
						break;

					case Command::QuadraticBezier:
						numPoints = 2;
						break;

					case Command::CubicBezier:
						numPoints = 3;
						break;
				}

				if (cmd != Command::Begin)
					mCommands.push_back(cmd);

				if (numPoints) {
					for(size_t j = 1; j < numPoints; ++j) {
						mPoints.push_back(pt[-1] - midNormal(nor[-1], nor[-2]) * halfStrokeWidth);
						--pt;
						--nor;
					}

					mPoints.push_back(pt[-1] - nor[-1] * halfStrokeWidth);
					mPoints.push_back(pt[-1] - midNormal(nor[-1], nor[-2]) * halfStrokeWidth);
					mPoints.push_back(pt[-1] - nor[-2] * halfStrokeWidth);
					--pt;
					--nor;

					mCommands.push_back(Command::Line);
					mCommands.push_back(Command::Line);
				}
			}

			mCommands.push_back(Command::EndClosed);
		}
	}

	Finalize();
}

void VDPixmapPath::Clear() {
	mPoints.clear();
	mCommands.clear();
}

void VDPixmapPath::Begin(const vdfloat2& pt) {
	mPoints.push_back(pt);
	mCommands.push_back(Command::Begin);
}

void VDPixmapPath::EndOpen() {
	mCommands.push_back(Command::EndOpen);
}

void VDPixmapPath::EndClosed() {
	mCommands.push_back(Command::EndClosed);
}

void VDPixmapPath::QuadTo(const vdfloat2& pt1, const vdfloat2& pt2) {
	VDASSERT(!mPoints.empty());

	mCommands.push_back(Command::QuadraticBezier);

	const vdfloat2 pts[] {
		pt1,
		pt2
	};

	mPoints.insert(mPoints.end(), pts, pts + 2);
}

void VDPixmapPath::CubicTo(const vdfloat2& pt1, const vdfloat2& pt2, const vdfloat2& pt3) {
	VDASSERT(!mPoints.empty());

	mCommands.push_back(Command::CubicBezier);

	const vdfloat2 pts[] {
		pt1,
		pt2,
		pt3
	};

	mPoints.insert(mPoints.end(), pts, pts + 3);
}

void VDPixmapPath::LineTo(const vdfloat2& pt) {
	VDASSERT(!mPoints.empty());

	mCommands.push_back(Command::Line);
	mPoints.push_back(pt);
}

void VDPixmapPath::RectangleTo(const vdfloat2& pt2, bool cw) {
	VDASSERT(!mPoints.empty());

	const vdfloat2& pt1 = mPoints.back();

	vdfloat2 newPts[4];

	if (cw) {
		newPts[0] = vdfloat2 { pt2.x, pt1.y };
		newPts[2] = vdfloat2 { pt1.x, pt2.y };
	} else {
		newPts[0] = vdfloat2 { pt1.x, pt2.y };
		newPts[2] = vdfloat2 { pt2.x, pt1.y };
	}

	newPts[1] = pt2;
	newPts[3] = pt1;

	mPoints.insert(mPoints.end(), newPts, newPts + 4);

	Command cmds[] {
		Command::Line,
		Command::Line,
		Command::Line,
		Command::Line
	};

	mCommands.insert(mCommands.end(), cmds, cmds + 4);
}

void VDPixmapPath::ArcTo(const vdfloat2& endPt, const vdfloat2& radii, float rotation, bool ccw, bool longArc) {
	using namespace nsVDMath;

	// Retrieve the start point.
	vdfloat2 startPt = mPoints.back();

	// Compute basis vectors for the ellipse, distorted to a circle.
	const float ellipseAngle = rotation * (nsVDMath::kfTwoPi / 180.0f);
	const float cs = cosf(ellipseAngle);
	const float sn = sinf(ellipseAngle);
	vdfloat2 circleX = vdfloat2 {  cs, sn };
	vdfloat2 circleY = vdfloat2 { -sn, cs };

	// Transform the start/end points back into circle space.
	const float rx = radii.x;
	const float ry = radii.y;
	const vdfloat2 norStartPt {
		dot(startPt, circleX) / rx,
		dot(startPt, circleY) / ry
	};

	const vdfloat2 norEndPt {
		dot(endPt, circleX) / rx,
		dot(endPt, circleY) / ry
	};

	// Compute the chord and chord length between the two points.
	const vdfloat2 norChord = norEndPt - norStartPt;
	const float chordLenSq = dot(norChord, norChord);

	// If the arc is degenerate due to a near zero chord length, just use a line.
	if (chordLenSq < 1e-7f) {
		LineTo(endPt);
		return;
	}

	// Compute the normal length by right angle triangle, with half the chord length on one
	// side and the normal leg on the other. The half chord length may exceed 1
	// either due to user error or numerical accuracy -- clamp the normal length to 0 in
	// that case.
	const float normalLenSq = std::max<float>(0.0f, 1.0f - chordLenSq*0.25f);

	// Determine which direction the normal vector should use. If the direction is ccw, then chord
	// should be rotated left to produce the normal vector, and for cw, right.
	const vdfloat2 normal = vdfloat2 { -norChord.y, norChord.x } * sqrtf(normalLenSq / chordLenSq);
	const vdfloat2 norMidChord = (norStartPt + norEndPt) * 0.5f;
	const vdfloat2 norCenter = ccw ? norMidChord - normal : norMidChord + normal;

	// At this point we have the circle center and the start/end points on the circle in
	// normalized space. Compute the rotation basis from the start to end points as a sin/cos
	// vector, by computing a basis from the relative normalized start point.
	const vdfloat2 norRelStartPt = norStartPt - norCenter;
	const vdfloat2 norRelEndPt = norEndPt - norCenter;

	const vdfloat2 arcRotation { dot(norRelStartPt,  norRelEndPt), dot(vdfloat2 { -norRelStartPt.y, norRelStartPt.x }, norRelEndPt) };

	// Subdivide the arc rotation vector.
	//
	// At a minimum, we need to divide the arc in two to have two reasonably accurate cubic
	// curves. If the arc is longer than 180 degrees, then we should use four curves.
	float arcAngle = atan2f(arcRotation.y, arcRotation.x);
	if (arcAngle < 0)
		arcAngle += nsVDMath::kfTwoPi;

	if (ccw)
		arcAngle -= nsVDMath::kfTwoPi;

	const bool use4 = fabs(arcAngle) > nsVDMath::kfPi * 0.5f;
	const int numCurves = use4 ? 4 : 2;
	const float angleStep = use4 ? arcAngle / 4.0f : arcAngle / 2.0f;

	const vdfloat2 rotationStep { cosf(angleStep), sinf(angleStep) };
	vdfloat2 norRelCurPt = norRelStartPt - norCenter;

	// Add the curves.
	vdfloat2 ellipseX = circleX * rx;
	vdfloat2 ellipseY = circleY * ry;
	vdfloat2 center = norCenter.x * ellipseX + norCenter.y * ellipseY;
	vdfloat2 p1 = norRelStartPt;

	for(int curveIndex = 0; curveIndex < numCurves; ++curveIndex) {
		vdfloat2 p4 = rotationStep * p1.x + vdfloat2 { -rotationStep.y, rotationStep.x } * p1.y;

		// Convert the arc to a cubic curve using the formulas from:
		//
		// A.Riskus, G.Litukus. An Improved Algorithm for the Approximation of a Cubic Bezier Curve
		// and its Application for Approximating Quadratic Bezier Curve. Information Technology and
		// Control, 2013, T. 42, Nr. 4.
		//
		// Includes numerical accuracy improvement by Don Hatch from:
		// https://stackoverflow.com/questions/734076/how-to-best-approximate-a-geometrical-arc-with-a-bezier-curve
		//
		// The primary part of this algorithm is computing the relative length of the tangents,
		// called k2 in the algorithm. Hatch's accuracy improvement is not explained, but it avoids
		// 0/0 by applying Lagrange's Identity:
		//		cross(a,b)^2 = dot(a,a)*dot(b,b) - dot(a,b)^2
		//
		// Both a and b are unit length in our case, reducing this to:
		//		cross(a,b)^2 = 1 - dot(a,b)^2
		//
		// Given q2 = 1 + dot(a,b) and k2 = (4/3) * (sqrt(2*q2)-q2) / cross(a,b):
		//	k2 = (4/3) * [(sqrt(2*q2) - q2) * (sqrt(2*q2) + q2)] / [cross(a,b) * (sqrt(2*q2) + q2)]
		//	   = (4/3) * [(2*q2) - q2^2] / [cross(a,b) * (sqrt(2*q2) + q2)]
		//	   = (4/3) * [1 - dot(a,b)^2] / [cross(a,b) * (sqrt(2*q2) + q2)]
		//	   = (4/3) * cross(a,b)^2 / [cross(a,b) * (sqrt(2*q2) + q2)]
		//	   = (4/3) * cross(a,b) / (sqrt(2*q2) + q2)
		//
		// We always subdivide such that no curve segment exceeds 90 degrees, so q2 >= 1 and
		// divisor >= sqrt(2)+1.
		//
		// For an exact 90deg arc, this produces the classic value of 4/3*(sqrt(2)-1). This is not
		// the best value as it is slightly worse than minimax, but it's good enough.

		float q2 = 1.0f + dot(p1, p4);
		float k2 = (4.0f/3.0f) * (p1.x*p4.y - p1.y*p4.x) / (sqrtf(2.0f * q2) + q2);

		vdfloat2 p2 = p1 + vdfloat2 { -p1.y, p1.x } * k2;
		vdfloat2 p3 = p4 - vdfloat2 { -p4.y, p4.x } * k2;

		CubicTo(
			p2.x * ellipseX + p2.y * ellipseY + center,
			p3.x * ellipseX + p3.y * ellipseY + center,
			p4.x * ellipseX + p4.y * ellipseY + center
		);

		p1 = p4;
	}
}

void VDPixmapPath::Circle(float r, bool cw) {
	vdfloat2 pts[13];

	GetCirclePoints(mPoints.back(), r, cw, pts);

	mPoints.insert(mPoints.end(), pts, pts + 13);

	Command cmds[] {
		Command::CubicBezier,
		Command::CubicBezier,
		Command::CubicBezier,
		Command::CubicBezier
	};

	mCommands.insert(mCommands.end(), cmds, cmds + 4);
}

void VDPixmapPath::Finalize() {
	if (mPoints.empty()) {
		mBounds.set(0.0f, 0.0f, 0.0f, 0.0f);
		return;
	}

	float x1f = FLT_MAX;
	float y1f = FLT_MAX;
	float x2f = -FLT_MAX;
	float y2f = -FLT_MAX;

	for(const vdfloat2& pt : mPoints) {
		x1f = std::min<float>(x1f, pt.x);
		y1f = std::min<float>(y1f, pt.y);
		x2f = std::max<float>(x2f, pt.x);
		y2f = std::max<float>(y2f, pt.y);
	}

	mBounds.set(x1f, y1f, x2f, y2f);
}

const vdrect32f& VDPixmapPath::GetBounds() const {
	return mBounds;
}

bool VDPixmapPath::IntersectsRect(const vdrect32f& r, const vdfloat2x2& orientation, const vdfloat2& offset, float strokeHalfWidth) const {
	if (mBounds.empty())
		return false;

	const vdfloat2 pts[4] {
		vdfloat2 { mBounds.left, mBounds.top },
		vdfloat2 { mBounds.right, mBounds.top },
		vdfloat2 { mBounds.left, mBounds.bottom },
		vdfloat2 { mBounds.right, mBounds.bottom },
	};

	float x1 = FLT_MAX;
	float y1 = FLT_MAX;
	float x2 = -FLT_MAX;
	float y2 = -FLT_MAX;

	for(const vdfloat2& pt : pts) {
		vdfloat2 pt2 = pt * orientation + offset;

		x1 = std::min<float>(x1, pt2.x);
		y1 = std::min<float>(y1, pt2.y);
		x2 = std::max<float>(x2, pt2.x);
		y2 = std::max<float>(y2, pt2.y);
	}

	x1 -= strokeHalfWidth;
	y1 -= strokeHalfWidth;
	x2 += strokeHalfWidth;
	y2 += strokeHalfWidth;

	return x1 < r.right
		&& r.left < x2
		&& y1 < r.bottom
		&& r.top < y2;
}

void VDPixmapPath::GetCirclePoints(const vdfloat2& center, float r, bool cw, vdfloat2 pts[12]) {
	// Minimax 4-point spline control point ratio, per Lancaster's "Approximating
	// a Circle or an Ellipse Using Four Bezier Cubic Splines". This is slightly
	// better than the standard 4/3*(sqrt(2)-1) value.
	const float r2 = r * 0.551784f;

	const float cx = center.x;
	const float cy = center.y;

	pts[ 0] = vdfloat2{ cx + r, cy };
	pts[ 1] = vdfloat2{ cx + r, cy - r2 };
	pts[ 2] = vdfloat2{ cx + r2, cy - r };
	pts[ 3] = vdfloat2{ cx, cy - r };
	pts[ 4] = vdfloat2{ cx - r2, cy - r };
	pts[ 5] = vdfloat2{ cx - r, cy - r2 };
	pts[ 6] = vdfloat2{ cx - r, cy };
	pts[ 7] = vdfloat2{ cx - r, cy + r2 };
	pts[ 8] = vdfloat2{ cx - r2, cy + r };
	pts[ 9] = vdfloat2{ cx, cy + r };
	pts[10] = vdfloat2{ cx + r2, cy + r };
	pts[11] = vdfloat2{ cx + r, cy + r2 };
	pts[12] = vdfloat2{ cx + r, cy };

	if (cw)
		std::reverse(pts, pts + 13);
}

////////////////////////////////////////////////////////////////////////////////

VDPixmapPathRasterizer::VDPixmapPathRasterizer()
	: mpEdgeBlocks(NULL)
	, mpFreeEdgeBlocks(NULL)
	, mEdgeBlockIdx(kEdgeBlockMax)
	, mpScanBuffer(NULL)
{
	ClearScanBuffer();
}

VDPixmapPathRasterizer::~VDPixmapPathRasterizer() {
	Clear();
	FreeEdgeLists();
}

void VDPixmapPathRasterizer::Clear() {
	ClearEdgeList();
	ClearScanBuffer();
}

void VDPixmapPathRasterizer::QuadraticBezierX(const vdint2 *pts) {
	int x0 = pts[0].x;
	int x1 = pts[1].x;
	int x2 = pts[2].x;
	int y0 = pts[0].y;
	int y1 = pts[1].y;
	int y2 = pts[2].y;

	// P = (1-t)^2*P0 + 2t(1-t)*P1 + t^2*P2
	// P = (1-2t+t^2)P0 + 2(t-t^2)P1 + t^2*P2
	// P = (P0-2P1+P2)t^2 + 2(P1-P0)t + P0

	int cx2 =    x0-2*x1+x2;
	int cx1 = -2*x0+2*x1;
	int cx0 =    x0;

	int cy2 =    y0-2*y1+y2;
	int cy1 = -2*y0+2*y1;
	int cy0 =    y0;

	// This equation is from Graphics Gems I.
	//
	// The idea is that since we're approximating a cubic curve with lines,
	// any error we incur is due to the curvature of the line, which we can
	// estimate by calculating the maximum acceleration of the curve.  For
	// a cubic, the acceleration (second derivative) is a line, meaning that
	// the absolute maximum acceleration must occur at either the beginning
	// (|c2|) or the end (|c2+c3|).  Our bounds here are a little more
	// conservative than that, but that's okay.
	//
	// If the acceleration of the parametric formula is zero (c2 = c3 = 0),
	// that component of the curve is linear and does not incur any error.
	// If a=0 for both X and Y, the curve is a line segment and we can
	// use a step size of 1.

	int maxaccel1 = abs(cy2);
	int maxaccel2 = abs(cx2);

	int maxaccel = maxaccel1 > maxaccel2 ? maxaccel1 : maxaccel2;
	int h = 1;

	while(maxaccel > 8 && h < 1024) {
		maxaccel >>= 2;
		h += h;
	}

	int lastx = x0;
	int lasty = y0;

	// compute forward differences
	sint64 h1 = (sint64)(0x40000000 / h) << 2;
	sint64 h2 = h1/h;

	sint64 ax0 = (sint64)cx0 << 32;
	sint64 ax1 =   h1*(sint64)cx1 +   h2*(sint64)cx2;
	sint64 ax2 = 2*h2*(sint64)cx2;

	sint64 ay0 = (sint64)cy0 << 32;
	sint64 ay1 =   h1*(sint64)cy1 +   h2*(sint64)cy2;
	sint64 ay2 = 2*h2*(sint64)cy2;

	// round, not truncate
	ax0 += 0x80000000;
	ay0 += 0x80000000;

	do {
		ax0 += ax1;
		ax1 += ax2;
		ay0 += ay1;
		ay1 += ay2;

		int xi = (int)((uint64)ax0 >> 32);
		int yi = (int)((uint64)ay0 >> 32);

		FastLineX(lastx, lasty, xi, yi);
		lastx = xi;
		lasty = yi;
	} while(--h);
}

void VDPixmapPathRasterizer::QuadraticBezierF(const vdfloat2 pts[3]) {
	vdint2 xpts[3] {
		XToF(pts[0]),
		XToF(pts[1]),
		XToF(pts[2])
	};

	QuadraticBezierX(xpts);
}

void VDPixmapPathRasterizer::CubicBezierX(const vdint2 *pts) {
	int x0 = pts[0].x;
	int x1 = pts[1].x;
	int x2 = pts[2].x;
	int x3 = pts[3].x;
	int y0 = pts[0].y;
	int y1 = pts[1].y;
	int y2 = pts[2].y;
	int y3 = pts[3].y;

	int cx3 = -  x0+3*x1-3*x2+x3;
	int cx2 =  3*x0-6*x1+3*x2;
	int cx1 = -3*x0+3*x1;
	int cx0 =    x0;

	int cy3 = -  y0+3*y1-3*y2+y3;
	int cy2 =  3*y0-6*y1+3*y2;
	int cy1 = -3*y0+3*y1;
	int cy0 =    y0;

	// This equation is from Graphics Gems I.
	//
	// The idea is that since we're approximating a cubic curve with lines,
	// any error we incur is due to the curvature of the line, which we can
	// estimate by calculating the maximum acceleration of the curve.  For
	// a cubic, the acceleration (second derivative) is a line, meaning that
	// the absolute maximum acceleration must occur at either the beginning
	// (|c2|) or the end (|c2+c3|).  Our bounds here are a little more
	// conservative than that, but that's okay.
	//
	// If the acceleration of the parametric formula is zero (c2 = c3 = 0),
	// that component of the curve is linear and does not incur any error.
	// If a=0 for both X and Y, the curve is a line segment and we can
	// use a step size of 1.

	int maxaccel1 = abs(2*cy2) + abs(6*cy3);
	int maxaccel2 = abs(2*cx2) + abs(6*cx3);

	int maxaccel = maxaccel1 > maxaccel2 ? maxaccel1 : maxaccel2;
	int h = 1;

	while(maxaccel > 8 && h < 1024) {
		maxaccel >>= 2;
		h += h;
	}

	int lastx = x0;
	int lasty = y0;

	// compute forward differences
	sint64 h1 = (sint64)(0x40000000 / h) << 2;
	sint64 h2 = h1/h;
	sint64 h3 = h2/h;

	sint64 ax0 = (sint64)cx0 << 32;
	sint64 ax1 =   h1*(sint64)cx1 +   h2*(sint64)cx2 + h3*(sint64)cx3;
	sint64 ax2 = 2*h2*(sint64)cx2 + 6*h3*(sint64)cx3;
	sint64 ax3 = 6*h3*(sint64)cx3;

	sint64 ay0 = (sint64)cy0 << 32;
	sint64 ay1 =   h1*(sint64)cy1 +   h2*(sint64)cy2 + h3*(sint64)cy3;
	sint64 ay2 = 2*h2*(sint64)cy2 + 6*h3*(sint64)cy3;
	sint64 ay3 = 6*h3*(sint64)cy3;

	// round, not truncate
	ax0 += 0x80000000;
	ay0 += 0x80000000;

	do {
		ax0 += ax1;
		ax1 += ax2;
		ax2 += ax3;
		ay0 += ay1;
		ay1 += ay2;
		ay2 += ay3;

		int xi = (int)((uint64)ax0 >> 32);
		int yi = (int)((uint64)ay0 >> 32);

		FastLineX(lastx, lasty, xi, yi);
		lastx = xi;
		lasty = yi;
	} while(--h);
}

void VDPixmapPathRasterizer::CubicBezierF(const vdfloat2 pts[4]) {
	vdint2 ptx[4] {
		vdint2{VDRoundToInt(pts[0].x * 8.0f), VDRoundToInt(pts[0].y * 8.0f)},
		vdint2{VDRoundToInt(pts[1].x * 8.0f), VDRoundToInt(pts[1].y * 8.0f)},
		vdint2{VDRoundToInt(pts[2].x * 8.0f), VDRoundToInt(pts[2].y * 8.0f)},
		vdint2{VDRoundToInt(pts[3].x * 8.0f), VDRoundToInt(pts[3].y * 8.0f)},
	};

	CubicBezierX(ptx);
}

void VDPixmapPathRasterizer::LineX(const vdint2& pt1, const vdint2& pt2) {
	FastLineX(pt1.x, pt1.y, pt2.x, pt2.y);
}

void VDPixmapPathRasterizer::LineF(const vdfloat2& pt1, const vdfloat2& pt2) {
	FastLineX(
		VDRoundToInt(pt1.x * 8.0f),
		VDRoundToInt(pt1.y * 8.0f),
		VDRoundToInt(pt2.x * 8.0f),
		VDRoundToInt(pt2.y * 8.0f)
	);
}

void VDPixmapPathRasterizer::FastLineX(int x0, int y0, int x1, int y1) {
	int flag = 1;

	if (y1 == y0)
		return;

	if (y1 < y0) {
		int t;

		t=x0; x0=x1; x1=t;
		t=y0; y0=y1; y1=t;
		flag = 0;
	}

	int dy = y1-y0;
	int xacc = x0<<13;

	// prestep y0 down
	int iy0 = (y0+3) >> 3;
	int iy1 = (y1+3) >> 3;

	if (iy0 < iy1) {
		int invslope = (x1-x0)*65536/dy;

		int prestep = (4-y0) & 7;
		xacc += (invslope * prestep)>>3;

		if (iy0 < mScanYMin || iy1 > mScanYMax) {
			ReallocateScanBuffer(iy0, iy1);
			VDASSERT(iy0 >= mScanYMin && iy1 <= mScanYMax);
		}
		
		VDASSERT(iy0 >= mScanYMin && iy1 <= mScanYMax);

		const auto ymin = mScanYMin;
		while(iy0 < iy1) {
			int ix = (xacc+32767)>>16;

			if (mEdgeBlockIdx >= kEdgeBlockMax) {
				if (mpFreeEdgeBlocks) {
					EdgeBlock *newBlock = mpFreeEdgeBlocks;
					mpFreeEdgeBlocks = mpFreeEdgeBlocks->next;
					newBlock->next = mpEdgeBlocks;
					mpEdgeBlocks = newBlock;
				} else {
					mpEdgeBlocks = new EdgeBlock(mpEdgeBlocks);
				}

				mEdgeBlockIdx = 0;
			}
			
			Edge& e = mpEdgeBlocks->edges[mEdgeBlockIdx];
			Scan& s = mpScanBuffer[iy0 - ymin];
			++mEdgeBlockIdx;

			e.posandflag = ix*2+flag;
			e.next = s.chain;
			s.chain = &e;
			++s.count;

			++iy0;
			xacc += invslope;
		}
	}
}

void VDPixmapPathRasterizer::RectangleX(const vdint2& p1, const vdint2& p2, bool cw) {
	if (cw) {
		FastLineX(p1.x, p1.y, p2.x, p1.y);
		FastLineX(p2.x, p1.y, p2.x, p2.y);
		FastLineX(p2.x, p2.y, p1.x, p2.y);
		FastLineX(p1.x, p2.y, p1.x, p1.y);
	} else {
		FastLineX(p1.x, p1.y, p1.x, p2.y);
		FastLineX(p1.x, p2.y, p2.x, p2.y);
		FastLineX(p2.x, p2.y, p2.x, p1.y);
		FastLineX(p2.x, p1.y, p1.x, p1.y);
	}
}

void VDPixmapPathRasterizer::RectangleF(const vdfloat2& p1, const vdfloat2& p2, bool cw) {
	const int x1 = VDRoundToInt(p1.x * 8.0f);
	const int y1 = VDRoundToInt(p1.y * 8.0f);
	const int x2 = VDRoundToInt(p2.x * 8.0f);
	const int y2 = VDRoundToInt(p2.y * 8.0f);

	if (cw) {
		FastLineX(x1, y1, x2, y1);
		FastLineX(x2, y1, x2, y2);
		FastLineX(x2, y2, x1, y2);
		FastLineX(x1, y2, x1, y1);
	} else {
		FastLineX(x1, y1, x1, y2);
		FastLineX(x1, y2, x2, y2);
		FastLineX(x2, y2, x2, y1);
		FastLineX(x2, y1, x1, y1);
	}
}

void VDPixmapPathRasterizer::CircleF(const vdfloat2& center, float r, bool cw) {
	vdfloat2 pts[13];

	VDPixmapPath::GetCirclePoints(center, r, cw, pts);

	CubicBezierF(pts + 0);
	CubicBezierF(pts + 3);
	CubicBezierF(pts + 6);
	CubicBezierF(pts + 9);
}

void VDPixmapPathRasterizer::StrokeF(const vdfloat2 *pts, size_t n, float thickness) {
	using namespace nsVDMath;

	if (!n)
		return;

	vdfastvector<vdfloat2> filteredPts;
	filteredPts.reserve(n);

	if (n > 1) {
		vdfloat2 lastPt = pts[n-1];
		for(vdfloat2 pt : vdspan<const vdfloat2>(pts, n)) {
			if ((pt - lastPt).lensq() > 1e-5f)
				filteredPts.push_back(pt);

			lastPt = pt;
		}
	} else
		filteredPts.push_back(*pts);

	if (filteredPts.size() == 1) {
		RectangleF(filteredPts.front() - vdfloat2{thickness, thickness}, filteredPts.front() + vdfloat2{thickness, thickness}, false);
		return;
	}

	const float halfThick = thickness * 0.5f;
	vdfloat2 pt0 = filteredPts[0];
	vdfloat2 pt1 = filteredPts[1];
	vdfloat2 n01 = rot(normalize(pt1 - pt0));

	vdfloat2 h0 = pt0 - n01 * halfThick;
	vdfloat2 l0 = pt0 + n01 * halfThick;

	LineF(l0, h0);

	for(vdfloat2 pt2 : vdspan<vdfloat2>(filteredPts.begin()+2, filteredPts.end())) {
		vdfloat2 n12 = rot(normalize(pt2 - pt1));

		vdfloat2 h1a = pt1 - n01*halfThick;
		vdfloat2 l1a = pt1 + n01*halfThick;
		vdfloat2 h1b = pt1 - n12*halfThick;
		vdfloat2 l1b = pt1 + n12*halfThick;

		LineF(h0, h1a);
		LineF(h1a, h1b);
		LineF(l1b, l1a);
		LineF(l1a, l0);

		h0 = h1b;
		l0 = l1b;
		
		pt1 = pt2;
		n01 = n12;
	}

	vdfloat2 h2 = pt1 - n01*halfThick;
	vdfloat2 l2 = pt1 + n01*halfThick;

	LineF(h0, h2);
	LineF(h2, l2);
	LineF(l2, l0);
}

void VDPixmapPathRasterizer::Path(const VDPixmapPath& path) {
	Path(path, vdfloat2x2::identity(), vdfloat2 { 0.0f, 0.0f });
}

void VDPixmapPathRasterizer::Path(const VDPixmapPath& path, const vdfloat2x2& orientation, const vdfloat2& offset) {
	const vdfloat2 *pts = path.mPoints.data();

	vdfloat2 xpts[4];
	vdfloat2 xpt0 { 0.0f, 0.0f };

	for(VDPixmapPath::Command cmd : path.mCommands) {
		size_t numPts = 0;

		switch(cmd) {
			case VDPixmapPath::Command::EndClosed:
			case VDPixmapPath::Command::EndOpen:
				LineF(xpts[0], xpt0);
				continue;

			case VDPixmapPath::Command::Begin:
			case VDPixmapPath::Command::Line:
				numPts = 1;
				break;

			case VDPixmapPath::Command::QuadraticBezier:
				numPts = 2;
				break;

			case VDPixmapPath::Command::CubicBezier:
				numPts = 3;
				break;

			default:
				VDFAIL("Invalid path command");
				return;
		}

		for(size_t i = 0; i < numPts; ++i)
			xpts[i + 1] = *pts++ * orientation + offset;

		switch(cmd) {
			case VDPixmapPath::Command::Begin:
				xpt0 = xpts[1];
				break;

			case VDPixmapPath::Command::Line:
				LineF(xpts[0], xpts[1]);
				break;

			case VDPixmapPath::Command::QuadraticBezier:
				QuadraticBezierF(xpts);
				break;

			case VDPixmapPath::Command::CubicBezier:
				CubicBezierF(xpts);
				break;
		}

		xpts[0] = xpts[numPts];
	}
}

void VDPixmapPathRasterizer::ScanConvert(VDPixmapRegion& region) {
	// Convert the edges to spans.  We couldn't do this before because some of
	// the regions may have winding numbers >+1 and it would have been a pain
	// to try to adjust the spans on the fly.  We use one heap to detangle
	// a scanline's worth of edges from the singly-linked lists, and another
	// to collect the actual scans.
	vdfastvector<int> heap;

	region.mSpans.clear();
	int xmin = INT_MAX;
	int xmax = INT_MIN;
	int ymin = INT_MAX;
	int ymax = INT_MIN;

	for(int y=mScanYMin; y<mScanYMax; ++y) {
		uint32 flipcount = mpScanBuffer[y - mScanYMin].count;

		if (!flipcount)
			continue;

		// Keep the edge heap from doing lots of stupid little reallocates.
		if (heap.capacity() < flipcount)
			heap.resize((flipcount + 63)&~63);

		// Detangle scanline into edge heap.
		int *heap0 = heap.data();
		int *heap1 = heap0;
		for(const Edge *ptr = mpScanBuffer[y - mScanYMin].chain; ptr; ptr = ptr->next)
			*heap1++ = ptr->posandflag;

		VDASSERT(heap1 - heap0 == flipcount);

		// Sort edge heap.  Note that we conveniently made the opening edges
		// one more than closing edges at the same spot, so we won't have any
		// problems with abutting spans.

		std::sort(heap0, heap1);

		// Trim any odd edges off, since we can never close on one.
		if (flipcount & 1)
			--heap1;

		// Process edges and add spans.  Since we only check for a non-zero
		// winding number, it doesn't matter which way the outlines go. Also, since
		// the parity always flips after each edge regardless of direction, we can
		// process the edges in pairs.

		size_t spanstart = region.mSpans.size();

		int x_left;
		int count = 0;
		while(heap0 != heap1) {
			int x = *heap0++;

			if (!count)
				x_left = (x>>1);

			count += (x&1);

			x = *heap0++;

			count += (x&1);

			if (!--count) {
				int x_right = (x>>1);

				if (x_right > x_left) {
					region.mSpans.push_back((y<<16) + x_left  + 0x80008000);
					region.mSpans.push_back((y<<16) + x_right + 0x80008000);

				}
			}
		}

		size_t spanend = region.mSpans.size();

		if (spanend > spanstart) {
			if (ymin > y)
				ymin = y;

			if (ymax < y)
				ymax = y;

			int x1 = (region.mSpans[spanstart] & 0xffff) - 0x8000;
			int x2 = (region.mSpans[spanend-1] & 0xffff) - 0x8000;

			if (xmin > x1)
				xmin = x1;

			if (xmax < x2)
				xmax = x2;
		}
	}

	if (xmax > xmin) {
		region.mBounds.set(xmin, ymin, xmax, ymax);
	} else {
		region.mBounds.set(0, 0, 0, 0);
	}

	// Dump the edge and scan buffers, since we no longer need them.
	ClearEdgeList();
	ClearScanBuffer();
}

void VDPixmapPathRasterizer::ClearEdgeList() {
	if (mpEdgeBlocks) {
		EdgeBlock *block = mpEdgeBlocks;
		
		while(EdgeBlock *next = block->next)
			block = next;

		block->next = mpFreeEdgeBlocks;
		mpFreeEdgeBlocks = mpEdgeBlocks;
		mpEdgeBlocks = NULL;
	}

	mEdgeBlockIdx = kEdgeBlockMax;
}

void VDPixmapPathRasterizer::FreeEdgeLists() {
	ClearEdgeList();

	while(EdgeBlock *block = mpFreeEdgeBlocks) {
		mpFreeEdgeBlocks = block->next;

		delete block;
	}
}

void VDPixmapPathRasterizer::ClearScanBuffer() {
	delete[] mpScanBuffer;
	mpScanBuffer = nullptr;
	mScanYMin = 0;
	mScanYMax = 0;
}

void VDPixmapPathRasterizer::ReallocateScanBuffer(int ymin, int ymax) {
	// 
	// check if there actually is a scan buffer to avoid unintentionally pinning at zero
	if (mpScanBuffer) {
		int nicedelta = (mScanYMax - mScanYMin);

		if (ymin < mScanYMin) {
			int yminnice = mScanYMin - nicedelta;
			if (ymin > yminnice)
				ymin = yminnice;

			ymin &= ~31;
		} else
			ymin = mScanYMin;

		if (ymax > mScanYMax) {
			int ymaxnice = mScanYMax + nicedelta;
			if (ymax < ymaxnice)
				ymax = ymaxnice;

			ymax = (ymax + 31) & ~31;
		} else
			ymax = mScanYMax;

		VDASSERT(ymin <= mScanYMin && ymax >= mScanYMax);
	}

	// reallocate scan buffer
	Scan *pNewBuffer = new Scan[ymax - ymin];

	if (mpScanBuffer) {
		memcpy(pNewBuffer + (mScanYMin - ymin), mpScanBuffer, (mScanYMax - mScanYMin) * sizeof(Scan));
		delete[] mpScanBuffer;

		// zero new areas of scan buffer
		for(int y=ymin; y<mScanYMin; ++y) {
			pNewBuffer[y - ymin] = Scan();
		}

		for(int y=mScanYMax; y<ymax; ++y) {
			pNewBuffer[y - ymin] = Scan();
		}
	} else {
		for(int y=ymin; y<ymax; ++y) {
			pNewBuffer[y - ymin] = Scan();
		}
	}

	mpScanBuffer = pNewBuffer;
	mScanYMin = ymin;
	mScanYMax = ymax;
}

vdint2 VDPixmapPathRasterizer::XToF(const vdfloat2& pt) {
	return vdint2 {
		VDRoundToInt(pt.x * 8.0f),
		VDRoundToInt(pt.x * 8.0f)
	};
}

////////////////////////////////////////////////////////////////////////////////

bool VDPixmapFillRegion(const VDPixmap& dst, const VDPixmapRegion& region, int x, int y, uint32 color) {
	if (dst.format != nsVDPixmap::kPixFormat_XRGB8888)
		return false;

	// fast out
	if (region.mSpans.empty())
		return true;

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	uint32 start = 0;
	uint32 end = n;

	uint32 spanmin = (-x) + ((-y) << 16) + 0x80008000;

	if (region.mSpans.front() < spanmin) {
		uint32 lo = 0, hi = n;

		// compute top clip
		while(lo < hi) {
			int mid = ((lo + hi) >> 1) & ~1;

			if (region.mSpans[mid + 1] < spanmin)
				lo = mid + 2;
			else
				hi = mid;
		}

		start = lo;

		// check for total top clip
		if (start >= n)
			return true;
	}

	uint32 spanlimit = (dst.w - x) + ((dst.h - y - 1) << 16) + 0x80008000;

	if (region.mSpans.back() > spanlimit) {
		// compute bottom clip
		int lo = start;
		int hi = n;

		while(lo < hi) {
			int mid = ((lo + hi) >> 1) & ~1;

			if (region.mSpans[mid] >= spanlimit)
				hi = mid;
			else
				lo = mid+2;
		}

		end = lo;

		// check for total bottom clip
		if (start >= end)
			return true;
	}

	// fill region
	const uint32 *pSpan = &region.mSpans[start];
	const uint32 *pEnd  = &region.mSpans[0] + end;
	int lasty = -1;
	uint32 *dstp = nullptr;

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		uint32 py = (span0 >> 16) - 0x8000 + y;
		uint32 px = (span0 & 0xffff) - 0x8000 + x;
		uint32 w = span1-span0;

		VDASSERT(py < (uint32)dst.h);
		VDASSERT(px < (uint32)dst.w);
		VDASSERT(dst.w - (int)px >= (int)w);

		if (lasty != py)
			dstp = (uint32 *)vdptroffset(dst.data, dst.pitch * py);

		uint32 *p = dstp + px;
		do {
			*p++ = color;
		} while(--w);
	}

	return true;
}

namespace {
	[[maybe_unused]]
	void RenderABuffer32_Scalar(uint32 *dst, const uint8 *alpha, uint32 w, uint32 color) {
		uint32 *VDRESTRICT dstp = dst;

		const uint32 color_rb = color & 0x00FF00FF;
		const uint32 color_g  = color & 0x0000FF00;
		do {
			const uint32 px = *dstp;
			const uint32 px_rb = px & 0x00FF00FF;
			const uint32 px_g  = px & 0x0000FF00;
			const sint32 a     = *alpha++;

			const uint32 result_rb = (((px_rb << 6) + ((sint32)(color_rb - px_rb)*a + 0x00200020)) & 0x3FC03FC0);
			const uint32 result_g  = (((px_g  << 6) + ((sint32)(color_g  - px_g )*a + 0x00002000)) & 0x003FC000);

			*dstp++ = (result_rb + result_g) >> 6;
		} while(--w);
	}

#if VD_CPU_X86 || VD_CPU_X64
	void RenderABuffer32_x2_SSE2(uint32 *dst, const uint8 *alpha, size_t w2, uint32 color) {
		uint32 *VDRESTRICT dstp = dst;

		__m128i zero = _mm_setzero_si128();
		__m128i vFullAlpha = _mm_set1_epi16(0x0040);
		__m128i round = _mm_set1_epi16(0x0020);
		__m128i vColor = _mm_unpacklo_epi8(_mm_cvtsi32_si128(color), zero);
		vColor = _mm_castps_si128(_mm_movelh_ps(_mm_castsi128_ps(vColor), _mm_castsi128_ps(vColor)));

		while(w2--) {
			const uint16 alpha2 = VDReadUnalignedLEU16(alpha);
			alpha += 2;

			__m128i vAlpha = _mm_shufflelo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(alpha2), zero), 0b0'01'01'00'00);
			vAlpha = _mm_shuffle_epi32(vAlpha, 0b0'01'01'00'00);

			__m128i vInvAlpha = _mm_sub_epi16(vFullAlpha, vAlpha);

			__m128i px = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)dstp), zero);
			__m128i px64 = _mm_add_epi16(_mm_mullo_epi16(px, vInvAlpha), _mm_mullo_epi16(vColor, vAlpha));

			// rounded divide by 64
			px = _mm_srli_epi16(_mm_add_epi16(px64, round), 6);
			px = _mm_packus_epi16(px, px);

			_mm_storel_epi64((__m128i *)dstp, px);
			dstp += 2;
		}
	}

	void RenderABuffer32_SSE2(uint32 *dst, const uint8 *alpha, size_t w, uint32 color) {
		size_t w2 = w >> 1;

		if (w2)
			RenderABuffer32_x2_SSE2(dst, alpha, w2, color);

		if (w & 1) {
			dst += w2*2;
			alpha += w2*2;

			uint32 tmp[2] {};
			tmp[0] = *dst;
			RenderABuffer32_x2_SSE2(tmp, alpha, 1, color);
			*dst = tmp[0];
		}
	}

	VD_CPU_TARGET("ssse3")
	void RenderABuffer32_x2_SSSE3(uint32 *dst, const uint8 *alpha, size_t w2, uint32 color) {
		uint32 *VDRESTRICT dstp = dst;

		alignas(16) static constexpr uint8 kAlphaShuffle[16] {
			0x00, 0x00,
			0x00, 0x00,
			0x00, 0x00,
			0x00, 0x00,
			0x01, 0x01,
			0x01, 0x01,
			0x01, 0x01,
			0x01, 0x01,
		};

		alignas(16) static constexpr uint8 kSrcColorShuffle[16] {
			0x80, 0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03,
			0x80, 0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03,
		};

		alignas(16) static constexpr uint8 kDstColorShuffle[16] {
			0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03, 0x80,
			0x04, 0x80, 0x05, 0x80, 0x06, 0x80, 0x07, 0x80
		};

		__m128i zero = _mm_setzero_si128();
		__m128i vAlphaShuffle = _mm_load_si128((const __m128i *)kAlphaShuffle);
		__m128i vAlphaXor = _mm_set1_epi16(0x007F);
		__m128i vAlphaSub = _mm_set1_epi16(0x003F);
		__m128i vAlphaAdd = _mm_load_si128((const __m128i *)kAlphaShuffle);
		__m128i vSrcShuffle = _mm_load_si128((const __m128i *)kSrcColorShuffle);
		__m128i vDstShuffle = _mm_load_si128((const __m128i *)kDstColorShuffle);
		__m128i vRound = _mm_set1_epi16(0x0020);
		__m128i vSrc = _mm_shuffle_epi8(_mm_cvtsi32_si128(color), vSrcShuffle);

		while(w2--) {
			const uint16 alpha2 = VDReadUnalignedLEU16(alpha);
			alpha += 2;

			// interleave [a, 1-a] x 4 for each of the two alpha values
			__m128i vAlpha = _mm_sub_epi8(_mm_xor_si128(_mm_shuffle_epi8(_mm_cvtsi32_si128(alpha2), vAlphaShuffle), vAlphaXor), vAlphaSub);

			// unpack destination to low bytes
			__m128i vDst = _mm_shuffle_epi8(_mm_loadl_epi64((const __m128i *)dstp), vDstShuffle);

			// blend src and destination and then do a paired u8*s8+u8*s8 madd
			__m128i vBlended = _mm_maddubs_epi16(_mm_or_si128(vDst, vSrc), vAlpha);

			// rounded divide by 64 and pack to 2 x 32-bit pixels
			__m128i px = _mm_srli_epi16(_mm_add_epi16(vBlended, vRound), 6);
			px = _mm_packus_epi16(px, px);

			_mm_storel_epi64((__m128i *)dstp, px);
			dstp += 2;
		}
	}

	VD_CPU_TARGET("ssse3")
	void RenderABuffer32_SSSE3(uint32 *dst, const uint8 *alpha, size_t w, uint32 color) {
		size_t w2 = w >> 1;

		if (w2)
			RenderABuffer32_x2_SSSE3(dst, alpha, w2, color);

		if (w & 1) {
			dst += w2*2;
			alpha += w2*2;

			uint32 tmp[2] {};
			tmp[0] = *dst;

			RenderABuffer32_x2_SSSE3(tmp, alpha, 1, color);

			*dst = tmp[0];
		}
	}

	VD_CPU_TARGET("avx2")
	void RenderABuffer32_x4_AVX2(uint32 *dst, const uint8 *alpha, size_t w4, uint32 color) {
		uint32 *VDRESTRICT dstp = dst;

		// splat 4 x 8-bit alpha values 8x to 256-bit vector
		alignas(32) static constexpr uint8 kAlphaShuffle[32] {
			0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
			0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
			0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02,
			0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03,
		};

		// splat 32-bit source color to odd bytes
		alignas(16) static constexpr uint8 kSrcColorShuffle[16] {
			0x80, 0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03,
			0x80, 0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03,
		};

		// splat 4 x 32-bit destination pixels to even bytes of 256-bit vector,
		// leaving 0 bytes in odd bytes (where the source color will be inserted)
		alignas(32) static constexpr uint8 kDstColorShuffle[32] {
			0x00, 0x80, 0x01, 0x80, 0x02, 0x80, 0x03, 0x80,
			0x04, 0x80, 0x05, 0x80, 0x06, 0x80, 0x07, 0x80,
			0x08, 0x80, 0x09, 0x80, 0x0A, 0x80, 0x0B, 0x80,
			0x0C, 0x80, 0x0D, 0x80, 0x0E, 0x80, 0x0F, 0x80,
		};

		__m256i vAlphaShuffle = _mm256_load_si256((const __m256i *)kAlphaShuffle);
		__m256i vAlphaXor = _mm256_set1_epi16(0x007F);
		__m256i vAlphaSub = _mm256_set1_epi16(0x003F);
		__m256i vAlphaAdd = _mm256_castps_si256(_mm256_broadcast_ps((const __m128 *)kAlphaShuffle));
		__m128i vSrcShuffle = _mm_load_si128((const __m128i *)kSrcColorShuffle);
		__m256i vDstShuffle = _mm256_load_si256((const __m256i *)kDstColorShuffle);
		__m128i vSrc128 = _mm_shuffle_epi8(_mm_cvtsi32_si128(color), vSrcShuffle);
		__m256i vSrc = _mm256_set_m128i(vSrc128, vSrc128);
		__m256i vRound = _mm256_set1_epi16(0x0020);

		for(size_t i = 0; i < w4; ++i) {
			// interleave [a, 1-a] x 4 for each of the four alpha values
			__m256i vAlpha = _mm256_sub_epi8(
				_mm256_xor_si256(
					_mm256_shuffle_epi8(
						_mm256_castps_si256(_mm256_broadcast_ss((const float *)alpha)),
						vAlphaShuffle
					),
					vAlphaXor
				),
				vAlphaSub
			);
			alpha += 4;

			// load 4 x 32-bit pixels and expand to low bytes in each word
			__m128i vDst128 = _mm_loadu_si128((const __m128i *)dstp);
			__m256i vDst = _mm256_cvtepu8_epi16(vDst128);
			__m256i vBlended = _mm256_maddubs_epi16(_mm256_or_si256(vDst, vSrc), vAlpha);

			// rounded divide by 64
			__m256i px256 = _mm256_srli_epi16(_mm256_add_epi16(vBlended, vRound), 6);

			// pack words back to 4 x 32-bit
			__m128i px = _mm_packus_epi16(
				_mm256_castsi256_si128(px256),
				_mm256_extracti128_si256(px256, 1)
			);

			_mm_storeu_si128((__m128i *)dstp, px);
			dstp += 4;
		}
	}

	VD_CPU_TARGET("avx2")
	void RenderABuffer32_AVX2(uint32 *dstp, const uint8 *alpha, uint32 w, uint32 color) {
		uint32 w4 = w >> 2;

		if (w4)
			RenderABuffer32_x4_AVX2(dstp, alpha, w4, color);

		w &= 3;
		if (w) {
			dstp += w4*4;
			alpha += w4*4;

			uint32 tmp[4] {};

			memcpy(tmp, dstp, w*4);
			RenderABuffer32_x4_AVX2(tmp, alpha, 1, color);
			memcpy(dstp, tmp, w*4);
		}
	}

#endif

#if VD_CPU_ARM64
	void RenderABuffer32_x8_NEON(uint32 *dst, const uint8 *alpha, uint32 w8, uint32 color) {
		uint32 *VDRESTRICT dstp = dst;

		const uint8x8_t vSrcB = vmov_n_u8((color >>  0) & 0xFF);
		const uint8x8_t vSrcG = vmov_n_u8((color >>  8) & 0xFF);
		const uint8x8_t vSrcR = vmov_n_u8((color >> 16) & 0xFF);

		while(w8--) {
			// load alpha
			const uint8x8_t vAlpha = vld1_u8(alpha);
			alpha += 8;

			// compute 1-a
			const uint8x8_t vInvAlpha = vsub_u8(vmov_n_u8(0x40), vAlpha);

			// load 8 x 32-bit destination pixels
			uint8x8x4_t vDst = vld4_u8((uint8 *)dstp);

			// compute src*a + dst*(1-a); destination alpha is don't care, so we skip it for NEON
			uint16x8_t vBlendedB = vmlal_u8(vmull_u8(vSrcB, vAlpha), vDst.val[0], vInvAlpha);
			uint16x8_t vBlendedG = vmlal_u8(vmull_u8(vSrcG, vAlpha), vDst.val[1], vInvAlpha);
			uint16x8_t vBlendedR = vmlal_u8(vmull_u8(vSrcR, vAlpha), vDst.val[2], vInvAlpha);

			// rounded divide by 64 and pack to 8 bit channels
			vDst.val[0] = vrshrn_n_u16(vBlendedB, 6);
			vDst.val[1] = vrshrn_n_u16(vBlendedG, 6);
			vDst.val[2] = vrshrn_n_u16(vBlendedR, 6);

			// store 8 x 32-bit destination pixels
			vst4_u8((uint8 *)dstp, vDst);
			dstp += 8;
		}
	}

	void RenderABuffer32_NEON(uint32 *dst, const uint8 *alpha, uint32 w, uint32 color) {
		uint32 *dstp = dst;
		const uint32 w8 = w >> 3;

		if (w8) {
			RenderABuffer32_x8_NEON(dstp, alpha, w8, color);
			dstp += w8*8;
			alpha += w8*8;
		}

		// check if we have a short tail; alpha is safely padded so we can overread it by +7, but
		// destination isn't, so copy in and out of a temp buffer
		const uint32 w1 = w & 7;
		if (w1) {
			uint32 tmp[8];

			memcpy(tmp, dstp, sizeof(uint32) * w1);
			RenderABuffer32_x8_NEON(tmp, alpha, 1, color);
			memcpy(dstp, tmp, sizeof(uint32) * w1);
		}
	}
#endif

	void RenderABuffer32(const VDPixmap& dst, int x, int y, const uint8 *alpha, uint32 w, uint32 color) {
		if (!w)
			return;

		uint32 *dstp = (uint32 *)vdptroffset(dst.data, dst.pitch * y) + x;

#if VD_CPU_ARM64
		RenderABuffer32_NEON(dstp, alpha, w, color);
#else
#if VD_CPU_X86 || VD_CPU_X64
		if (VDCheckAllExtensionsEnabled(VDCPUF_SUPPORTS_AVX2))
			return RenderABuffer32_AVX2(dstp, alpha, w, color);

		if (VDCheckAllExtensionsEnabled(CPUF_SUPPORTS_SSSE3))
			return RenderABuffer32_SSSE3(dstp, alpha, w, color);

		if (SSE2_enabled)
			return RenderABuffer32_SSE2(dstp, alpha, w, color);
#endif

		RenderABuffer32_Scalar(dstp, alpha, w, color);
#endif

	}

	void RenderABuffer8(const VDPixmap& dst, int x, int y, const uint8 *alpha, uint32 w, uint32 color) {
		if (!w)
			return;

		// update dest pointer
		uint8 *dstp = (uint8 *)vdptroffset(dst.data, dst.pitch * y) + x;

		do {
			const uint8 px = *dstp;
			const sint8 a = *alpha++;

			*dstp++ = px + (((sint32)(color - px) * a + 32) >> 6);
		} while(--w);
	}

	void RenderABuffer8_128(const VDPixmap& dst, int y, const uint8 *alpha, uint32 w, uint32 color) {
		if (!w)
			return;

		// update dest pointer
		uint8 *dstp = (uint8 *)vdptroffset(dst.data, dst.pitch * y);

		do {
			const uint8 px = *dstp;
			const sint16 a = *alpha++;

			*dstp++ = px + (((sint32)(color - px) * a + 64) >> 7);
		} while(--w);
	}

	void RenderABuffer8_256(const VDPixmap& dst, int y, const uint16 *alpha, uint32 w, uint32 color) {
		if (!w)
			return;

		// update dest pointer
		uint8 *dstp = (uint8 *)vdptroffset(dst.data, dst.pitch * y);

		do {
			const uint8 px = *dstp;
			const sint32 a = *alpha++;

			*dstp++ = px + (((sint32)(color - px) * a + 128) >> 8);
		} while(--w);
	}

	void RenderABuffer8_1024(const VDPixmap& dst, int y, const uint16 *alpha, uint32 w, uint32 color) {
		if (!w)
			return;

		// update dest pointer
		uint8 *dstp = (uint8 *)vdptroffset(dst.data, dst.pitch * y);

		do {
			const uint8 px = *dstp;
			const sint32 a = *alpha++;

			*dstp++ = px + (((sint32)(color - px) * a + 512) >> 10);
		} while(--w);
	}
}

bool VDPixmapFillRegionAntialiased_32x_32x(const VDPixmap& dst, const VDPixmapRegion& region, int x, int y, uint32 color) {
	if (dst.format != nsVDPixmap::kPixFormat_Y8)
		return false;

	// fast out
	if (region.mSpans.empty())
		return true;

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	uint32 start = 0;
	uint32 end = n;

	uint32 spanmin = -x + (-y << 16) + 0x80008000;

	if (region.mSpans.front() < spanmin) {
		// find first span : x2 > spanmin
		start = std::upper_bound(region.mSpans.begin(), region.mSpans.end(), spanmin) - region.mSpans.begin();
		start &= ~1;

		// check for total top clip
		if (start >= n)
			return true;
	}

	uint32 spanlimit = (dst.w*32 - x) + (((dst.h*32 - y) - 1) << 16) + 0x80008000;

	if (region.mSpans.back() > spanlimit) {
		// find last span : x1 < spanlimit
		end = std::lower_bound(region.mSpans.begin(), region.mSpans.end(), spanlimit) - region.mSpans.begin();

		end = (end + 1) & ~1;

		// check for total bottom clip
		if (start >= end)
			return true;
	}

	// allocate A-buffer
	vdfastvector<uint16> abuffer(dst.w, 0);

	// fill region
	const uint32 *pSpan = &region.mSpans[start];
	const uint32 *pEnd  = &region.mSpans[0] + end;
	int lasty = -1;

	sint32 dstw32 = dst.w * 32;
	sint32 dsth32 = dst.h * 32;

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		sint32 py = (span0 >> 16) - 0x8000 + y;

		if ((uint32)py >= (uint32)dsth32)
			continue;

		sint32 px1 = (span0 & 0xffff) - 0x8000 + x;
		sint32 px2 = (span1 & 0xffff) - 0x8000 + x;

		if (lasty != py) {
			if (((lasty ^ py) & 0xFFFFFFE0)) {
				if (lasty >= 0) {
					// flush scanline

					RenderABuffer8_1024(dst, lasty >> 5, abuffer.data(), dst.w, color);
				}

				memset(abuffer.data(), 0, abuffer.size() * sizeof(abuffer[0]));
			}
			lasty = py;
		}

		if (px1 < 0)
			px1 = 0;
		if (px2 > dstw32)
			px2 = dstw32;

		if (px1 >= px2)
			continue;

		uint32 ix1 = px1 >> 5;
		uint32 ix2 = px2 >> 5;
		uint16 *p1 = abuffer.data() + ix1;
		uint16 *p2 = abuffer.data() + ix2;

		if (p1 == p2) {
			p1[0] += (px2 - px1);
		} else {
			if (px1 & 31) {
				p1[0] += 32 - (px1 & 31);
				++p1;
			}

			while(p1 != p2) {
				p1[0] += 32;
				++p1;
			}

			if (px2 & 31)
				p1[0] += px2 & 32;
		}
	}

	if (lasty >= 0)
		RenderABuffer8_1024(dst, lasty >> 5, abuffer.data(), dst.w, color);

	return true;
}

bool VDPixmapFillRegionAntialiased_16x_16x(const VDPixmap& dst, const VDPixmapRegion& region, int x, int y, uint32 color) {
	if (dst.format != nsVDPixmap::kPixFormat_Y8)
		return false;

	// fast out
	if (region.mSpans.empty())
		return true;

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	uint32 start = 0;
	uint32 end = n;

	uint32 spanmin = -x + (-y << 16) + 0x80008000;

	if (region.mSpans.front() < spanmin) {
		// find first span : x2 > spanmin
		start = std::upper_bound(region.mSpans.begin(), region.mSpans.end(), spanmin) - region.mSpans.begin();
		start &= ~1;

		// check for total top clip
		if (start >= n)
			return true;
	}

	uint32 spanlimit = (dst.w*16 - x) + (((dst.h*16 - y) - 1) << 16) + 0x80008000;

	if (region.mSpans.back() > spanlimit) {
		// find last span : x1 < spanlimit
		end = std::lower_bound(region.mSpans.begin(), region.mSpans.end(), spanlimit) - region.mSpans.begin();

		end = (end + 1) & ~1;

		// check for total bottom clip
		if (start >= end)
			return true;
	}

	// allocate A-buffer
	vdfastvector<uint16> abuffer(dst.w, 0);

	// fill region
	const uint32 *pSpan = &region.mSpans[start];
	const uint32 *pEnd  = &region.mSpans[0] + end;
	int lasty = -1;

	sint32 dstw16 = dst.w * 16;
	sint32 dsth16 = dst.h * 16;

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		sint32 py = (span0 >> 16) - 0x8000 + y;

		if ((uint32)py >= (uint32)dsth16)
			continue;

		sint32 px1 = (span0 & 0xffff) - 0x8000 + x;
		sint32 px2 = (span1 & 0xffff) - 0x8000 + x;

		if (lasty != py) {
			if (((lasty ^ py) & 0xFFFFFFF0)) {
				if (lasty >= 0) {
					// flush scanline

					RenderABuffer8_256(dst, lasty >> 4, abuffer.data(), dst.w, color);
				}

				memset(abuffer.data(), 0, abuffer.size() * sizeof(abuffer[0]));
			}
			lasty = py;
		}

		if (px1 < 0)
			px1 = 0;
		if (px2 > dstw16)
			px2 = dstw16;

		if (px1 >= px2)
			continue;

		uint32 ix1 = px1 >> 4;
		uint32 ix2 = px2 >> 4;
		uint16 *p1 = abuffer.data() + ix1;
		uint16 *p2 = abuffer.data() + ix2;

		if (p1 == p2) {
			p1[0] += (px2 - px1);
		} else {
			if (px1 & 15) {
				p1[0] += 16 - (px1 & 15);
				++p1;
			}

			while(p1 != p2) {
				p1[0] += 16;
				++p1;
			}

			if (px2 & 15)
				p1[0] += px2 & 15;
		}
	}

	if (lasty >= 0)
		RenderABuffer8_256(dst, lasty >> 4, abuffer.data(), dst.w, color);

	return true;
}

bool VDPixmapFillRegionAntialiased_16x_8x(const VDPixmap& dst, const VDPixmapRegion& region, int x, int y, uint32 color) {
	if (dst.format != nsVDPixmap::kPixFormat_XRGB8888 && dst.format != nsVDPixmap::kPixFormat_Y8)
		return false;

	// fast out
	if (region.mSpans.empty())
		return true;

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	uint32 start = 0;
	uint32 end = n;

	uint32 spanmin = -x + (-y << 16) + 0x80008000;

	if (region.mSpans.front() < spanmin) {
		// find first span : x2 > spanmin
		start = std::upper_bound(region.mSpans.begin(), region.mSpans.end(), spanmin) - region.mSpans.begin();
		start &= ~1;

		// check for total top clip
		if (start >= n)
			return true;
	}

	uint32 spanlimit = (dst.w*16 - x) + (((dst.h*8 - y) - 1) << 16) + 0x80008000;

	if (region.mSpans.back() > spanlimit) {
		// find last span : x1 < spanlimit
		end = std::lower_bound(region.mSpans.begin(), region.mSpans.end(), spanlimit) - region.mSpans.begin();

		end = (end + 1) & ~1;

		// check for total bottom clip
		if (start >= end)
			return true;
	}

	// allocate A-buffer
	vdfastvector<uint8> abuffer(dst.w, 0);

	// fill region
	const uint32 *pSpan = &region.mSpans[start];
	const uint32 *pEnd  = &region.mSpans[0] + end;
	int lasty = -1;

	sint32 dstw16 = dst.w * 16;
	sint32 dsth8 = dst.h * 8;

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		sint32 py = (span0 >> 16) - 0x8000 + y;

		if ((uint32)py >= (uint32)dsth8)
			continue;

		sint32 px1 = (span0 & 0xffff) - 0x8000 + x;
		sint32 px2 = (span1 & 0xffff) - 0x8000 + x;

		if (lasty != py) {
			if (((lasty ^ py) & 0xFFFFFFF8)) {
				if (lasty >= 0) {
					// flush scanline

					RenderABuffer8_128(dst, lasty >> 3, abuffer.data(), dst.w, color);
				}

				memset(abuffer.data(), 0, abuffer.size());
			}
			lasty = py;
		}

		if (px1 < 0)
			px1 = 0;
		if (px2 > dstw16)
			px2 = dstw16;

		if (px1 >= px2)
			continue;

		uint32 ix1 = px1 >> 4;
		uint32 ix2 = px2 >> 4;
		uint8 *p1 = abuffer.data() + ix1;
		uint8 *p2 = abuffer.data() + ix2;

		if (p1 == p2) {
			p1[0] += (px2 - px1);
		} else {
			if (px1 & 15) {
				p1[0] += 16 - (px1 & 15);
				++p1;
			}

			while(p1 != p2) {
				p1[0] += 16;
				++p1;
			}

			if (px2 & 15)
				p1[0] += px2 & 15;
		}
	}

	if (lasty >= 0)
		RenderABuffer8_128(dst, lasty >> 3, abuffer.data(), dst.w, color);

	return true;
}

bool VDPixmapFillRegionAntialiased8x(const VDPixmap& dst, const VDPixmapRegion& region, int x, int y, uint32 color) {
	switch(dst.format) {
	case nsVDPixmap::kPixFormat_YUV444_Planar:
	case nsVDPixmap::kPixFormat_YUV444_Planar_FR:
	case nsVDPixmap::kPixFormat_YUV444_Planar_709:
	case nsVDPixmap::kPixFormat_YUV444_Planar_709_FR:
	case nsVDPixmap::kPixFormat_YUV422_Planar:
	case nsVDPixmap::kPixFormat_YUV422_Planar_FR:
	case nsVDPixmap::kPixFormat_YUV422_Planar_709:
	case nsVDPixmap::kPixFormat_YUV422_Planar_709_FR:
	case nsVDPixmap::kPixFormat_YUV420_Planar:
	case nsVDPixmap::kPixFormat_YUV420_Planar_FR:
	case nsVDPixmap::kPixFormat_YUV420_Planar_709:
	case nsVDPixmap::kPixFormat_YUV420_Planar_709_FR:
		{
			VDPixmap pxY;
			VDPixmap pxCb;
			VDPixmap pxCr;

			pxY.format = nsVDPixmap::kPixFormat_Y8;
			pxY.data = dst.data;
			pxY.pitch = dst.pitch;
			pxY.w = dst.w;
			pxY.h = dst.h;

			pxCb.format = nsVDPixmap::kPixFormat_Y8;
			pxCb.data = dst.data2;
			pxCb.pitch = dst.pitch2;
			pxCb.w = dst.w;
			pxCb.h = dst.h;

			pxCr.format = nsVDPixmap::kPixFormat_Y8;
			pxCr.data = dst.data3;
			pxCr.pitch = dst.pitch3;
			pxCr.w = dst.w;
			pxCr.h = dst.h;

			uint32 colorY = (color >> 8) & 0xff;
			uint32 colorCb = (color >> 0) & 0xff;
			uint32 colorCr = (color >> 16) & 0xff;

			VDPixmapFillRegionAntialiased8x(pxY, region, x, y, colorY);

			switch(dst.format) {
			case nsVDPixmap::kPixFormat_YUV420_Planar:
			case nsVDPixmap::kPixFormat_YUV420_Planar_FR:
			case nsVDPixmap::kPixFormat_YUV420_Planar_709:
			case nsVDPixmap::kPixFormat_YUV420_Planar_709_FR:
				pxCr.w = pxCb.w = dst.w >> 1;
				pxCr.h = pxCb.h = dst.h >> 1;
				x >>= 1;
				y >>= 1;
				x += 2;
				VDPixmapFillRegionAntialiased_16x_16x(pxCb, region, x, y, colorCb);
				VDPixmapFillRegionAntialiased_16x_16x(pxCr, region, x, y, colorCr);
				return true;
			case nsVDPixmap::kPixFormat_YUV422_Planar:
			case nsVDPixmap::kPixFormat_YUV422_Planar_FR:
			case nsVDPixmap::kPixFormat_YUV422_Planar_709:
			case nsVDPixmap::kPixFormat_YUV422_Planar_709_FR:
				pxCr.w = pxCb.w = dst.w >> 1;
				x >>= 1;
				x += 2;
				VDPixmapFillRegionAntialiased_16x_8x(pxCb, region, x, y, colorCb);
				VDPixmapFillRegionAntialiased_16x_8x(pxCr, region, x, y, colorCr);
				return true;
			case nsVDPixmap::kPixFormat_YUV444_Planar:
			case nsVDPixmap::kPixFormat_YUV444_Planar_FR:
			case nsVDPixmap::kPixFormat_YUV444_Planar_709:
			case nsVDPixmap::kPixFormat_YUV444_Planar_709_FR:
				VDPixmapFillRegionAntialiased8x(pxCb, region, x, y, colorCb);
				VDPixmapFillRegionAntialiased8x(pxCr, region, x, y, colorCr);
				return true;
			}
		}
	}

	if (dst.format != nsVDPixmap::kPixFormat_XRGB8888 && dst.format != nsVDPixmap::kPixFormat_Y8)
		return false;

	// fast out
	if (region.mSpans.empty())
		return true;

	// check if vertical clipping is required
	const size_t n = region.mSpans.size();
	uint32 start = 0;
	uint32 end = n;

	uint32 spanmin = -x + (-y << 16) + 0x80008000;

	if (region.mSpans.front() < spanmin) {
		// find first span : x2 > spanmin
		start = std::upper_bound(region.mSpans.begin(), region.mSpans.end(), spanmin) - region.mSpans.begin();
		start &= ~1;

		// check for total top clip
		if (start >= n)
			return true;
	}

	uint32 spanlimit = (dst.w*8 - x) + (((dst.h*8 - y) - 1) << 16) + 0x80008000;

	if (region.mSpans.back() > spanlimit) {
		// find last span : x1 < spanlimit
		end = std::lower_bound(region.mSpans.begin(), region.mSpans.end(), spanlimit) - region.mSpans.begin();

		end = (end + 1) & ~1;

		// check for total bottom clip
		if (start >= end)
			return true;
	}

	// allocate A-buffer; width is rounded up to a 16 byte boundary and has another
	// 16 bytes added for SIMD convenience
	vdfastvector<uint8> abuffer(((dst.w + 15) & ~15) + 16, 0);

	// fill region
	const uint32 *pSpan = &region.mSpans[start];
	const uint32 *pEnd  = &region.mSpans[0] + end;
	int lasty = -1;

	sint32 dstw8 = dst.w * 8;
	sint32 dsth8 = dst.h * 8;
	sint32 abufferx1 = dstw8;
	sint32 abufferx2 = 0;

	const auto flush = [&](bool clear) {
		// compute pixel bounds of A-buffer
		if (abufferx1 < abufferx2) {
			const sint32 abufferix1 = abufferx1 >> 3;
			const sint32 abufferix2 = (abufferx2 + 7) >> 3;

			if (lasty >= 0) {
				// flush scanline
				if (dst.format == nsVDPixmap::kPixFormat_XRGB8888)
					RenderABuffer32(dst, abufferix1, lasty >> 3, abuffer.data() + abufferix1, abufferix2 - abufferix1, color);
				else
					RenderABuffer8(dst, abufferix1, lasty >> 3, abuffer.data() + abufferix1, abufferix2 - abufferix1, color);
			}

			if (clear)
				memset(abuffer.data() + abufferix1, 0, abufferix2 - abufferix1);
		}

		abufferx1 = dstw8;
		abufferx2 = 0;
	};

	for(; pSpan != pEnd; pSpan += 2) {
		uint32 span0 = pSpan[0];
		uint32 span1 = pSpan[1];

		sint32 py = (span0 >> 16) - 0x8000 + y;

		if ((uint32)py >= (uint32)dsth8)
			continue;

		sint32 px1 = (span0 & 0xffff) - 0x8000 + x;
		sint32 px2 = (span1 & 0xffff) - 0x8000 + x;

		if (lasty != py) {
			if (((lasty ^ py) & 0xFFFFFFF8))
				flush(true);

			lasty = py;
		}

		if (px1 < 0)
			px1 = 0;
		if (px2 > dstw8)
			px2 = dstw8;

		if (px1 >= px2)
			continue;

		if (abufferx1 > px1)
			abufferx1 = px1;

		if (abufferx2 < px2)
			abufferx2 = px2;

		uint32 ix1 = px1 >> 3;
		uint32 ix2 = px2 >> 3;
		uint8 *p1 = abuffer.data() + ix1;
		uint8 *p2 = abuffer.data() + ix2;

		if (p1 == p2) {
			p1[0] += (px2 - px1);
		} else {
			if (px1 & 7) {
				p1[0] += 8 - (px1 & 7);
				++p1;
			}

			while(p1 != p2) {
				p1[0] += 8;
				++p1;
			}

			if (px2 & 7)
				p1[0] += px2 & 7;
		}
	}

	if (lasty >= 0)
		flush(false);

	return true;
}

void VDPixmapCreateRoundRegion(VDPixmapRegion& dst, float r) {
	int ir = VDCeilToInt(r);
	float r2 = r*r;

	dst.mSpans.clear();
	dst.mBounds.set(-ir, 0, ir+1, 0);

	for(int y = -ir; y <= ir; ++y) {
		int dx = VDCeilToInt(sqrtf(r2 - y*y));

		if (dx > 0) {
			dst.mSpans.push_back(0x80008000 + (y << 16) - dx);
			dst.mSpans.push_back(0x80008001 + (y << 16) + dx);
			if (dst.mBounds.top > y)
				dst.mBounds.top = y;
			if (dst.mBounds.bottom < y)
				dst.mBounds.bottom = y;
		}
	}
}

void VDPixmapConvolveRegion(VDPixmapRegion& dst, const VDPixmapRegion& r1, const VDPixmapRegion& r2, int dx1, int dx2, int dy) {
	dst.mSpans.clear();
	dst.mSpans.resize(r1.mSpans.size()+r2.mSpans.size());

	const uint32 *itA	= r1.mSpans.data();
	const uint32 *itAE	= itA + r1.mSpans.size();
	const uint32 *itB	= r2.mSpans.data();
	const uint32 *itBE	= itB + r2.mSpans.size();
	uint32 *dstp = dst.mSpans.data();

	uint32 offset1 = (dy<<16) + dx1;
	uint32 offset2 = (dy<<16) + dx2;

	while(itA != itAE && itB != itBE) {
		uint32 x1;
		uint32 x2;

		if (itB[0] + offset1 < itA[0]) {
			// B span is earlier.  Use it.
			x1 = itB[0] + offset1;
			x2 = itB[1] + offset2;
			itB += 2;

			// B spans *can* overlap, due to the widening.
			while(itB != itBE && itB[0]+offset1 <= x2) {
				uint32 bx2 = itB[1] + offset2;
				if (x2 < bx2)
					x2 = bx2;

				itB += 2;
			}

			goto a_start;
		} else {
			// A span is earlier.  Use it.
			x1 = itA[0];
			x2 = itA[1];
			itA += 2;

			// A spans don't overlap, so begin merge loop with B first.
		}

		for(;;) {
			// If we run out of B spans or the B span doesn't overlap,
			// then the next A span can't either (because A spans don't
			// overlap) and we exit.

			if (itB == itBE || itB[0]+offset1 > x2)
				break;

			do {
				uint32 bx2 = itB[1] + offset2;
				if (x2 < bx2)
					x2 = bx2;

				itB += 2;
			} while(itB != itBE && itB[0]+offset1 <= x2);

			// If we run out of A spans or the A span doesn't overlap,
			// then the next B span can't either, because we would have
			// consumed all overlapping B spans in the above loop.
a_start:
			if (itA == itAE || itA[0] > x2)
				break;

			do {
				uint32 ax2 = itA[1];
				if (x2 < ax2)
					x2 = ax2;

				itA += 2;
			} while(itA != itAE && itA[0] <= x2);
		}

		// Flush span.
		dstp[0] = x1;
		dstp[1] = x2;
		dstp += 2;
	}

	// Copy over leftover spans.
	memcpy(dstp, itA, sizeof(uint32)*(itAE - itA));
	dstp += itAE - itA;

	while(itB != itBE) {
		// B span is earlier.  Use it.
		uint32 x1 = itB[0] + offset1;
		uint32 x2 = itB[1] + offset2;
		itB += 2;

		// B spans *can* overlap, due to the widening.
		while(itB != itBE && itB[0]+offset1 <= x2) {
			uint32 bx2 = itB[1] + offset2;
			if (x2 < bx2)
				x2 = bx2;

			itB += 2;
		}

		dstp[0] = x1;
		dstp[1] = x2;
		dstp += 2;
	}

	dst.mSpans.resize(dstp - dst.mSpans.data());
}

void VDPixmapConvolveRegion(VDPixmapRegion& dst, const VDPixmapRegion& r1, const VDPixmapRegion& r2) {
	VDPixmapRegion temp;

	const uint32 *src1 = r2.mSpans.data();
	const uint32 *src2 = src1 + r2.mSpans.size();

	dst.mSpans.clear();
	while(src1 != src2) {
		uint32 p1 = src1[0];
		uint32 p2 = src1[1];
		src1 += 2;

		temp.mSpans.swap(dst.mSpans);
		VDPixmapConvolveRegion(dst, temp, r1, (p1 & 0xffff) - 0x8000, (p2 & 0xffff) - 0x8000, (p1 >> 16) - 0x8000);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////

void VDPixmapResolve4x_SSE2(void *dst, ptrdiff_t dstpitch, const void *src, ptrdiff_t srcpitch, uint32 w, uint32 h);
void VDPixmapResolve4x_NEON(void *dst, ptrdiff_t dstpitch, const void *src, ptrdiff_t srcpitch, uint32 w, uint32 h);

void VDPixmapResolve4x_Scalar(void *dst, ptrdiff_t dstpitch, const void *src, ptrdiff_t srcpitch, uint32 w, uint32 h) {
	do {
		uint8 *__restrict dst2 = (uint8 *)dst;
		const uint8 *__restrict src2 = (const uint8 *)src;

		for(uint32 x = 0; x < w; ++x) {
			sint32 sumb = 0;
			sint32 sumg = 0;
			sint32 sumr = 0;
			sint32 suma = 0;

			const uint8 *__restrict src3 = src2;
			for(int y2 = 0; y2 < 4; ++y2) {
				sumb += src3[0]*src3[0] + src3[4]*src3[4] + src3[ 8]*src3[ 8] + src3[12]*src3[12];
				sumg += src3[1]*src3[1] + src3[5]*src3[5] + src3[ 9]*src3[ 9] + src3[13]*src3[13];
				sumr += src3[2]*src3[2] + src3[6]*src3[6] + src3[10]*src3[10] + src3[14]*src3[14];
				suma += src3[3]*src3[3] + src3[7]*src3[7] + src3[11]*src3[11] + src3[15]*src3[15];

				src3 += srcpitch;
			}

			float b = sqrtf((float)sumb * (1.0f / 16.0f));
			float g = sqrtf((float)sumg * (1.0f / 16.0f));
			float r = sqrtf((float)sumr * (1.0f / 16.0f));
			float a = (float)suma * (1.0f / 16.0f);

			dst2[0] = (uint8)(b + 0.5f);
			dst2[1] = (uint8)(g + 0.5f);
			dst2[2] = (uint8)(r + 0.5f);
			dst2[3] = (uint8)(a + 0.5f);

			dst2 += 4;
			src2 += 16;
		}

		dst = (char *)dst + dstpitch;
		src = (const char *)src + srcpitch * 4;
	} while(--h);
}

void VDPixmapResolve4x(VDPixmap& dst, const VDPixmap& src4x) {
	sint32 w = std::min<sint32>(dst.w, src4x.w >> 2);
	sint32 h = std::min<sint32>(dst.h, src4x.h >> 2);

	if (w <= 0 || h <= 0)
		return;

#if VD_CPU_X86 || VD_CPU_X64
	VDPixmapResolve4x_SSE2(dst.data, dst.pitch, src4x.data, src4x.pitch, w, h);
#elif VD_CPU_ARM64
	VDPixmapResolve4x_NEON(dst.data, dst.pitch, src4x.data, src4x.pitch, w, h);
#else
	VDPixmapResolve4x_Scalar(dst.data, dst.pitch, src4x.data, src4x.pitch, w, h);
#endif
}

#ifdef VD_COMPILER_MSVC
#pragma runtime_checks("", restore)
#pragma optimize("", on)
#endif
