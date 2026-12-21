//	AltirraSDL - Game Library Art Cache
//	LRU texture cache for game-art images in the Game Browser grid view.

#include <stdafx.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <SDL3/SDL.h>
#include <imgui.h>

#ifndef ALTIRRA_NO_SDL3_IMAGE
#include <SDL3_image/SDL_image.h>
#endif

#include <vd2/system/vdtypes.h>
#include <vd2/system/VDString.h>
#include <vd2/system/text.h>
#include <vd2/system/file.h>
#include <vd2/system/refcount.h>
#include <vd2/system/zip.h>
#include <vd2/vdjson/jsonreader.h>
#include <vd2/vdjson/jsonvalue.h>
#include <at/atcore/vfs.h>
#include <at/atcore/md5.h>

#include "display_backend.h"
#include "gl_helpers.h"
#include "gtia.h"

#include "game_library_art.h"

extern SDL_Window *g_pWindow;
extern IDisplayBackend *ATUIGetDisplayBackend();

// =========================================================================
// Image loading (background thread)
// =========================================================================

static SDL_Surface *LoadImageFromFilesystem(const VDStringW &path) {
#ifndef ALTIRRA_NO_SDL3_IMAGE
	VDStringA u8 = VDTextWToU8(path);
	SDL_IOStream *io = SDL_IOFromFile(u8.c_str(), "rb");
	if (!io)
		return nullptr;

	SDL_Surface *surf = IMG_Load_IO(io, true);
	if (!surf)
		return nullptr;

	SDL_Surface *conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_BGRA32);
	SDL_DestroySurface(surf);
	return conv;
#else
	return nullptr;
#endif
}

static SDL_Surface *LoadImageFromVFS(const VDStringW &vfsPath) {
#ifndef ALTIRRA_NO_SDL3_IMAGE
	try {
		vdrefptr<ATVFSFileView> view;
		ATVFSOpenFileView(vfsPath.c_str(), false, ~view);
		if (!view)
			return nullptr;

		IVDRandomAccessStream &stream = view->GetStream();

		sint64 len = stream.Length();
		if (len <= 0 || len > 64 * 1024 * 1024)
			return nullptr;

		stream.Seek(0);
		std::vector<uint8_t> buf((size_t)len);
		stream.Read(buf.data(), (sint32)len);

		SDL_IOStream *io = SDL_IOFromConstMem(buf.data(), buf.size());
		if (!io)
			return nullptr;

		SDL_Surface *surf = IMG_Load_IO(io, true);
		if (!surf)
			return nullptr;

		SDL_Surface *conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_BGRA32);
		SDL_DestroySurface(surf);
		return conv;
	} catch (...) {
		return nullptr;
	}
#else
	return nullptr;
#endif
}

static bool IsVFSPath(const VDStringW &path) {
	// VFS paths contain "://" (zip://, gz://, etc.)
	const wchar_t *s = path.c_str();
	for (const wchar_t *p = s; *p; ++p) {
		if (p[0] == L':' && p[1] == L'/' && p[2] == L'/')
			return true;
	}
	return false;
}

static SDL_Surface *LoadArtImage(const VDStringW &artPath) {
	if (artPath.empty())
		return nullptr;

	if (IsVFSPath(artPath))
		return LoadImageFromVFS(artPath);
	else
		return LoadImageFromFilesystem(artPath);
}

// Scale down a surface to fit within maxW x maxH, preserving aspect ratio.
// Returns a new surface (caller must free) or nullptr on error.
static SDL_Surface *ScaleDown(SDL_Surface *src, int maxW, int maxH) {
	if (!src || src->w <= 0 || src->h <= 0)
		return nullptr;

	if (src->w <= maxW && src->h <= maxH)
		return nullptr;

	float scaleX = (float)maxW / (float)src->w;
	float scaleY = (float)maxH / (float)src->h;
	float scale = (scaleX < scaleY) ? scaleX : scaleY;

	int dstW = (int)(src->w * scale);
	int dstH = (int)(src->h * scale);
	if (dstW < 1) dstW = 1;
	if (dstH < 1) dstH = 1;

	SDL_Surface *dst = SDL_CreateSurface(dstW, dstH, src->format);
	if (!dst)
		return nullptr;

	if (!SDL_BlitSurfaceScaled(src, nullptr, dst, nullptr, SDL_SCALEMODE_LINEAR)) {
		SDL_DestroySurface(dst);
		return nullptr;
	}

	return dst;
}

#ifndef ALTIRRA_NO_SDL3_IMAGE
static vdfastvector<uint8> ReadCheckpointMember(VDZipArchive &zip,
	const char *name, uint64 limit)
{
	const sint32 index = zip.FindFile(name);
	if (index < 0)
		return {};
	const uint64 size = zip.GetFileInfo(index).mUncompressedSize;
	if (!size || size > limit)
		return {};

	vdfastvector<uint8> bytes(static_cast<size_t>(size));
	vdautoptr stream(zip.OpenDecodedStream(index));
	stream->EnableCRC();
	stream->Read(bytes.data(), static_cast<sint32>(size));
	stream->VerifyCRC();
	return bytes;
}

static double ReadCheckpointPixelAspect(const vdfastvector<uint8> &info,
	const SDL_Surface &image)
{
	VDJSONDocument doc;
	VDJSONReader reader;
	if (info.empty() || !reader.Parse(info.data(), info.size(), doc))
		return 1.0;

	const auto frame = doc.Root()["objects"][size_t(0)];
	const double par = frame["thumbnail_pixel_aspect"].AsDouble();
	if (!(par >= 0.1 && par <= 10.0))
		return 1.0;

	const double scanWidth = frame["thumbnail_x2"].AsDouble()
		- frame["thumbnail_x1"].AsDouble();
	const double scanHeight = frame["thumbnail_y2"].AsDouble()
		- frame["thumbnail_y1"].AsDouble();

	// Older saves with interlace and accelerated scanlines lost a
	// factor of two in their PAR. Only repair the legacy value when
	// the PNG really contains two fields and its width matches GTIA.
	if (image.h == 2 * scanHeight
		&& (image.w == 2 * scanWidth || image.w == 4 * scanWidth)) {
		const double base = par * image.w / (2 * scanWidth);
		if (std::abs(base - ATGTIAEmulator::GetNativePixelAspectRatio(false)) < 0.0001
			|| std::abs(base - ATGTIAEmulator::GetNativePixelAspectRatio(true)) < 0.0001)
			return par * 2;
	}
	return par;
}

// Use the last frame embedded by the core save-state writer. The state
// and its preview then share the same lifetime and on-disk generation.
static SDL_Surface *LoadCheckpointImage(const VDStringW &path) {
	try {
		VDFileStream file(path.c_str(),
			nsVDFile::kRead | nsVDFile::kDenyNone | nsVDFile::kOpenExisting);
		VDZipArchive zip;
		zip.Init(&file);
		const auto png = ReadCheckpointMember(zip, "thumbnail.png", 4 * 1024 * 1024);
		if (png.empty())
			return nullptr;
		const auto info = ReadCheckpointMember(zip, "savestateinfo.json", 64 * 1024);
		file.close();
		SDL_IOStream *io = SDL_IOFromConstMem(png.data(), png.size());
		if (!io)
			return nullptr;
		SDL_Surface *image = IMG_Load_IO(io, true);
		if (!image)
			return nullptr;

		const double par = ReadCheckpointPixelAspect(info, *image);
		const double displayWidth = image->w * par;
		const double scale = std::min({1.0, 320.0 / displayWidth, 240.0 / image->h});
		SDL_Surface *preview = SDL_CreateSurface(
			std::max(1, static_cast<int>(displayWidth * scale + 0.5)),
			std::max(1, static_cast<int>(image->h * scale + 0.5)),
			SDL_PIXELFORMAT_BGRA32);
		if (preview && !SDL_BlitSurfaceScaled(image, nullptr, preview, nullptr,
			SDL_SCALEMODE_NEAREST)) {
			SDL_DestroySurface(preview);
			preview = nullptr;
		}
		SDL_DestroySurface(image);
		return preview;
	} catch (...) {
		return nullptr;
	}
}
#endif

// =========================================================================
// Disk thumbnail cache
// =========================================================================

void GameArtCache::SetCacheDir(const VDStringA &configDir) {
	mThumbDir = configDir;
	if (!mThumbDir.empty() && mThumbDir.back() != '/')
		mThumbDir += '/';
	mThumbDir += "thumbnails";
	SDL_CreateDirectory(mThumbDir.c_str());
}

VDStringA GameArtCache::GetThumbPath(const VDStringW &artPath) const {
	if (mThumbDir.empty())
		return VDStringA();

	VDStringA u8 = VDTextWToU8(artPath);
	ATMD5Digest digest = ATComputeMD5(u8.c_str(), u8.size());

	char hex[33];
	for (int i = 0; i < 16; ++i)
		snprintf(hex + i * 2, 3, "%02x", digest.digest[i]);

	VDStringA path = mThumbDir;
	path += '/';
	path += hex;
	path += ".png";
	return path;
}

SDL_Surface *GameArtCache::LoadCachedThumb(const VDStringA &thumbPath) {
#ifndef ALTIRRA_NO_SDL3_IMAGE
	if (thumbPath.empty())
		return nullptr;

	SDL_IOStream *io = SDL_IOFromFile(thumbPath.c_str(), "rb");
	if (!io)
		return nullptr;

	SDL_Surface *surf = IMG_Load_IO(io, true);
	if (!surf)
		return nullptr;

	SDL_Surface *conv = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_BGRA32);
	SDL_DestroySurface(surf);
	return conv;
#else
	return nullptr;
#endif
}

void GameArtCache::SaveThumb(const VDStringA &thumbPath, SDL_Surface *surf) {
#ifndef ALTIRRA_NO_SDL3_IMAGE
	if (thumbPath.empty() || !surf)
		return;

	SDL_Surface *rgba = SDL_ConvertSurface(surf, SDL_PIXELFORMAT_RGBA32);
	if (!rgba)
		return;

	IMG_SavePNG(rgba, thumbPath.c_str());
	SDL_DestroySurface(rgba);
#endif
}

// =========================================================================
// GameArtCache
// =========================================================================

GameArtCache::GameArtCache() {
#if !defined(__EMSCRIPTEN__)
	mLoaderThread = std::thread([this]() { LoaderThread(); });
#endif
	// WASM: no background thread — ProcessPending drains mLoadQueue
	// cooperatively, a few items per frame.  See ProcessPending.
}

GameArtCache::~GameArtCache() {
	Shutdown();
}

void GameArtCache::Shutdown() {
#if !defined(__EMSCRIPTEN__)
	if (mLoaderThread.joinable()) {
		mShutdownFlag.store(true, std::memory_order_release);
		mLoaderCV.notify_one();
		mLoaderThread.join();
	}
#endif

	Clear();

	std::lock_guard<std::mutex> lock(mQueueMutex);
	for (auto &r : mResultQueue) {
		if (r.mSurface)
			SDL_DestroySurface(r.mSurface);
	}
	mResultQueue.clear();
	mLoadQueue.clear();
}

ImTextureID GameArtCache::GetTexture(const VDStringW &artPath, int *outW, int *outH) {
	return FindOrQueueTexture(artPath, {artPath.c_str(), artPath.size()},
		false, outW, outH, nullptr);
}

ImTextureID GameArtCache::GetCheckpointTexture(const VDStringW &path,
	sint64 modifiedTime, int &width, int &height, bool &loading)
{
	// Slots alternate and are eventually overwritten. Include the
	// modification time so an old load cannot supply a new checkpoint.
	std::wstring key(path.c_str(), path.size());
	key.push_back(L'\0');
	key += std::to_wstring(modifiedTime);
	return FindOrQueueTexture(path, std::move(key), true,
		&width, &height, &loading);
}

ImTextureID GameArtCache::FindOrQueueTexture(const VDStringW &path,
	std::wstring key, bool checkpoint, int *outW, int *outH, bool *loading)
{
	if (loading) *loading = false;
	if (path.empty())
		return (ImTextureID)0;
	auto it = mKeyToIndex.find(key);

	if (it != mKeyToIndex.end()) {
		auto &entry = mEntries[it->second];
		entry.mLastAccessFrame = mFrameCounter;
		if (loading) *loading = entry.mState == EntryState::Loading;
		if (entry.mState == EntryState::Ready) {
			if (outW) *outW = entry.mWidth;
			if (outH) *outH = entry.mHeight;
			return entry.mTexID;
		}
		return (ImTextureID)0;
	}

	// Cache miss: try to make room, but don't evict current-frame entries
	// (their textures may still be referenced in ImGui's draw list)
	if (mEntries.size() >= kMaxCacheSize) {
		EvictOldest();
		if (mEntries.size() >= kMaxCacheSize)
			return (ImTextureID)0;
	}

	size_t idx = mEntries.size();
	CacheEntry newEntry;
	mEntries.push_back(std::move(newEntry));
	auto &entry = mEntries.back();
	entry.mState = EntryState::Loading;
	entry.mLastAccessFrame = mFrameCounter;
	entry.mKey = key;
	mKeyToIndex[key] = idx;

	{
		std::lock_guard<std::mutex> lock(mQueueMutex);
		mLoadQueue.push_back({std::move(key), path, checkpoint});
	}
	mLoaderCV.notify_one();
	if (loading) *loading = true;

	return (ImTextureID)0;
}

void GameArtCache::ProcessPending() {
	++mFrameCounter;

#if defined(__EMSCRIPTEN__)
	// WASM has no loader thread — load up to a small budget of queued
	// items inline on the main thread, then hand them to the result
	// pipeline below as usual.  The budget keeps frame cost bounded
	// when a newly opened library view queues dozens of thumbnails on
	// the same frame.
	{
		constexpr int kWasmLoadsPerFrame = 2;
		int loaded = 0;
		while (loaded < kWasmLoadsPerFrame) {
			LoadRequest request;
			{
				std::lock_guard<std::mutex> lock(mQueueMutex);
				if (mLoadQueue.empty())
					break;
				request = std::move(mLoadQueue.back());
				mLoadQueue.pop_back();
			}
			LoadImage(std::move(request));
			++loaded;
		}
	}
#endif

	std::vector<LoadResult> results;
	{
		std::lock_guard<std::mutex> lock(mQueueMutex);
		results.swap(mResultQueue);
	}

	int uploaded = 0;
	for (auto &r : results) {
		auto it = mKeyToIndex.find(r.mKey);
		if (it == mKeyToIndex.end()) {
			if (r.mSurface)
				SDL_DestroySurface(r.mSurface);
			continue;
		}

		auto &entry = mEntries[it->second];

		if (!r.mSurface) {
			entry.mState = EntryState::Failed;
			continue;
		}

		if (uploaded >= kMaxUploadsPerFrame) {
			// Re-queue for next frame
			std::lock_guard<std::mutex> lock(mQueueMutex);
			mResultQueue.push_back(std::move(r));
			continue;
		}

		UploadSurface(entry, r.mSurface);
		SDL_DestroySurface(r.mSurface);
		++uploaded;
	}
}

void GameArtCache::Clear() {
	for (auto &entry : mEntries)
		DestroyEntry(entry);
	mEntries.clear();
	mKeyToIndex.clear();
}

void GameArtCache::Invalidate(const VDStringW &artPath) {
	if (artPath.empty())
		return;

	// Delete the scaled thumbnail first — it is keyed on the path, so a
	// changed image behind an unchanged path would otherwise keep
	// resolving to the old picture.
	const VDStringA thumbPath = GetThumbPath(artPath);
	if (!thumbPath.empty())
		SDL_RemovePath(thumbPath.c_str());

	// Then drop the in-memory entry, using the same swap-and-pop removal
	// as EvictOldest so mKeyToIndex stays consistent with mEntries.  A
	// load already queued for this key is harmless: ProcessPending
	// discards results whose key is no longer in the map.
	const std::wstring key(artPath.c_str(), artPath.size());
	auto it = mKeyToIndex.find(key);
	if (it == mKeyToIndex.end())
		return;

	const size_t index = it->second;
	if (index >= mEntries.size()) {
		mKeyToIndex.erase(it);
		return;
	}

	DestroyEntry(mEntries[index]);
	mKeyToIndex.erase(it);

	const size_t lastIdx = mEntries.size() - 1;
	if (index != lastIdx) {
		auto keyIt = mKeyToIndex.find(mEntries[lastIdx].mKey);
		if (keyIt != mKeyToIndex.end())
			keyIt->second = index;
		mEntries[index] = std::move(mEntries[lastIdx]);
	}
	mEntries.pop_back();
}

void GameArtCache::EvictOldest() {
	if (mEntries.empty())
		return;

	// Find least-recently-used entry, but never evict one accessed this
	// frame — its texture may still be referenced in ImGui's draw list.
	size_t oldestIdx = SIZE_MAX;
	uint32_t oldestFrame = mFrameCounter;
	for (size_t i = 0; i < mEntries.size(); ++i) {
		if (mEntries[i].mLastAccessFrame < oldestFrame) {
			oldestFrame = mEntries[i].mLastAccessFrame;
			oldestIdx = i;
		}
	}

	if (oldestIdx == SIZE_MAX)
		return;

	// Remove from key map
	mKeyToIndex.erase(mEntries[oldestIdx].mKey);
	DestroyEntry(mEntries[oldestIdx]);

	// Swap with last and pop
	size_t lastIdx = mEntries.size() - 1;
	if (oldestIdx != lastIdx) {
		auto keyIt = mKeyToIndex.find(mEntries[lastIdx].mKey);
		if (keyIt != mKeyToIndex.end())
			keyIt->second = oldestIdx;
		mEntries[oldestIdx] = std::move(mEntries[lastIdx]);
	}
	mEntries.pop_back();
}

void GameArtCache::DestroyEntry(CacheEntry &entry) {
	if (entry.mGLTexture) {
		glDeleteTextures(1, &entry.mGLTexture);
		entry.mGLTexture = 0;
	}
	if (entry.mSDLTexture) {
		SDL_DestroyTexture(entry.mSDLTexture);
		entry.mSDLTexture = nullptr;
	}
	entry.mTexID = (ImTextureID)0;
	entry.mState = EntryState::Empty;
}

void GameArtCache::UploadSurface(CacheEntry &entry, SDL_Surface *surf) {
	if (!surf || surf->w <= 0 || surf->h <= 0) {
		entry.mState = EntryState::Failed;
		return;
	}

	// Clean up any existing texture (possible if evict+re-request caused
	// two loads for the same key)
	DestroyEntry(entry);

	IDisplayBackend *backend = ATUIGetDisplayBackend();
	bool useGL = backend && backend->GetType() == DisplayBackendType::OpenGL;

	entry.mWidth = surf->w;
	entry.mHeight = surf->h;

	if (useGL) {
		// Surface conversion (GameArtCache::ConvertToARGB8888) emits the
		// same XRGB8888 byte layout the emulator uses; route through the
		// per-profile XRGB8888 helper.
		entry.mGLTexture = GLCreateXRGB8888Texture(
			surf->w, surf->h, true, nullptr);

		if (!entry.mGLTexture) {
			entry.mState = EntryState::Failed;
			return;
		}

		std::vector<uint32_t> buf(surf->w * surf->h);
		const uint8_t *src = (const uint8_t *)surf->pixels;
		for (int y = 0; y < surf->h; ++y)
			memcpy(&buf[y * surf->w], src + y * surf->pitch, surf->w * 4);

		glBindTexture(GL_TEXTURE_2D, entry.mGLTexture);
		GLUploadXRGB8888(surf->w, surf->h, buf.data(), 0);

		entry.mTexID = (ImTextureID)(intptr_t)entry.mGLTexture;
	} else {
		SDL_Renderer *renderer = SDL_GetRenderer(g_pWindow);
		if (!renderer) {
			entry.mState = EntryState::Failed;
			return;
		}

		entry.mSDLTexture = SDL_CreateTexture(renderer,
			SDL_PIXELFORMAT_BGRA32,
			SDL_TEXTUREACCESS_STREAMING, surf->w, surf->h);

		if (!entry.mSDLTexture) {
			entry.mState = EntryState::Failed;
			return;
		}

		void *pixels = nullptr;
		int pitch = 0;
		if (!SDL_LockTexture(entry.mSDLTexture, nullptr, &pixels, &pitch)) {
			SDL_DestroyTexture(entry.mSDLTexture);
			entry.mSDLTexture = nullptr;
			entry.mState = EntryState::Failed;
			return;
		}

		const uint8_t *src = (const uint8_t *)surf->pixels;
		uint8_t *dst = (uint8_t *)pixels;
		int copyBytes = surf->w * 4;
		for (int y = 0; y < surf->h; ++y) {
			memcpy(dst, src, copyBytes);
			src += surf->pitch;
			dst += pitch;
		}
		SDL_UnlockTexture(entry.mSDLTexture);

		entry.mTexID = (ImTextureID)entry.mSDLTexture;
	}

	entry.mState = EntryState::Ready;
}

void GameArtCache::LoadImage(LoadRequest request) {
	SDL_Surface *surf = nullptr;
	if (request.mbCheckpoint) {
#ifndef ALTIRRA_NO_SDL3_IMAGE
		surf = LoadCheckpointImage(request.mPath);
#endif
	} else {
		const VDStringA thumbPath = GetThumbPath(request.mPath);
		surf = LoadCachedThumb(thumbPath);
		if (!surf) {
			surf = LoadArtImage(request.mPath);
			if (surf) {
				if (SDL_Surface *scaled = ScaleDown(surf, 320, 240)) {
					SDL_DestroySurface(surf);
					surf = scaled;
				}
				SaveThumb(thumbPath, surf);
			}
		}
	}

	std::lock_guard<std::mutex> lock(mQueueMutex);
	mResultQueue.push_back({std::move(request.mKey), surf});
}

void GameArtCache::LoaderThread() {
	while (!mShutdownFlag.load(std::memory_order_acquire)) {
		LoadRequest request;
		{
			std::unique_lock<std::mutex> lock(mQueueMutex);
			mLoaderCV.wait(lock, [this]() {
				return mShutdownFlag.load(std::memory_order_acquire)
					|| !mLoadQueue.empty();
			});

			if (mShutdownFlag.load(std::memory_order_acquire))
				return;

			if (mLoadQueue.empty())
				continue;

			request = std::move(mLoadQueue.back());
			mLoadQueue.pop_back();
		}
		LoadImage(std::move(request));
	}
}
