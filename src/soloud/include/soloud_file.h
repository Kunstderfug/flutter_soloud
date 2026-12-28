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

#ifndef SOLOUD_FILE_H
#define SOLOUD_FILE_H

#include <stdint.h>
#include <stdio.h>
#include "soloud.h"

typedef void* Soloud_Filehack;

namespace SoLoud
{
	class File
	{
	public:
		virtual ~File() {}
		unsigned int read8();
		unsigned int read16();
		unsigned int read32();
		virtual int eof() = 0;
		virtual unsigned int read(unsigned char *aDst, unsigned int aBytes) = 0;
		virtual unsigned int length() = 0;
		virtual void seek(int aOffset) = 0;
		virtual unsigned int pos() = 0;
		virtual FILE * getFilePtr() { return 0; }
		virtual const unsigned char * getMemPtr() { return 0; }
		// ###### flutter_soloud local patch (wavstream read-ahead) ######
		// The file's length as the file system has it now: a file still
		// being written (a download) grows while it is read. length() is
		// that for a DiskFile, which asks the file each time. A ReadAheadFile
		// (soloud_wavstream.h) asks nothing in its length(), as its voice
		// reads in the mix: this asks the file.
		virtual unsigned int currentLength() { return length(); }
		// ###### flutter_soloud local patch (64-bit files) ######
		// The same calls for a file of any size. length(), pos() and
		// currentLength() give 0xFFFFFFFF for a value that does not fit in
		// 32 bits, and seek() cannot go past 2 GiB, so a caller that may
		// meet a large file uses these. A subclass that has only the 32-bit
		// calls gets these on top of them, and is then limited to what they
		// can express. seek64() leaves the position where it is for an
		// offset that is negative or that the file type cannot reach, and
		// returns whether it moved: after false, a read would give the bytes
		// of another place. A MemoryFile stops at its end, as with seek().
		virtual uint64_t length64() { return length(); }
		virtual uint64_t currentLength64() { return currentLength(); }
		virtual uint64_t pos64() { return pos(); }
		virtual bool seek64(int64_t aOffset)
		{
			if (aOffset < 0 || aOffset > 0x7FFFFFFF)
				return false;
			seek((int)aOffset);
			return pos64() == (uint64_t)aOffset;
		}
	};

	class DiskFile : public File
	{
	public:
		FILE *mFileHandle;

		virtual int eof();
		virtual unsigned int read(unsigned char *aDst, unsigned int aBytes);
		virtual unsigned int length();
		virtual void seek(int aOffset);
		virtual unsigned int pos();
		virtual uint64_t length64();
		virtual uint64_t currentLength64() { return length64(); }
		virtual uint64_t pos64();
		virtual bool seek64(int64_t aOffset);
		virtual ~DiskFile();
		DiskFile();
		DiskFile(FILE *fp);
		result open(const char *aFilename);
		virtual FILE * getFilePtr();
	};

	class MemoryFile : public File
	{
	public:
		const unsigned char *mDataPtr;
		unsigned int mDataLength;
		unsigned int mOffset;
		bool mDataOwned;

		virtual int eof();
		virtual unsigned int read(unsigned char *aDst, unsigned int aBytes);
		virtual unsigned int length();
		virtual void seek(int aOffset);
		virtual unsigned int pos();
		virtual bool seek64(int64_t aOffset);
		virtual const unsigned char * getMemPtr();
		virtual ~MemoryFile();
		MemoryFile();
		result openMem(const unsigned char *aData, unsigned int aDataLength, bool aCopy=false, bool aTakeOwnership=true);
		result openToMem(const char *aFilename);
		result openFileToMem(File *aFile);
	};
};

#endif
