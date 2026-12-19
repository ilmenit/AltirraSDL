//	VirtualDub - Video processing and capture application
//	System library component
//	Copyright (C) 1998-2012 Avery Lee, All Rights Reserved.
//
//	Beginning with 1.6.0, the VirtualDub system library is licensed
//	differently than the remainder of VirtualDub.  This particular file is
//	thus licensed as follows (the "zlib" license):
//
//	This software is provided 'as-is', without any express or implied
//	warranty.  In no event will the authors be held liable for any
//	damages arising from the use of this software.
//
//	Permission is granted to anyone to use this software for any purpose,
//	including commercial applications, and to alter it and redistribute it
//	freely, subject to the following restrictions:
//
//	1.	The origin of this software must not be misrepresented; you must
//		not claim that you wrote the original software. If you use this
//		software in a product, an acknowledgment in the product
//		documentation would be appreciated but is not required.
//	2.	Altered source versions must be plainly marked as such, and must
//		not be misrepresented as being the original software.
//	3.	This notice may not be removed or altered from any source
//		distribution.

#include <stdafx.h>
#include <vd2/system/error.h>
#include <vd2/system/file.h>

///////////////////////////////////////////////////////////////////////////////

class VDIOReadPastEOFException final : public VDException {
public:
	VDIOReadPastEOFException() : VDException("Attempt to read beyond end of stream.") {}
};

///////////////////////////////////////////////////////////////////////////////

VDFileStream::~VDFileStream() {
}

const wchar_t *VDFileStream::GetNameForError() {
	return getFilenameForError();
}

sint64 VDFileStream::Pos() {
	return tell();
}

void VDFileStream::Read(void *buffer, sint32 bytes) {
	read(buffer, bytes);
}

sint32 VDFileStream::ReadData(void *buffer, sint32 bytes) {
	return readData(buffer, bytes);
}

void VDFileStream::Write(const void *buffer, sint32 bytes) {
	write(buffer, bytes);
}

sint64 VDFileStream::Length() {
	return size();
}

void VDFileStream::Seek(sint64 offset) {
	seek(offset);
}

///////////////////////////////////////////////////////////////////////////////

VDMemoryStream::VDMemoryStream(const void *pSrc, uint32 len) 
	: mpSrc((const char *)pSrc)
	, mPos(0)
	, mLength(len)
{
}

const wchar_t *VDMemoryStream::GetNameForError() {
	return L"memory stream";
}

sint64 VDMemoryStream::Pos() {
	return mPos;
}

void VDMemoryStream::Read(void *buffer, sint32 bytes) {
	if (bytes != ReadData(buffer, bytes))
		throw VDIOReadPastEOFException();
}

sint32 VDMemoryStream::ReadData(void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return 0;

	if ((uint32)bytes > mLength - mPos)
		bytes = mLength - mPos;

	if (bytes > 0) {
		memcpy(buffer, mpSrc+mPos, bytes);
		mPos += bytes;
	}

	return bytes;
}

void VDMemoryStream::Write(const void *buffer, sint32 bytes) {
	throw MyError("Memory streams are read-only.");
}

sint64 VDMemoryStream::Length() {
	return mLength;
}

void VDMemoryStream::Seek(sint64 offset) {
	if (offset < 0 || offset > mLength)
		throw MyError("Invalid seek position");

	mPos = (uint32)offset;
}

///////////////////////////////////////////////////////////////////////////////

VDMemoryBufferStream::VDMemoryBufferStream() {
}

VDMemoryBufferStream::~VDMemoryBufferStream() {
}

void VDMemoryBufferStream::Clear() {
	mPos = 0;
	mBuffer.clear();
}

const wchar_t *VDMemoryBufferStream::GetNameForError() {
	return L"memory buffer stream";
}

sint64 VDMemoryBufferStream::Pos() {
	return mPos;
}

void VDMemoryBufferStream::Read(void *buffer, sint32 bytes) {
	if (bytes > 0 && bytes != ReadData(buffer, bytes))
		throw VDIOReadPastEOFException();
}

sint32 VDMemoryBufferStream::ReadData(void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return 0;

	const size_t readLen = (size_t)bytes;
	const size_t avail = mBuffer.size() - mPos;
	
	const size_t toRead = std::min(readLen, avail);

	if (toRead) {
		memcpy(buffer, &mBuffer[mPos], toRead);
		mPos += toRead;
	}

	return (sint32)toRead;
}

void VDMemoryBufferStream::Write(const void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return;

	size_t writeLen = (size_t)bytes;
	if ((size_t)PTRDIFF_MAX - mPos < writeLen)
		throw VDException("Memory buffer full");

	size_t newLen = mPos + writeLen;
	if (mBuffer.size() < newLen)
		mBuffer.resize(newLen);

	memcpy(&mBuffer[mPos], buffer, writeLen);
	mPos += writeLen;
}

sint64 VDMemoryBufferStream::Length() {
	return mBuffer.size();
}

void VDMemoryBufferStream::Seek(sint64 offset) {
	if (offset < 0 || (uint64)offset > mBuffer.size())
		throw MyError("Invalid seek position");

	mPos = std::clamp<size_t>((size_t)offset, 0, mBuffer.size());
}

///////////////////////////////////////////////////////////////////////////////

VDBufferedStream::VDBufferedStream(IVDStream *pSrc, uint32 bufferSize)
	: mpSrc(pSrc)
	, mBuffer(bufferSize)
	, mBasePosition(0)
	, mBufferOffset(0)
	, mBufferValidSize(0)
{
}

VDBufferedStream::~VDBufferedStream() {
}

const wchar_t *VDBufferedStream::GetNameForError() {
	return mpSrc->GetNameForError();
}

sint64 VDBufferedStream::Pos() {
	return mBasePosition + mBufferOffset;
}

void VDBufferedStream::Read(void *buffer, sint32 bytes) {
	if (bytes != ReadData(buffer, bytes))
		throw VDException(L"Cannot read %d bytes at location %08llx from %ls", bytes, mBasePosition + mBufferOffset, mpSrc->GetNameForError());
}

sint32 VDBufferedStream::ReadData(void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return 0;

	uint32 actual = 0;
	for(;;) {
		uint32 tc = mBufferValidSize - mBufferOffset;

		if (tc > (uint32)bytes)
			tc = (uint32)bytes;

		if (tc) {
			if (buffer) {
				memcpy(buffer, mBuffer.data() + mBufferOffset, tc);
				buffer = (char *)buffer + tc;
			}

			mBufferOffset += tc;
			bytes -= tc;
			actual += tc;

			if (!bytes)
				break;
		}

		// At this point, the buffer is empty.
		if (mBufferValidSize) {
			VDASSERT(mBufferOffset >= mBufferValidSize);

			mBasePosition += mBufferValidSize;
			mBufferOffset = 0;
			mBufferValidSize = 0;
		}

		// If the remaining read is large, issue it directly to the underlying stream.
		if (buffer && (uint32)bytes >= mBuffer.size() * 2) {
			sint32 localActual = mpSrc->ReadData(buffer, bytes);

			if (localActual > 0) {
				mBasePosition += localActual;
				actual += localActual;
			}
			break;
		}

		// Refill the buffer.
		const auto refillActual = mpSrc->ReadData(mBuffer.data(), mBuffer.size());
		mBufferValidSize = refillActual < 0 ? 0 : refillActual;
		mBufferOffset = 0;
		if (!mBufferValidSize)
			break;
	}

	return actual;
}

void VDBufferedStream::Write(const void *buffer, sint32 bytes) {
	throw MyError("Buffered streams are read-only.");
}

void VDBufferedStream::Skip(sint64 size) {
	while(size > 0x7FFFFFFF) {
		size -= 0x7FFFFFFF;

		Read(nullptr, 0x7FFFFFFF);
	}

	if (size)
		Read(nullptr, (sint32)size);
}

///////////////////////////////////////////////////////////////////////////////

VDBufferedRandomAccessStream::VDBufferedRandomAccessStream(IVDRandomAccessStream *pSrc, uint32 bufferSize)
	: mpSrc(pSrc)
	, mBuffer(bufferSize)
	, mBasePosition(0)
	, mBufferOffset(0)
	, mBufferValidSize(0)
{
}

VDBufferedRandomAccessStream::~VDBufferedRandomAccessStream() {
}

const wchar_t *VDBufferedRandomAccessStream::GetNameForError() {
	return mpSrc->GetNameForError();
}

sint64 VDBufferedRandomAccessStream::Pos() {
	return mBasePosition + mBufferOffset;
}

void VDBufferedRandomAccessStream::Read(void *buffer, sint32 bytes) {
	if (bytes != ReadData(buffer, bytes))
		throw VDException(L"Cannot read %d bytes at location %08llx from %ls", bytes, mBasePosition + mBufferOffset, mpSrc->GetNameForError());
}

sint32 VDBufferedRandomAccessStream::ReadData(void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return 0;

	uint32 actual = 0;
	for(;;) {
		uint32 tc = mBufferValidSize - mBufferOffset;

		if (tc > (uint32)bytes)
			tc = (uint32)bytes;

		if (tc) {
			if (buffer) {
				memcpy(buffer, mBuffer.data() + mBufferOffset, tc);
				buffer = (char *)buffer + tc;
			}

			mBufferOffset += tc;
			bytes -= tc;
			actual += tc;

			if (!bytes)
				break;
		}

		// At this point, the buffer is empty.
		if (mBufferValidSize) {
			VDASSERT(mBufferOffset >= mBufferValidSize);

			mBasePosition += mBufferValidSize;
			mBufferOffset = 0;
			mBufferValidSize = 0;
		}

		// If the remaining read is large, issue it directly to the underlying stream.
		if (buffer && (uint32)bytes >= mBuffer.size() * 2) {
			sint32 localActual = mpSrc->ReadData(buffer, bytes);

			if (localActual > 0) {
				mBasePosition += localActual;
				actual += localActual;
			}
			break;
		}

		// Refill the buffer.
		const auto refillActual = mpSrc->ReadData(mBuffer.data(), mBuffer.size());
		mBufferValidSize = refillActual < 0 ? 0 : refillActual;
		mBufferOffset = 0;
		if (!mBufferValidSize)
			break;
	}

	return actual;
}

void VDBufferedRandomAccessStream::Write(const void *buffer, sint32 bytes) {
	throw MyError("Buffered streams are read-only.");
}

sint64 VDBufferedRandomAccessStream::Length() {
	return mpSrc->Length();
}

void VDBufferedRandomAccessStream::Seek(sint64 offset) {
	// check if an in-buffer skip is possible
	sint64 relativeOffset = offset - mBasePosition;
	if (relativeOffset >= 0 && relativeOffset <= (sint64)mBufferValidSize) {
		mBufferOffset = (uint32)relativeOffset;
		return;
	}

	// flush buffer
	mBufferOffset = 0;
	mBufferValidSize = 0;

	// issue seek
	mpSrc->Seek(offset);
	mBasePosition = offset;
}

void VDBufferedRandomAccessStream::Skip(sint64 size) {
	sint64 targetPos = mBasePosition + mBufferOffset + size;
	sint64 bufferEnd = mBasePosition + mBufferValidSize;

	// check if we can do a buffered skip
	if (targetPos >= bufferEnd && targetPos < bufferEnd + (sint64)mBuffer.size()) {
		Read(NULL, (sint32)size);
		return;
	}

	// issue a seek
	Seek(targetPos);
}

///////////////////////////////////////////////////////////////////////////////

VDBufferedWriteStream::VDBufferedWriteStream(IVDRandomAccessStream *pSrc, uint32 bufferSize)
	: mpSrc(pSrc)
	, mBuffer(bufferSize)
	, mBasePosition(0)
	, mBufferOffset(0)
	, mBufferSize(bufferSize)
{
}

VDBufferedWriteStream::~VDBufferedWriteStream() {
}

const wchar_t *VDBufferedWriteStream::GetNameForError() {
	return mpSrc->GetNameForError();
}

sint64 VDBufferedWriteStream::Pos() {
	return mBasePosition + mBufferOffset;
}

void VDBufferedWriteStream::Read(void *buffer, sint32 bytes) {
	throw MyError("Buffered write streams are write-only.");
}

sint32 VDBufferedWriteStream::ReadData(void *buffer, sint32 bytes) {
	throw VDException("Buffered write streams are write-only.");
}

void VDBufferedWriteStream::Write(const void *buffer, sint32 bytes) {
	if (bytes <= 0)
		return;

	const uint32 ubytes = (uint32)bytes;
	if (ubytes <= mBufferSize) {
		const uint32 space = mBufferSize - mBufferOffset;
		if (space < ubytes) {
			memcpy(mBuffer.data() + mBufferOffset, buffer, space);
			mBufferOffset += space;

			Flush();

			mBufferOffset = ubytes - space;
			memcpy(mBuffer.data(), (const char *)buffer + space, mBufferOffset);
		} else {
			memcpy(mBuffer.data() + mBufferOffset, buffer, bytes);
			mBufferOffset += bytes;
		}
	} else {
		Flush();

		mpSrc->Write(buffer, bytes);
		mBasePosition += bytes;
	}
}

sint64 VDBufferedWriteStream::Length() {
	return mpSrc->Length();
}

void VDBufferedWriteStream::Seek(sint64 offset) {
	if (Pos() != offset) {
		Flush();

		// issue seek
		mpSrc->Seek(offset);
		mBasePosition = offset;
	}
}

void VDBufferedWriteStream::Skip(sint64 size) {
	if (size)
		Seek(size + Pos());
}

void VDBufferedWriteStream::Flush() {
	if (mBufferOffset) {
		mpSrc->Write(mBuffer.data(), mBufferOffset);
		mBasePosition += mBufferOffset;
		mBufferOffset = 0;
	}
}

///////////////////////////////////////////////////////////////////////////////

VDTextStream::VDTextStream(IVDStream *pSrc)
	: mpSrc(pSrc)
	, mBufferPos(0)
	, mBufferLimit(0)
	, mState(kFetchLine)
	, mFileBuffer(kFileBufferSize)
{
}

VDTextStream::~VDTextStream() {
}

const char *VDTextStream::GetNextLine() {
	if (!mpSrc)
		return NULL;

	mLineBuffer.clear();

	for(;;) {
		if (mBufferPos >= mBufferLimit) {
			mBufferPos = 0;

			const auto actual = mpSrc->ReadData(mFileBuffer.data(), mFileBuffer.size());
			mBufferLimit = actual < 0 ? 0 : (uint32)actual;

			if (!mBufferLimit) {
				mpSrc = NULL;

				if (mLineBuffer.empty())
					return NULL;

				mLineBuffer.push_back(0);

				return mLineBuffer.data();
			}
		}

		switch(mState) {

			case kEatNextIfCR:
				mState = kFetchLine;
				if (mFileBuffer[mBufferPos] == '\r')
					++mBufferPos;
				continue;

			case kEatNextIfLF:
				mState = kFetchLine;
				if (mFileBuffer[mBufferPos] == '\n')
					++mBufferPos;
				continue;

			case kFetchLine:
				uint32 base = mBufferPos;

				do {
					const char c = mFileBuffer[mBufferPos++];

					if (c == '\r') {
						mState = kEatNextIfLF;
						mLineBuffer.insert(mLineBuffer.end(), mFileBuffer.begin() + base, mFileBuffer.begin() + (mBufferPos-1));
						mLineBuffer.push_back(0);
						return mLineBuffer.data();
					}
					if (c == '\n') {
						mState = kEatNextIfCR;
						mLineBuffer.insert(mLineBuffer.end(), mFileBuffer.begin() + base, mFileBuffer.begin() + (mBufferPos-1));
						mLineBuffer.push_back(0);
						return mLineBuffer.data();
					}
				} while(mBufferPos < mBufferLimit);
				mLineBuffer.insert(mLineBuffer.end(), mFileBuffer.begin() + base, mFileBuffer.begin() + mBufferLimit);
				break;
		}
	}
}

///////////////////////////////////////////////////////////////////////////////

VDTextInputFile::VDTextInputFile(const wchar_t *filename, uint32 flags)
	: mFileStream(filename, flags | nsVDFile::kRead)
	, mTextStream(&mFileStream)
{
}

VDTextInputFile::~VDTextInputFile() {
}

///////////////////////////////////////////////////////////////////////////////

bool VDTextOutputStream::sbUseLFOnly = false;

bool VDTextOutputStream::GetDefaultLFOnly() {
	return sbUseLFOnly;
}

void VDTextOutputStream::SetDefaultLFOnly(bool enabled) {
	sbUseLFOnly = enabled;
}

VDTextOutputStream::VDTextOutputStream(IVDStream *stream)
	: mpDst(stream)
	, mLevel(0)
{
}

VDTextOutputStream::~VDTextOutputStream() {
	try { 
		Flush();
	} catch(const MyError&) {
		// ignore errors in destructor
	}
}

void VDTextOutputStream::Flush() {
	if (mLevel) {
		mpDst->Write(mBuf, mLevel);
		mLevel = 0;
	}
}

sint64 VDTextOutputStream::Pos() const {
	return mpDst->Pos() + mLevel;
}

void VDTextOutputStream::Write(const char *s) {
	PutData(s, strlen(s));
}

void VDTextOutputStream::Write(const char *s, int len) {
	PutData(s, len);
}

void VDTextOutputStream::PutLine() {
	if (sbUseLFOnly)
		PutData("\n", 1);
	else
		PutData("\r\n", 2);
}

void VDTextOutputStream::PutLine(const char *s) {
	PutLine(s, strlen(s));
}

void VDTextOutputStream::PutLine(const char *s, int len) {
	PutData(s, len);
	PutLine();
}

void VDTextOutputStream::Format(const char *format, ...) {
	va_list val;
	va_start(val, format);

	// C99 vsnprintf returns the number of characters that WOULD have been
	// written (excluding the terminating NUL), which may exceed the buffer
	// size on truncation.  If we blindly added that to mLevel we would walk
	// the write cursor past the end of mBuf and subsequent PutData()/memcpy
	// calls would corrupt the stack (this bug is masked on legacy MSVC where
	// _vsnprintf returned -1 on truncation, but glibc/modern CRTs follow C99).
	//
	// We need a second copy of the va_list for the Format2 fallback, because
	// passing a va_list to a v*printf consumes it (UB to reuse without va_copy).
	const int space = kBufSize - mLevel;
	int rv = -1;
	if (space > 4) {
		va_list valCopy;
		va_copy(valCopy, val);
		rv = vsnprintf(mBuf+mLevel, space, format, valCopy);
		va_end(valCopy);
	}

	if (rv >= 0 && rv < space)
		mLevel += rv;
	else
		Format2(format, val);

	va_end(val);
}

void VDTextOutputStream::FormatLine(const char *format, ...) {
	va_list val;
	va_start(val, format);

	// See comment in Format() — vsnprintf return value must be bounds-checked
	// against the remaining buffer space, and the va_list must be copied for
	// the fallback path.
	const int space = kBufSize - mLevel;
	int rv = -1;
	if (space > 4) {
		va_list valCopy;
		va_copy(valCopy, val);
		rv = vsnprintf(mBuf+mLevel, space, format, valCopy);
		va_end(valCopy);
	}

	if (rv >= 0 && rv < space)
		mLevel += rv;
	else
		Format2(format, val);

	PutLine();
	va_end(val);
}

void VDTextOutputStream::Format2(const char *format, va_list val) {
	char buf[3072];

	int rv = vsnprintf(buf, sizeof buf, format, val);
	if (rv > 0) {
		// Clamp: C99 vsnprintf may return a value larger than the buffer
		// on truncation, which would cause PutData to read past the end.
		if (rv > (int)sizeof buf - 1)
			rv = (int)sizeof buf - 1;
		PutData(buf, rv);
	}
}

void VDTextOutputStream::PutData(const char *s, int len) {
	while(len > 0) {
		int left = kBufSize - mLevel;
		if (!left) {
			mpDst->Write(mBuf, kBufSize);
			mLevel = 0;
			left = kBufSize;
		}

		int tc = len;

		if (tc > left)
			tc = left;

		memcpy(mBuf + mLevel, s, tc);

		s += tc;
		len -= tc;
		mLevel += tc;
	}
}
