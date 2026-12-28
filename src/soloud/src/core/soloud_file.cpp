/*
SoLoud audio engine
Copyright (c) 2013-2015 Jari Komppa

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
claim that you wrote the original software. If you use this software
in a product, an acknowledgment in the product documentation would be
appreciated but is not required.

2. Altered source versions must be plainly marked as such, and must not be
misrepresented as being the original software.

3. This notice may not be removed or altered from any source
distribution.
*/

#undef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS

#include <stdio.h>
#include <string.h>
#include "soloud.h"
#include "soloud_file.h"

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <sys/types.h>
#endif

namespace SoLoud
{
	// ###### flutter_soloud local patch (64-bit files) ######
	// ftell() and fseek() take a long, which is 32 bits on Windows and on
	// 32-bit systems. False when the position was not changed: a system whose
	// off_t is 32 bits (32-bit Android) cannot reach past 2 GiB.
	static bool seekHandle(FILE *aFile, int64_t aOffset, int aOrigin)
	{
#ifdef _WIN32
		return _fseeki64(aFile, aOffset, aOrigin) == 0;
#else
		const off_t offset = (off_t)aOffset;
		if ((int64_t)offset != aOffset)
			return false;
		return fseeko(aFile, offset, aOrigin) == 0;
#endif
	}

	// -1 when the position is not known.
	static int64_t tellHandle(FILE *aFile)
	{
#ifdef _WIN32
		return _ftelli64(aFile);
#else
		return (int64_t)ftello(aFile);
#endif
	}

	static unsigned int saturate32(uint64_t aValue)
	{
		return aValue > 0xFFFFFFFFu ? 0xFFFFFFFFu : (unsigned int)aValue;
	}

	unsigned int File::read8()
	{
		unsigned char d = 0;
		read((unsigned char*)&d, 1);
		return d;
	}

	unsigned int File::read16()
	{
		unsigned short d = 0;
		read((unsigned char*)&d, 2);
		return d;
	}

	unsigned int File::read32()
	{
		unsigned int d = 0;
		read((unsigned char*)&d, 4);
		return d;
	}

DiskFile::DiskFile(FILE *fp):
mFileHandle(fp)
{

}

	// ###### flutter_soloud local patch (wavstream missing file) ######
	// Without an open file (open() failed or was never called) read, seek,
	// pos and eof act as on an empty file instead of passing a null FILE* to
	// stdio, as length() already did.
	unsigned int DiskFile::read(unsigned char *aDst, unsigned int aBytes)
	{
		if (!mFileHandle)
			return 0;
		return (unsigned int)fread(aDst, 1, aBytes, mFileHandle);
	}

	unsigned int DiskFile::length()
	{
		return saturate32(length64());
	}

	uint64_t DiskFile::length64()
	{
		if (!mFileHandle)
			return 0;
		const int64_t pos = tellHandle(mFileHandle);
		if (pos < 0 || !seekHandle(mFileHandle, 0, SEEK_END))
			return 0;
		const int64_t len = tellHandle(mFileHandle);
		seekHandle(mFileHandle, pos, SEEK_SET);
		return len < 0 ? 0 : (uint64_t)len;
	}

	void DiskFile::seek(int aOffset)
	{
		seek64(aOffset);
	}

	bool DiskFile::seek64(int64_t aOffset)
	{
		if (!mFileHandle)
			return false;
		// ###### flutter_soloud local patch ######
		// A negative offset leaves the position where it is. fseek() does
		// that on POSIX, but the Windows C runtime moves the position.
		if (aOffset < 0)
			return false;
		return seekHandle(mFileHandle, aOffset, SEEK_SET);
	}

	unsigned int DiskFile::pos()
	{
		return saturate32(pos64());
	}

	uint64_t DiskFile::pos64()
	{
		if (!mFileHandle)
			return 0;
		const int64_t pos = tellHandle(mFileHandle);
		return pos < 0 ? 0 : (uint64_t)pos;
	}

	FILE *DiskFile::getFilePtr()
	{
		return mFileHandle;
	}

	DiskFile::~DiskFile()
	{
		if (mFileHandle)
			fclose(mFileHandle);
	}

	DiskFile::DiskFile()
	{
		mFileHandle = 0;
	}

	result DiskFile::open(const char *aFilename)
	{
		if (!aFilename)
			return INVALID_PARAMETER;
		if (mFileHandle)
		{
			fclose(mFileHandle);
			mFileHandle = 0;
		}
#ifdef _WIN32
		// On Windows, convert UTF-8 to wide string and use _wfopen
		int wideLen = MultiByteToWideChar(CP_UTF8, 0, aFilename, -1, NULL, 0);
		if (wideLen == 0)
			return FILE_NOT_FOUND;
		wchar_t *wideName = new wchar_t[wideLen];
		if (MultiByteToWideChar(CP_UTF8, 0, aFilename, -1, wideName, wideLen) == 0)
		{
			delete[] wideName;
			return FILE_NOT_FOUND;
		}
		mFileHandle = _wfopen(wideName, L"rb");
		delete[] wideName;
#else
		mFileHandle = fopen(aFilename, "rb");
#endif
		if (!mFileHandle)
			return FILE_NOT_FOUND;
		return SO_NO_ERROR;
	}

	int DiskFile::eof()
	{
		if (!mFileHandle)
			return 1;
		return feof(mFileHandle);
	}



	unsigned int MemoryFile::read(unsigned char *aDst, unsigned int aBytes)
	{
		if (mOffset >= mDataLength)
			return 0;
		if (aBytes > mDataLength - mOffset)
			aBytes = mDataLength - mOffset;

		memcpy(aDst, mDataPtr + mOffset, aBytes);
		mOffset += aBytes;

		return aBytes;
	}

	unsigned int MemoryFile::length()
	{
		return mDataLength;
	}

	void MemoryFile::seek(int aOffset)
	{
		if (mDataLength == 0)
		{
			mOffset = 0;
			return;
		}
		if (aOffset >= 0)
			mOffset = aOffset;
		else
		{
			if (-aOffset > (int)mDataLength)
				mOffset = 0;
			else
				mOffset = mDataLength + aOffset;
		}
		if (mOffset > mDataLength)
			mOffset = mDataLength;
	}

	bool MemoryFile::seek64(int64_t aOffset)
	{
		if (aOffset < 0)
			return false;
		mOffset = aOffset > (int64_t)mDataLength ? mDataLength : (unsigned int)aOffset;
		return true;
	}

	unsigned int MemoryFile::pos()
	{
		return mOffset;
	}

	const unsigned char * MemoryFile::getMemPtr()
	{
		return mDataPtr;
	}

	MemoryFile::~MemoryFile()
	{
		if (mDataOwned)
			delete[] mDataPtr;
	}

	MemoryFile::MemoryFile()
	{
		mDataPtr = 0;
		mDataLength = 0;
		mOffset = 0;
		mDataOwned = false;
	}

	result MemoryFile::openMem(const unsigned char *aData, unsigned int aDataLength, bool aCopy, bool aTakeOwnership)
	{
		if (aData == NULL || aDataLength == 0)
		{
			if (aTakeOwnership && !aCopy && aData != NULL)
				delete[] aData;
			return INVALID_PARAMETER;
		}

		if (mDataOwned)
			delete[] mDataPtr;
		mDataPtr = 0;
		mDataLength = 0;
		mOffset = 0;
		mDataOwned = false;

		if (aCopy)
		{
			mDataPtr = new unsigned char[aDataLength];
			if (mDataPtr == NULL)
				return OUT_OF_MEMORY;
			mDataOwned = true;
			mDataLength = aDataLength;
			memcpy((void *)mDataPtr, aData, aDataLength);
			return SO_NO_ERROR;
		}

		mDataLength = aDataLength;
		mDataPtr = aData;
		mDataOwned = aTakeOwnership;
		return SO_NO_ERROR;
	}

	result MemoryFile::openToMem(const char *aFile)
	{
		if (!aFile)
			return INVALID_PARAMETER;
		if (mDataOwned)
			delete[] mDataPtr;
		mDataPtr = 0;
		mDataLength = 0;
		mOffset = 0;
		mDataOwned = false;

		DiskFile df;
		int res = df.open(aFile);
		if (res != SO_NO_ERROR)
			return res;

		// ###### flutter_soloud local patch (64-bit files) ######
		// A MemoryFile holds less than 4 GiB: a larger file is refused, not
		// cut short.
		const uint64_t fileLength = df.length64();
		if (fileLength > 0xFFFFFFFFu)
			return OUT_OF_MEMORY;
		unsigned int len = (unsigned int)fileLength;
		mDataPtr = new unsigned char[len];
		if (mDataPtr == NULL)
			return OUT_OF_MEMORY;
		mDataOwned = true;
		// Keep only what was actually read: a file truncated between
		// length() and read() must not expose an uninitialised tail.
		mDataLength = df.read((unsigned char*)mDataPtr, len);
		return SO_NO_ERROR;
	}

	result MemoryFile::openFileToMem(File *aFile)
	{
		if (!aFile)
			return INVALID_PARAMETER;
		if (mDataOwned)
			delete[] mDataPtr;
		mDataPtr = 0;
		mDataLength = 0;
		mOffset = 0;
		mDataOwned = false;

		const uint64_t fileLength = aFile->length64();
		if (fileLength > 0xFFFFFFFFu)
			return OUT_OF_MEMORY;
		unsigned int len = (unsigned int)fileLength;
		mDataPtr = new unsigned char[len];
		if (mDataPtr == NULL)
			return OUT_OF_MEMORY;
		mDataOwned = true;
		// Keep only what was actually read (see openToMem).
		mDataLength = aFile->read((unsigned char*)mDataPtr, len);
		return SO_NO_ERROR;
	}

	int MemoryFile::eof()
	{
		if (mOffset >= mDataLength)
			return 1;
		return 0;
	}
}

extern "C"
{
	int Soloud_Filehack_fgetc(Soloud_Filehack *f)
	{
		SoLoud::File *fp = (SoLoud::File *)f;
		if (fp->eof())
			return EOF;
		return fp->read8();
	}

	int Soloud_Filehack_fread(void *dst, int s, int c, Soloud_Filehack *f)
	{
		SoLoud::File *fp = (SoLoud::File *)f;
		return fp->read((unsigned char*)dst, s*c) / s;

	}

	int Soloud_Filehack_fseek(Soloud_Filehack *f, int idx, int base)
	{
		SoLoud::File *fp = (SoLoud::File *)f;
		switch (base)
		{
		case SEEK_CUR:
			fp->seek(fp->pos() + idx);
			break;
		case SEEK_END:
			fp->seek(fp->length() + idx);
			break;
		default:
			fp->seek(idx);
		}
		return 0;
	}

	int Soloud_Filehack_ftell(Soloud_Filehack *f)
	{
		SoLoud::File *fp = (SoLoud::File *)f;
		return fp->pos();
	}

	int Soloud_Filehack_fclose(Soloud_Filehack *f)
	{
		SoLoud::File *fp = (SoLoud::File *)f;
		delete fp;
		return 0;
	}

	Soloud_Filehack * Soloud_Filehack_fopen(const char *aFilename, char * /*aMode*/)
	{
		SoLoud::DiskFile *df = new SoLoud::DiskFile();
		int res = df->open(aFilename);
		if (res != SoLoud::SO_NO_ERROR)
		{
			delete df;
			df = 0;
		}
		return (Soloud_Filehack*)df;
	}

	int Soloud_Filehack_fopen_s(Soloud_Filehack** f, const char* aFilename, char* /*aMode*/)
	{
		*f = Soloud_Filehack_fopen(aFilename, 0);
		return 1;
	}
}
