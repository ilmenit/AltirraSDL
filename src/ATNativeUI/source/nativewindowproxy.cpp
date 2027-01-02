//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2008-2017 Avery Lee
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
//	Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

#include <stdafx.h>
#include <windows.h>
#include <vd2/system/w32assist.h>
#include <at/atnativeui/nativewindowproxy.h>
#include <at/atnativeui/uiframe.h>

void ATUINativeWindowProxy::SetVisible(bool visible) {
	if (mhwnd)
		ShowWindow(mhwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void ATUINativeWindowProxy::Show() {
	if (mhwnd) {
		// The docs are vague about the difference between SW_SHOWNOACTIVATE
		// and SW_SHOWNA. Both will show the window without activating it, but
		// one difference is that SW_SHOWNOACTIVATE will un-minimize or
		// un-maximize windows, while SW_SHOWNA won't. We want to un-minimize
		// but not un-maximize a window.

		if (IsIconic(mhwnd))
			ShowWindow(mhwnd, SW_SHOWNOACTIVATE);
		else
			ShowWindow(mhwnd, SW_SHOWNA);
	}
}

void ATUINativeWindowProxy::Hide() {
	if (mhwnd)
		ShowWindow(mhwnd, SW_HIDE);
}

void ATUINativeWindowProxy::Activate() {
	if (mhwnd) {
		ShowWindow(mhwnd, SW_SHOW);

		if (GetActiveWindow() != mhwnd)
			SetFocus(mhwnd);
	}
}

void ATUINativeWindowProxy::Focus() {
	if (mhwnd)
		SetFocus(mhwnd);
}

bool ATUINativeWindowProxy::HasFocus() const {
	return mhwnd && ::GetFocus() == mhwnd;
}

bool ATUINativeWindowProxy::HasNestedFocus() const {
	if (!mhwnd)
		return false;

	HWND hwndFocus = ::GetFocus();

	for(HWND hwndTest = hwndFocus; hwndTest; hwndTest = ::GetAncestor(hwndTest, GA_PARENT)) {
		if (hwndTest == mhwnd)
			return true;
	}

	return false;
}

void ATUINativeWindowProxy::Close() {
	if (mhwnd)
		SendMessage(mhwnd, WM_CLOSE, 0, 0);
}

void ATUINativeWindowProxy::Destroy() {
	if (mhwnd)
		DestroyWindow(mhwnd);
}

bool ATUINativeWindowProxy::IsEnabled() const {
	return mhwnd && !(GetWindowLong(mhwnd, GWL_STYLE) & WS_DISABLED);
}

void ATUINativeWindowProxy::SetEnabled(bool enabled) {
	if (mhwnd)
		EnableWindow(mhwnd, enabled);
}

bool ATUINativeWindowProxy::IsTabStop() const {
	return mhwnd && (GetWindowLong(mhwnd, GWL_STYLE) & WS_TABSTOP);
}

void ATUINativeWindowProxy::SetTabStop(bool enabled) {
	LONG style = GetWindowLong(mhwnd, GWL_STYLE);

	SetWindowLong(mhwnd, GWL_STYLE, enabled ? style | WS_TABSTOP : style & ~WS_TABSTOP);
}

uint16 ATUINativeWindowProxy::GetWindowId() const {
	return mhwnd ? (uint16)GetWindowLongPtr(mhwnd, GWL_ID) : 0;
}

void ATUINativeWindowProxy::SetWindowId(uint16 id) {
	if (mhwnd)
		SetWindowLongPtr(mhwnd, GWL_ID, (LONG_PTR)id);
}

bool ATUINativeWindowProxy::IsVisible() const {
	return mhwnd && (GetWindowLong(mhwnd, GWL_STYLE) & WS_VISIBLE);
}

void ATUINativeWindowProxy::SetClipSiblings(bool enabled) {
	if (mhwnd) {
		DWORD flags = GetWindowLong(mhwnd, GWL_STYLE);
		DWORD newFlags = flags;

		if (enabled)
			newFlags |= WS_CLIPSIBLINGS;
		else
			newFlags &= ~WS_CLIPSIBLINGS;

		if (flags != newFlags)
			SetWindowLong(mhwnd, GWL_STYLE, newFlags);
	}
}

vdsize32 ATUINativeWindowProxy::GetSize() const {
	if (!mhwnd)
		return vdsize32(0, 0);

	RECT r;
	if (!GetWindowRect(mhwnd, &r))
		return vdsize32(0, 0);

	return vdsize32(r.right - r.left, r.bottom - r.top);
}

void ATUINativeWindowProxy::SetSize(const vdsize32& sz) {
	if (!mhwnd)
		return;

	SetWindowPos(mhwnd, NULL, 0, 0, sz.w, sz.h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

vdpoint32 ATUINativeWindowProxy::GetPosition() const {
	if (!mhwnd)
		return vdpoint32{0, 0};

	RECT r;
	if (!GetWindowRect(mhwnd, &r))
		return vdpoint32{0, 0};

	HWND hwndParent = GetAncestor(mhwnd, GA_PARENT);
	if (hwndParent) {
		SetLastError(0);

		if (!MapWindowPoints(NULL, hwndParent, (LPPOINT)&r, 2) && GetLastError())
			return vdpoint32{0, 0};
	}

	return vdpoint32{r.left, r.top};
}

void ATUINativeWindowProxy::SetPosition(const vdpoint32& pt) {
	if (!mhwnd)
		return;

	SetWindowPos(mhwnd, NULL, pt.x, pt.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}

vdrect32 ATUINativeWindowProxy::GetArea() const {
	if (!mhwnd)
		return vdrect32(0, 0, 0, 0);

	RECT r;
	if (!GetWindowRect(mhwnd, &r))
		return vdrect32(0, 0, 0, 0);

	HWND hwndParent = GetAncestor(mhwnd, GA_PARENT);
	if (hwndParent) {
		SetLastError(0);

		if (!MapWindowPoints(NULL, hwndParent, (LPPOINT)&r, 2) && GetLastError())
			return vdrect32(0, 0, 0, 0);
	}

	return vdrect32(r.left, r.top, r.right, r.bottom);
}

void ATUINativeWindowProxy::SetArea(const vdrect32& r) {
	if (mhwnd)
		SetWindowPos(mhwnd, NULL, r.left, r.top, std::max<sint32>(0, r.width()), std::max<sint32>(0, r.height()), SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}

sint32 ATUINativeWindowProxy::GetWindowDpi() const {
	return mhwnd ? ATUIGetWindowDpiW32(mhwnd) : 96;
}

void ATUINativeWindowProxy::BringToFront() {
	if (!mhwnd)
		return;

	SetWindowPos(mhwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);	
}

void ATUINativeWindowProxy::BringToFrontTopmost() {
	if (!mhwnd)
		return;

	SetWindowPos(mhwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void ATUINativeWindowProxy::SendToBack() {
	if (!mhwnd)
		return;

	SetWindowPos(mhwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);	
}

void ATUINativeWindowProxy::InsertBelow(VDZHWND reference) {
	if (!mhwnd || !reference)
		return;

	SetWindowPos(mhwnd, reference, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);	
}

vdrect32 ATUINativeWindowProxy::GetClientArea() const {
	if (!mhwnd)
		return vdrect32(0,0,0,0);

	RECT r = {0};
	GetClientRect(mhwnd, &r);
	return vdrect32(r.left, r.top, r.right, r.bottom);
}

vdsize32 ATUINativeWindowProxy::GetClientSize() const {
	RECT r {};

	if (mhwnd)
		GetClientRect(mhwnd, &r);

	return vdsize32{r.right, r.bottom};
}

vdrect32 ATUINativeWindowProxy::GetWindowArea() const {
	RECT r {};

	if (mhwnd)
		GetWindowRect(mhwnd, &r);

	return vdrect32(r.left, r.top, r.right, r.bottom);
}

vdpoint32 ATUINativeWindowProxy::TransformScreenToClient(const vdpoint32& pt) const {
	POINT pt2 = { pt.x, pt.y };

	if (mhwnd)
		ScreenToClient(mhwnd, &pt2);

	return vdpoint32(pt2.x, pt2.y);
}

vdrect32 ATUINativeWindowProxy::TransformScreenToClient(const vdrect32& r) const {
	vdpoint32 p1 = TransformScreenToClient(r.top_left());
	vdpoint32 p2 = TransformScreenToClient(r.bottom_right());

	return vdrect32(p1.x, p1.y, p2.x, p2.y);
}

vdpoint32 ATUINativeWindowProxy::TransformClientToScreen(const vdpoint32& pt) const {
	POINT pt2 = { pt.x, pt.y };

	if (mhwnd)
		ClientToScreen(mhwnd, &pt2);

	return vdpoint32(pt2.x, pt2.y);
}

vdrect32 ATUINativeWindowProxy::TransformClientToScreen(const vdrect32& r) const {
	vdpoint32 p1 = TransformClientToScreen(r.top_left());
	vdpoint32 p2 = TransformClientToScreen(r.bottom_right());

	return vdrect32(p1.x, p1.y, p2.x, p2.y);
}

VDStringW ATUINativeWindowProxy::GetCaption() const {
	return mhwnd ? VDGetWindowTextW32(mhwnd) : VDStringW();
}

void ATUINativeWindowProxy::SetCaption(const wchar_t *caption) {
	if (mhwnd)
		VDSetWindowTextW32(mhwnd, caption);
}

void ATUINativeWindowProxy::Invalidate() {
	if (mhwnd)
		InvalidateRect(mhwnd, nullptr, TRUE);
}

void ATUINativeWindowProxy::InvalidateArea(const vdrect32& r) {
	if (mhwnd && r.right > r.left && r.bottom > r.top) {
		RECT r2 { r.left, r.top, r.right, r.bottom };

		InvalidateRect(mhwnd, &r2, TRUE);
	}
}

void ATUINativeWindowProxy::ScrollArea(sint32 dx, sint32 dy) {
	if (mhwnd && (dx || dy))
		::ScrollWindowEx(mhwnd, dx, dy, nullptr, nullptr, nullptr, nullptr, SW_ERASE | SW_INVALIDATE);
}

void ATUINativeWindowProxy::SetCapture() {
	if (mhwnd)
		::SetCapture(mhwnd);
}

void ATUINativeWindowProxy::ReleaseCapture() {
	if (mhwnd && ::GetCapture() == mhwnd)
		::ReleaseCapture();
}

VDZHMENU ATUINativeWindowProxy::GetAttachedMenu() const {
	if (!mhwnd)
		return nullptr;

	return ::GetMenu(mhwnd);
}

