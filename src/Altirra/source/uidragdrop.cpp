//	Altirra - Atari 800/800XL/5200 emulator
//	Copyright (C) 2009-2010 Avery Lee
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
#define INITGUID
#define STRICT_TYPED_ITEMIDS
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlguid.h>

#pragma warning(push)
#pragma warning(disable: 4768)		// ShlObj.h(1065): warning C4768: __declspec attributes before linkage specification are ignored
#pragma warning(disable: 4091)		// shlobj.h(1151): warning C4091: 'typedef ': ignored on left of 'tagGPFIDL_FLAGS' when no variable is declared
#include <shlobj.h>
#pragma warning(pop)

#include <vd2/system/atomic.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>
#include <vd2/system/strutil.h>
#include <vd2/system/vdstl.h>
#include <vd2/system/w32assist.h>
#include <at/atcore/media.h>
#include <at/atcore/vfs.h>
#include <at/atcore/logging.h>
#include <at/atio/image.h>
#include <at/atnativeui/dragdrop.h>
#include <at/atui/uimanager.h>
#include <at/atui/uidragdrop.h>
#include "simulator.h"
#include "devicemanager.h"
#include "disk.h"
#include "resource.h"
#include "uidragdrop.h"
#include "uiqueue.h"

extern HWND g_hwnd;
extern ATSimulator g_sim;
extern ATUIManager g_ATUIManager;

extern void DoLoad(VDGUIHandle h, const wchar_t *path, const ATMediaWriteMode *writeMode, int cartmapper, ATImageType loadType = kATImageType_None, bool *suppressColdReset = NULL, int loadIndex = -1, bool autoProfile = false);
extern void DoLoadStream(VDGUIHandle h, const wchar_t *origPath, const wchar_t *imageName, IVDRandomAccessStream& stream, const ATMediaWriteMode *writeMode, int cartmapper, ATImageType loadType = kATImageType_None, bool *suppressColdReset = NULL, int loadIndex = -1);
extern void DoBootWithConfirm(const wchar_t *path, const ATMediaWriteMode *writeMode, int cartmapper);
extern void DoBootStreamWithConfirm(const wchar_t *origPath, const wchar_t *imageName, IVDRandomAccessStream& stream, const ATMediaWriteMode *writeMode, int cartmapper);
void ATUIPaste(VDStringSpanA);

ATLogChannel g_ATLCHostDragDrop(false, false, "HOSTDRAGDROP", "Host drag-and-drop UI operations");

namespace {
	HWND g_ATDropSubTargetWindow;
	ATUIManager *g_pATDropSubTargetMgr;

	ATUIDragModifiers ATUIConvertDragModifiersFromNative(DWORD nativeModifiers) {
		ATUIDragModifiers modifiers {};

		if (nativeModifiers & MK_CONTROL)
			modifiers |= ATUIDragModifiers::Control;

		if (nativeModifiers & MK_ALT)
			modifiers |= ATUIDragModifiers::Alt;

		if (nativeModifiers & MK_SHIFT)
			modifiers |= ATUIDragModifiers::Shift;

		if (nativeModifiers & MK_LBUTTON)
			modifiers |= ATUIDragModifiers::LButton;

		if (nativeModifiers & MK_MBUTTON)
			modifiers |= ATUIDragModifiers::MButton;

		if (nativeModifiers & MK_RBUTTON)
			modifiers |= ATUIDragModifiers::RButton;

		return modifiers;
	}
}

///////////////////////////////////////////////////////////////////////////////

void ATReadCOMStreamIntoMemory(vdfastvector<char>& data, IStream *stream) {
	char buf[65536];

	for(;;) {
		ULONG actual;
		HRESULT hr = stream->Read(buf, sizeof buf, &actual);

		if (FAILED(hr))
			throw MyError("An error was encountered while reading from the input stream.");

		if (hr != S_OK && hr != S_FALSE)
			break;
		
		// The!Cart images can reach 128MB... sheesh.
		if (129*1024*1024 - data.size() < actual)
			throw MyError("The dragged file is too large to load (>128MB).");

		data.insert(data.end(), buf, buf + actual);

		if (actual < sizeof buf || hr == S_FALSE)
			break;
	}
}

void ATReadCOMBufferIntoMemory(vdfastvector<char>& data, HGLOBAL hglobal, uint32 knownSize) {
	size_t size = GlobalSize(hglobal);

	// the global buffer may be a bit big, so truncate it if we know the real
	// size
	if (knownSize && knownSize > size)
		size = knownSize;

	data.resize(size);

	// lock the memory block
	void *src = GlobalLock(hglobal);
	if (src) {
		memcpy(data.data(), src, size);
		GlobalUnlock(hglobal);
	}
}

///////////////////////////////////////////////////////////////////////////////

class ATUIWrappedDataObject final : public vdrefcounted<IATUIDragDropObject> {
public:
	ATUIWrappedDataObject(IDataObject *obj) : mpObject(obj) {}

	void *AsInterface(uint32 iid) override;

	void Shutdown();

	void *GetNativeObject() const override { return mpObject; }

	void ClearDropDescription() override;
	void SetDropDescription(ATUIDropIconType type, const wchar_t *templateStr, const wchar_t *insertStr) override;

	uint32 GetFilePathCount() const override;
	bool GetFilePath(VDStringW& path) const override;

private:
	vdrefptr<IDataObject> mpObject;
};

void *ATUIWrappedDataObject::AsInterface(uint32 iid) {
	return nullptr;
}

void ATUIWrappedDataObject::Shutdown() {
	mpObject = nullptr;
}

void ATUIWrappedDataObject::ClearDropDescription() {
	ATUIClearDropDescriptionW32(mpObject);
}

void ATUIWrappedDataObject::SetDropDescription(ATUIDropIconType type, const wchar_t *templateStr, const wchar_t *insertStr) {
	DROPIMAGETYPE nativeType = DROPIMAGE_INVALID;

	switch(type) {
		case ATUIDropIconType::Default:			nativeType = DROPIMAGE_INVALID; break;
		case ATUIDropIconType::NotPossible:		nativeType = DROPIMAGE_NONE; break;
		case ATUIDropIconType::None:			nativeType = DROPIMAGE_NOIMAGE; break;
		case ATUIDropIconType::Move:			nativeType = DROPIMAGE_MOVE; break;
		case ATUIDropIconType::Copy:			nativeType = DROPIMAGE_COPY; break;
		case ATUIDropIconType::Link:			nativeType = DROPIMAGE_LINK; break;
		case ATUIDropIconType::Label:			nativeType = DROPIMAGE_LABEL; break;
		case ATUIDropIconType::Warning:			nativeType = DROPIMAGE_WARNING; break;
	}

	ATUISetDropDescriptionW32(mpObject, nativeType, templateStr, insertStr);
}

uint32 ATUIWrappedDataObject::GetFilePathCount() const {
	ATAutoStgMediumW32 medium;
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = NULL;

	FORMATETC etc {};
	etc.cfFormat = CF_HDROP;
	etc.dwAspect = DVASPECT_CONTENT;
	etc.lindex = -1;
	etc.ptd = NULL;
	etc.tymed = TYMED_HGLOBAL;

	HRESULT hr = mpObject->GetData(&etc, &medium);

	// Note that we get S_FALSE if the format is not supported.
	if (hr != S_OK)
		return 0;

	HDROP hdrop = (HDROP)medium.hGlobal;

	return DragQueryFileW(hdrop, 0xFFFFFFFFU, nullptr, 0);
}

bool ATUIWrappedDataObject::GetFilePath(VDStringW& path) const {
	ATAutoStgMediumW32 medium;
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = NULL;

	FORMATETC etc {};
	etc.cfFormat = CF_HDROP;
	etc.dwAspect = DVASPECT_CONTENT;
	etc.lindex = -1;
	etc.ptd = NULL;
	etc.tymed = TYMED_HGLOBAL;

	HRESULT hr = mpObject->GetData(&etc, &medium);

	// Note that we get S_FALSE if the format is not supported.
	path.clear();

	if (hr != S_OK)
		return false;

	HDROP hdrop = (HDROP)medium.hGlobal;

	UINT len = DragQueryFileW(hdrop, 0, nullptr, 0);
	if (!len)
		return false;

	vdfastvector<WCHAR> buf(len + 1);
	UINT copiedLen = DragQueryFileW(hdrop, 0, buf.data(), buf.size());
	if (!copiedLen)
		return false;

	path.assign(buf.data(), buf.data() + copiedLen);
	return true;
}

///////////////////////////////////////////////////////////////////////////////

bool ATUICanDropFiles(IDataObject *pDataObj) {
	if (!pDataObj)
		return false;

	const auto& formats = ATUIInitDragDropFormatsW32();

	// Check for formats we can use to extract a stream or a filename. We
	// support HDROP for direct files, and file descriptors for streams.
	//
	// We don't allow shell ID lists here even though we have a case for it,
	// since that is only added support to persist the direct path into a
	// .zip file if it's one that we support. The other reason is to avoid
	// Explorer's dodgy 7z/rar support in zipfldr.dll, which doesn't support
	// any useful interfaces for getting file data -- the only format it
	// supports is a shell ID list, and its IShellFolder interface doesn't
	// allow getting an IStream even though it sets SFGAO_STREAM on the entries.
	FORMATETC etc;
	etc.cfFormat = CF_HDROP;
	etc.dwAspect = DVASPECT_CONTENT;
	etc.lindex = -1;
	etc.ptd = NULL;
	etc.tymed = TYMED_HGLOBAL;

	HRESULT hr = pDataObj->QueryGetData(&etc);

	// Note that we get S_FALSE if the format is not supported.
	if (hr == S_OK)
		return true;

	etc.cfFormat = formats.mDescriptorA;
	etc.lindex = -1;
	etc.tymed = TYMED_HGLOBAL;

	hr = pDataObj->QueryGetData(&etc);

	if (hr != S_OK) {
		etc.cfFormat = formats.mDescriptorW;

		hr = pDataObj->QueryGetData(&etc);
	}

	if (hr == S_OK) {
		etc.lindex = 0;
		etc.cfFormat = formats.mContents;

		hr = pDataObj->QueryGetData(&etc);

		if (hr == S_OK) {
			return true;
		}
	}

	return false;
}

bool ATUICanDropFiles(IATUIDragDropObject *obj) {
	if (!obj)
		return false;

	return ATUICanDropFiles(static_cast<IDataObject *>(obj->GetNativeObject()));
}

namespace {
	bool AskForDropTarget(POINTL pt, ATImageType& loadType, int& loadIndex, bool& doBoot) {
		doBoot = false;
		loadIndex = -1;
		loadType = kATImageType_None;

		HMENU hmenu = LoadMenu(VDGetLocalModuleHandleW32(), MAKEINTRESOURCE(IDR_DRAGDROP_MENU));
		if (!hmenu)
			return false;

		HMENU hmenu2 = GetSubMenu(hmenu, 0);
		if (!hmenu2) {
			DestroyMenu(hmenu);
			return false;
		}

		static const UINT kDiskImageIds[]={
			ID_MOUNTIMAGE_D1,
			ID_MOUNTIMAGE_D2,
			ID_MOUNTIMAGE_D3,
			ID_MOUNTIMAGE_D4,
		};

		for(uint32 i=0; i<(uint32)vdcountof(kDiskImageIds); ++i) {
			ATDiskInterface& diskIf = g_sim.GetDiskInterface(i);

			VDStringW s = VDGetMenuItemTextByCommandW32(hmenu2, kDiskImageIds[i]);

			if (diskIf.IsDiskLoaded())
				s.append_sprintf(L" [%ls]", diskIf.GetPath());
			else
				s += L" (empty)";

			VDSetMenuItemTextByCommandW32(hmenu2, kDiskImageIds[i], s.c_str());
		}

		UINT id = TrackPopupMenu(hmenu2, TPM_RETURNCMD, pt.x, pt.y, 0, g_hwnd, NULL);

		DestroyMenu(hmenu);

		if (!id)
			return false;

		switch(id) {
			case ID_DRAGDROP_BOOTIMAGE:
				doBoot = true;
				break;

			case ID_MOUNTIMAGE_D1:
				loadType = kATImageType_Disk;
				loadIndex = 0;
				break;

			case ID_MOUNTIMAGE_D2:
				loadType = kATImageType_Disk;
				loadIndex = 1;
				break;

			case ID_MOUNTIMAGE_D3:
				loadType = kATImageType_Disk;
				loadIndex = 2;
				break;

			case ID_MOUNTIMAGE_D4:
				loadType = kATImageType_Disk;
				loadIndex = 3;
				break;

			case ID_MOUNTIMAGE_CARTRIDGE:
				loadType = kATImageType_Cartridge;
				loadIndex = 0;
				break;
		}

		return true;
	}
}

void ATUIDropFiles2(POINTL pt, ATUIDropFilesTarget target, IDataObject *pDataObj);

void ATUIDropFiles(POINTL pt, ATUIDropFilesTarget target, IDataObject *pDataObj) {
	try {
		ATUIDropFiles2(pt, target, pDataObj);
	} catch(MyError e) {
		ATUIPushStep(
			[e2 = VDException(std::move(e))] {
				throw e2;
			}
		);
	}
}

void ATUIDropFiles2(POINTL pt, ATUIDropFilesTarget target, IDataObject *pDataObj) {
	const auto& formats = ATUIInitDragDropFormatsW32();
	bool coldBoot = false;
	bool useContextMenu = false;

	int loadIndex = -1;
	ATImageType loadType = kATImageType_None;

	switch(target) {
		default:
		case ATUIDropFilesTarget::BootImage:
			coldBoot = true;
			break;

		case ATUIDropFilesTarget::MountImage:
			break;

		case ATUIDropFilesTarget::MountCart:
			loadType = kATImageType_Cartridge;
			break;

		case ATUIDropFilesTarget::MountDisk1:
		case ATUIDropFilesTarget::MountDisk2:
		case ATUIDropFilesTarget::MountDisk3:
		case ATUIDropFilesTarget::MountDisk4:
			loadType = kATImageType_Disk;
			loadIndex = (int)target - (int)ATUIDropFilesTarget::MountDisk1;
			break;

		case ATUIDropFilesTarget::PasteFilePath:
			{
				vdrefptr wrappedObj { new ATUIWrappedDataObject(pDataObj) };

				if (VDStringW path; wrappedObj->GetFilePath(path)) {
					VDStringA cioPath;
					for(IATDeviceNativePathMapping *iface : g_sim.GetDeviceManager()->GetInterfaces<IATDeviceNativePathMapping>(false, false, false)) {
						if (iface->MapNativePathToCIOPath(cioPath, path.c_str())) {
							ATUIPaste(cioPath);
							return;
						}
					}
					break;
				}
			}
			return;

		case ATUIDropFilesTarget::UseContextMenu:
			useContextMenu = true;
			break;
	}

	if (coldBoot)
		SetForegroundWindow(g_hwnd);

	FORMATETC etc {};
	etc.cfFormat = formats.mShellIdList;
	etc.dwAspect = DVASPECT_CONTENT;
	etc.lindex = -1;
	etc.ptd = NULL;
	etc.tymed = TYMED_HGLOBAL;

	ATAutoStgMediumW32 medium;
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = NULL;

	HRESULT hr = pDataObj->GetData(&etc, &medium);
	g_ATLCHostDragDrop("GetData(SHIDL) hr=%08X\n", hr);
	if (hr == S_OK) {
		VDStringW vfsPath;

		if (ATUIGetVFSPathFromShellIDListW32(medium.hGlobal, vfsPath)) {
			vdrefptr<ATVFSFileView> view;

			try {
				// try to open the .zip file via VFS -- if it fails, we bail silently and fall
				// through to file/stream based path
				ATVFSOpenFileView(vfsPath.c_str(), false, ~view);
			} catch(const VDException&) {
				// Eat VFS open errors. We assume that it's something like a .zip we can't handle,
				// and fall through.
			}

			if (view) {
				if (!useContextMenu || AskForDropTarget(pt, loadType, loadIndex, coldBoot)) {
					if (coldBoot)
						DoBootStreamWithConfirm(vfsPath.c_str(), view->GetFileName(), view->GetStream(), nullptr, 0);
					else
						DoLoadStream((VDGUIHandle)g_hwnd, vfsPath.c_str(), view->GetFileName(), view->GetStream(), nullptr, 0, loadType, NULL, loadIndex);
				}

				return;
			}
		}
	}

	medium.Clear();
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = NULL;

	etc.cfFormat = CF_HDROP;
	etc.dwAspect = DVASPECT_CONTENT;
	etc.lindex = -1;
	etc.ptd = NULL;
	etc.tymed = TYMED_HGLOBAL;

	hr = pDataObj->GetData(&etc, &medium);
	g_ATLCHostDragDrop("GetData(HDROP) hr=%08X\n", hr);

	if (hr == S_OK) {
		if (useContextMenu) {
			if (!AskForDropTarget(pt, loadType, loadIndex, coldBoot))
				return;
		}

		HDROP hdrop = (HDROP)medium.hGlobal;

		UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, NULL, 0);

		if (count) {
			UINT len = DragQueryFileW(hdrop, 0, NULL, 0);

			vdfastvector<wchar_t> buf(len+1, 0);
			if (DragQueryFileW(hdrop, 0, buf.data(), len+1)) {
				if (coldBoot)
					DoBootWithConfirm(buf.data(), nullptr, 0);
				else
					DoLoad((VDGUIHandle)g_hwnd, buf.data(), nullptr, 0, loadType, NULL, loadIndex);
			}
		}
	} else {
		// Okay, that can't get an HDROP. Let's see if we can get a file contents stream.
		etc.cfFormat = formats.mDescriptorW;
		etc.dwAspect = DVASPECT_CONTENT;
		etc.lindex = -1;
		etc.ptd = NULL;
		etc.tymed = TYMED_HGLOBAL;

		medium.Clear();
		medium.tymed = TYMED_HGLOBAL;
		medium.hGlobal = NULL;

		hr = pDataObj->GetData(&etc, &medium);
		g_ATLCHostDragDrop("GetData(DESCW) hr=%08X\n", hr);

		bool foundFile = false;
		FILEDESCRIPTORW fd;

		if (hr == S_OK) {
			HGLOBAL hgDesc = (HGLOBAL)medium.hGlobal;

			FILEGROUPDESCRIPTORW *groupDesc = (FILEGROUPDESCRIPTORW *)GlobalLock(hgDesc);
			if (groupDesc) {
				if (groupDesc->cItems) {
					fd = groupDesc->fgd[0];
					foundFile = true;
				}

				GlobalUnlock(hgDesc);
			}
		} else {
			etc.cfFormat = formats.mDescriptorA;

			medium.Clear();
			medium.tymed = TYMED_HGLOBAL;
			medium.hGlobal = NULL;

			g_ATLCHostDragDrop("GetData(DESCA) hr=%08X\n", hr);
			hr = pDataObj->GetData(&etc, &medium);

			if (hr == S_OK) {
				HGLOBAL hgDesc = (HGLOBAL)medium.hGlobal;

				FILEGROUPDESCRIPTORA *groupDesc = (FILEGROUPDESCRIPTORA *)GlobalLock(hgDesc);
				if (groupDesc) {
					if (groupDesc->cItems) {
						const FILEDESCRIPTORA& fda = groupDesc->fgd[0];

						fd.dwFlags = fda.dwFlags;
						fd.clsid = fda.clsid;
						fd.sizel = fda.sizel;
						fd.pointl = fda.pointl;
						fd.dwFileAttributes = fda.dwFileAttributes;
						fd.ftCreationTime = fda.ftCreationTime;
						fd.ftLastAccessTime = fda.ftLastAccessTime;
						fd.ftLastWriteTime = fda.ftLastWriteTime;
						fd.nFileSizeHigh = fda.nFileSizeHigh;
						fd.nFileSizeLow = fda.nFileSizeLow;

						fd.cFileName[0] = 0;
						VDTextAToW(fd.cFileName, vdcountof(fd.cFileName), fda.cFileName);
						fd.cFileName[vdcountof(fd.cFileName) - 1] = 0;

						foundFile = true;
					}

					GlobalUnlock(hgDesc);
				}
			}
		}

		medium.Clear();

		if (foundFile) {
			uint32 knownSize = 0;

			if (fd.dwFlags & FD_FILESIZE) {
				// The!Cart images can reach 128MB... sheesh.
				if (fd.nFileSizeHigh || fd.nFileSizeLow > 129*1024*1024)
					throw MyError("The dragged file is too large to load (>128MB).");

				knownSize = fd.nFileSizeLow;
			}

			etc.cfFormat = formats.mContents;
			etc.dwAspect = DVASPECT_CONTENT;
			etc.lindex = 0;
			etc.ptd = NULL;
			etc.tymed = TYMED_ISTREAM | TYMED_HGLOBAL;

			medium.tymed = TYMED_ISTREAM;

			hr = pDataObj->GetData(&etc, &medium);

			if (hr == S_OK) {
				if (useContextMenu) {
					if (!AskForDropTarget(pt, loadType, loadIndex, coldBoot))
						return;
				}

				vdfastvector<char> data;

				data.reserve(knownSize);

				if (medium.tymed == TYMED_ISTREAM)
					ATReadCOMStreamIntoMemory(data, medium.pstm);
				else if (medium.tymed == TYMED_HGLOBAL)
					ATReadCOMBufferIntoMemory(data, medium.hGlobal, knownSize);

				VDMemoryStream memstream(data.data(), (uint32)data.size());

				if (coldBoot)
					DoBootStreamWithConfirm(nullptr, fd.cFileName, memstream, nullptr, 0);
				else
					DoLoadStream((VDGUIHandle)g_hwnd, nullptr, fd.cFileName, memstream, nullptr, 0, loadType, NULL, loadIndex);
			}
		}
	}
}

void ATUIDropFiles(const vdpoint32& pt, ATUIDropFilesTarget target, IATUIDragDropObject *obj) {
	if (!obj) {
		g_ATLCHostDragDrop("Skipping, no data object\n");
	}

	if (!obj || !g_ATDropSubTargetWindow)
		return;

	POINT pt2 { pt.x, pt.y };

	ClientToScreen(g_ATDropSubTargetWindow, &pt2);

	g_ATLCHostDragDrop("Processing drag drop\n");

	return ATUIDropFiles(POINTL { pt2.x, pt2.y }, target, (IDataObject *)obj->GetNativeObject());
}

///////////////////////////////////////////////////////////////////////////////

class ATUIDragDropHandler final : public IDropTarget {
public:
	ATUIDragDropHandler(HWND hwnd);

	virtual ULONG STDMETHODCALLTYPE AddRef();
	virtual ULONG STDMETHODCALLTYPE Release();
	virtual HRESULT STDMETHODCALLTYPE QueryInterface(const IID& riid, void **ppvObject);
    virtual HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect);
    virtual HRESULT STDMETHODCALLTYPE DragOver(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect);
    virtual HRESULT STDMETHODCALLTYPE DragLeave();
    virtual HRESULT STDMETHODCALLTYPE Drop(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect);

protected:
	void SetDropEffect(ATUIDragEffect effect);
	void SetDropEffect(DWORD grfKeyState);

	IATUIDragDropObject *WrapDataObject(IDataObject *obj);

	VDAtomicInt mRefCount;
	DWORD mDropEffect;
	bool mbOpenContextMenu;
	HWND mhwnd;

	vdrefptr<IDropTargetHelper> mpDropTargetHelper;
	vdrefptr<ATUIWrappedDataObject> mpWrappedDataObject;
};

///////////////////////////////////////////////////////////////////////////////

ATUIDragDropHandler::ATUIDragDropHandler(HWND hwnd)
	: mRefCount(0)
	, mDropEffect(DROPEFFECT_NONE)
	, mhwnd(hwnd)
{
}

ULONG STDMETHODCALLTYPE ATUIDragDropHandler::AddRef() {
	return ++mRefCount;
}

ULONG STDMETHODCALLTYPE ATUIDragDropHandler::Release() {
	ULONG rc = --mRefCount;

	if (!rc)
		delete this;

	return rc;
}

HRESULT STDMETHODCALLTYPE ATUIDragDropHandler::QueryInterface(const IID& riid, void **ppvObject) {
	if (!ppvObject)
		return E_POINTER;

	if (riid == IID_IUnknown) {
		*ppvObject = static_cast<IUnknown *>(this);
		AddRef();
		return S_OK;
	} else if (riid == IID_IDropTarget) {
		*ppvObject = static_cast<IDropTarget *>(this);
		AddRef();
		return S_OK;
	}

	*ppvObject = NULL;
	return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE ATUIDragDropHandler::DragEnter(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) {
	mDropEffect = DROPEFFECT_NONE;

	if (GetWindowLong(mhwnd, GWL_STYLE) & WS_DISABLED) {
		*pdwEffect = mDropEffect;
		return S_OK;
	}
	
	if (g_ATLCHostDragDrop.IsEnabled()) {
		g_ATLCHostDragDrop("DragEnter begin (%p)\n", mpWrappedDataObject.get());

		vdrefptr<IEnumFORMATETC> enumFormats;
		if (SUCCEEDED(pDataObj->EnumFormatEtc(DATADIR_GET, ~enumFormats))) {
			for(;;) {
				FORMATETC formatEtc {};
				ULONG fetched = 0;
				if (S_OK != enumFormats->Next(1, &formatEtc, &fetched)
					|| !fetched)
				{
					break;
				}

				const char *formatStr = "?";
				VDStringA formatBuf;

				switch(formatEtc.cfFormat) {
					case CF_TEXT:			formatStr = "text"; break;
					case CF_BITMAP:			formatStr = "bitmap"; break;
					case CF_METAFILEPICT:	formatStr = "metafile pict"; break;
					case CF_SYLK:			formatStr = "symlink"; break;
					case CF_DIF:			formatStr = "DIF"; break;
					case CF_TIFF:			formatStr = "TIFF"; break;
					case CF_OEMTEXT:		formatStr = "oem text"; break;
					case CF_DIB:			formatStr = "DIB"; break;
					case CF_PALETTE:		formatStr = "HPALETTE"; break;
					case CF_PENDATA:		formatStr = "pen data"; break;
					case CF_RIFF:			formatStr = "RIFF"; break;
					case CF_WAVE:			formatStr = "WAV"; break;
					case CF_UNICODETEXT:	formatStr = "unicode text"; break;
					case CF_ENHMETAFILE:	formatStr = "EMF"; break;
					case CF_HDROP:			formatStr = "HDROP"; break;
					case CF_LOCALE:			formatStr = "LCID"; break;
					case CF_DIBV5:			formatStr = "DIBv5"; break;
					default:
						const auto& formats = ATUIInitDragDropFormatsW32();

						if (formatEtc.cfFormat == formats.mContents)
							formatStr = "file contents";
						else if (formatEtc.cfFormat == formats.mDescriptorA)
							formatStr = "file descriptor (A)";
						else if (formatEtc.cfFormat == formats.mDescriptorW)
							formatStr = "file descriptor (W)";
						else if (formatEtc.cfFormat == formats.mShellIdList)
							formatStr = "shell ID list";
						else if (formatEtc.cfFormat == formats.mDropDescription)
							formatStr = "shell ID list";
						else if (formatEtc.cfFormat == formats.mDragWindow)
							formatStr = "drag window";
						else {
							wchar_t buf[64] {};

							if (GetClipboardFormatNameW(formatEtc.cfFormat, buf, vdcountof(buf))) {
								buf[vdcountof(buf)-1] = 0;
								formatBuf = VDTextWToU8(VDStringSpanW(buf));
								formatStr = formatBuf.c_str();
							}
						}
						break;
				}

				if (formatEtc.cfFormat == CF_BITMAP) formatStr = "bitmap";
				else if (formatEtc.cfFormat == CF_BITMAP) formatStr = "bitmap";

				const char *aspectStr = "?";
				switch(formatEtc.dwAspect) {
					case DVASPECT_CONTENT: aspectStr = "content"; break;
					case DVASPECT_THUMBNAIL: aspectStr = "thumbnail"; break;
					case DVASPECT_ICON: aspectStr = "icon"; break;
					case DVASPECT_DOCPRINT: aspectStr = "print"; break;
					default:
						break;
				}

				const char *tymedStr = "?";
				switch(formatEtc.tymed) {
					case TYMED_HGLOBAL: tymedStr = "HGLOBAL"; break;
					case TYMED_FILE: tymedStr = "file"; break;
					case TYMED_ISTREAM: tymedStr = "IStream"; break;
					case TYMED_ISTORAGE: tymedStr = "IStorage"; break;
					case TYMED_GDI: tymedStr = "HBITMAP"; break;
					case TYMED_MFPICT: tymedStr = "METAFILEPICT"; break;
					case TYMED_ENHMF: tymedStr = "EMF"; break;
					default:
						break;
				}

				g_ATLCHostDragDrop("  Format %04X (%s) | Aspect %u (%s) | Index %d | Medium %u (%s)\n"
					, (unsigned)formatEtc.cfFormat
					, formatStr
					, (unsigned)formatEtc.dwAspect
					, aspectStr
					, (int)formatEtc.lindex
					, (unsigned)formatEtc.tymed
					, tymedStr
				);
			}
		}
	}

	WrapDataObject(nullptr);

	if (g_ATDropSubTargetWindow && !(grfKeyState & MK_RBUTTON)) {
		mbOpenContextMenu = false;

		POINT cpt { pt.x, pt.y };
		if (ScreenToClient(g_ATDropSubTargetWindow, &cpt)) {
			SetDropEffect(g_pATDropSubTargetMgr->OnDragEnter(cpt.x, cpt.y, ATUIConvertDragModifiersFromNative(grfKeyState), WrapDataObject(pDataObj)));
		}
	} else {
		if (g_pATDropSubTargetMgr)
			g_pATDropSubTargetMgr->OnDragLeave();

		if (ATUICanDropFiles(pDataObj))
			SetDropEffect(grfKeyState);
	}

	if (!mpDropTargetHelper) {
		CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC, IID_IDropTargetHelper, (void **)~mpDropTargetHelper);

		if (mpDropTargetHelper) {
			POINT pt2 { pt.x, pt.y };
			mpDropTargetHelper->DragEnter(nullptr, pDataObj, &pt2, mDropEffect);
		}
	}

	g_ATLCHostDragDrop("DragEnter end\n");

	*pdwEffect = mDropEffect;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE ATUIDragDropHandler::DragOver(DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) {
	g_ATLCHostDragDrop("DragOver begin (%d, %d)\n", pt.x, pt.y);

	if (g_ATDropSubTargetWindow && !(grfKeyState & MK_RBUTTON) && mpWrappedDataObject) {
		mDropEffect = DROPEFFECT_NONE;
		mbOpenContextMenu = false;

		POINT cpt { pt.x, pt.y };
		if (ScreenToClient(g_ATDropSubTargetWindow, &cpt)) {
			SetDropEffect(g_pATDropSubTargetMgr->OnDragOver(cpt.x, cpt.y, ATUIConvertDragModifiersFromNative(grfKeyState)));
		}
	} else {
		if (g_pATDropSubTargetMgr)
			g_pATDropSubTargetMgr->OnDragLeave();

		if (mDropEffect != DROPEFFECT_NONE)
			SetDropEffect(grfKeyState);
	}

	if (mpDropTargetHelper) {
		POINT pt2 { pt.x, pt.y };
		mpDropTargetHelper->DragOver(&pt2, mDropEffect);
	}

	g_ATLCHostDragDrop("DragOver end\n");

	*pdwEffect = mDropEffect;
	return S_OK;
}

HRESULT STDMETHODCALLTYPE ATUIDragDropHandler::DragLeave() {
	g_ATLCHostDragDrop("DragLeave begin\n");

	if (mpDropTargetHelper) {
		mpDropTargetHelper->DragLeave();
		mpDropTargetHelper = nullptr;
	}

	if (g_ATDropSubTargetWindow)
		g_pATDropSubTargetMgr->OnDragLeave();

	if (mpWrappedDataObject) {
		mpWrappedDataObject->ClearDropDescription();
		mpWrappedDataObject->Shutdown();
		mpWrappedDataObject = nullptr;
	}

	g_ATLCHostDragDrop("DragLeave end\n");
	return S_OK;
}

HRESULT STDMETHODCALLTYPE ATUIDragDropHandler::Drop(IDataObject *pDataObj, DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) {
	g_ATLCHostDragDrop("Drop begin\n");

	if (mpWrappedDataObject) {
		mpWrappedDataObject->ClearDropDescription();
		mpWrappedDataObject->Shutdown();
		mpWrappedDataObject = nullptr;
	}

	if (!(GetWindowLong(mhwnd, GWL_STYLE) & WS_DISABLED)) {
		if (g_ATDropSubTargetWindow && !mbOpenContextMenu) {
			mDropEffect = DROPEFFECT_NONE;

			POINT cpt { pt.x, pt.y };
			if (ScreenToClient(g_ATDropSubTargetWindow, &cpt)) {
				g_ATLCHostDragDrop("OnDragDrop(%d, %d)\n", cpt.x, cpt.y);
				SetDropEffect(g_pATDropSubTargetMgr->OnDragDrop(cpt.x, cpt.y, ATUIConvertDragModifiersFromNative(grfKeyState), WrapDataObject(pDataObj)));
			}
		} else {
			if (g_pATDropSubTargetMgr)
				g_pATDropSubTargetMgr->OnDragLeave();

			if (mbOpenContextMenu) {
				ATUIDropFiles(pt, ATUIDropFilesTarget::UseContextMenu, pDataObj);
			} else if (grfKeyState & MK_SHIFT) {
				ATUIDropFiles(pt, ATUIDropFilesTarget::MountImage, pDataObj);
			} else {
				ATUIDropFiles(pt, ATUIDropFilesTarget::BootImage, pDataObj);
			}

			mDropEffect = DROPEFFECT_COPY;
		}

		*pdwEffect = mDropEffect;

		if (mpDropTargetHelper) {
			POINT pt2 { pt.x, pt.y };
			mpDropTargetHelper->Drop(pDataObj, &pt2, mDropEffect);
		}
	}

	mpDropTargetHelper = nullptr;

	g_ATLCHostDragDrop("Drop end\n");

	return S_OK;
}

void ATUIDragDropHandler::SetDropEffect(ATUIDragEffect effect) {
	switch(effect) {
		default:
		case ATUIDragEffect::None:
			mDropEffect = DROPEFFECT_NONE;
			break;

		case ATUIDragEffect::Copy:
			mDropEffect = DROPEFFECT_COPY;
			break;

		case ATUIDragEffect::Move:
			mDropEffect = DROPEFFECT_MOVE;
			break;

		case ATUIDragEffect::Link:
			mDropEffect = DROPEFFECT_LINK;
			break;
	}
}

void ATUIDragDropHandler::SetDropEffect(DWORD grfKeyState) {
	mDropEffect = DROPEFFECT_NONE;
	mbOpenContextMenu = false;

	if (grfKeyState & MK_RBUTTON) {
		mDropEffect = DROPEFFECT_COPY;
		mbOpenContextMenu = true;
	} else if (grfKeyState & MK_SHIFT)
		mDropEffect = DROPEFFECT_COPY;
	else
		mDropEffect = DROPEFFECT_COPY;
}

IATUIDragDropObject *ATUIDragDropHandler::WrapDataObject(IDataObject *obj) {
	if (obj) {
		if (!mpWrappedDataObject || mpWrappedDataObject->GetNativeObject() != obj)
			mpWrappedDataObject = new ATUIWrappedDataObject(obj);
	} else {
		if (mpWrappedDataObject) {
			mpWrappedDataObject->ClearDropDescription();
			mpWrappedDataObject->Shutdown();
			mpWrappedDataObject = nullptr;
		}
	}

	return mpWrappedDataObject;
}


///////////////////////////////////////////////////////////////////////////

void ATUIRegisterDragDropHandler(VDGUIHandle h) {
	RegisterDragDrop((HWND)h, vdrefptr<IDropTarget>(new ATUIDragDropHandler((HWND)h)));
}

void ATUIRevokeDragDropHandler(VDGUIHandle h) {
	RevokeDragDrop((HWND)h);
}

void ATUISetDragDropSubTarget(VDGUIHandle h, ATUIManager *mgr) {
	g_ATDropSubTargetWindow = (HWND)h;
	g_pATDropSubTargetMgr = mgr;
}
