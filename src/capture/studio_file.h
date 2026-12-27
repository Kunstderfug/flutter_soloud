#pragma once

#include "fork/studio_codec_types.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

// File access for the capture writer and the Studio codecs. Paths are UTF-8 on
// every platform.
FILE *openStudioFile(const std::string &path, const char *mode);
bool removeStudioFile(const std::string &path);
// 64-bit seek and tell (long is 32 bits on Windows).
bool seekStudioFile(FILE *file, int64_t offset, int origin);
int64_t tellStudioFile(FILE *file);
// studioCodecDiskFull, studioCodecResourceLimit or studioCodecIoError for the
// errno left by a failed call.
StudioCodecResult studioFileErrorFromErrno(int error);

// A file being written that remembers its first failure, including one that
// only shows up at flush or close.
class StudioOutputFile
{
public:
    StudioOutputFile() = default;
    ~StudioOutputFile();
    StudioOutputFile(const StudioOutputFile &) = delete;
    StudioOutputFile &operator=(const StudioOutputFile &) = delete;

    StudioCodecResult open(const std::string &path);
    bool write(const void *data, size_t size);
    bool flush();
    bool seek(uint64_t offset);
    bool tell(uint64_t *offset);
    // Closes the file if open; false when this or anything before it failed.
    bool close();
    bool isOpen() const { return mFile != nullptr; }
    StudioCodecResult error() const { return mError; }

private:
    bool fail(int error);

    FILE *mFile = nullptr;
    StudioCodecResult mError = studioCodecOk;
};

#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
enum StudioFileOperation
{
    studioFileWrite,
    studioFileFlush,
    studioFileSeek,
    studioFileClose,
};
// Returns the errno to fail with, or 0 to carry on. Set to nullptr to clear.
extern int (*studioFileFaultForTesting)(StudioFileOperation operation);
#endif
