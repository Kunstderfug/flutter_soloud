#pragma once

#include "fork/studio_codec_types.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

// File access for the capture writer and the Studio codecs. Paths are UTF-8 on
// every platform.
FILE *openStudioFile(const std::string &path, const char *mode);

enum StudioFileCreation
{
    // Fails with EEXIST, touching nothing, when anything is at the path: the
    // system checks and creates in one step, so no spelling of the path, link
    // or letter case can reach an existing file.
    studioFileNew,
    // Overwrites, as the first capture exports always did.
    studioFileReplace,
};

// Which file on disk a path led to when this code created it, so cleaning up
// can never delete a file somebody else put at that path since.
class StudioFileIdentity
{
public:
    bool known() const { return mKnown; }
    // Deletes the file at the path only while it is still the one remembered
    // here, and forgets it either way. The file has to be closed: Windows does
    // not delete open files. False when nothing was deleted.
    bool remove() noexcept;
    void clear() noexcept { mKnown = false; }

private:
    friend FILE *createStudioFile(const std::string &path,
                                  StudioFileCreation creation,
                                  StudioFileIdentity *identity);
    // Takes everything that can throw, before there is a file to lose.
    bool setPath(const std::string &path);
    bool remember(int descriptor) noexcept;

#ifdef _WIN32
    std::wstring mPath;
#else
    std::string mPath;
#endif
    uint64_t mVolume = 0;
    uint64_t mIndex = 0;
    bool mKnown = false;
};

// Opens an output file for writing and reading back, and remembers in
// [identity] which file that is. Fails without leaving a new file behind.
FILE *createStudioFile(const std::string &path, StudioFileCreation creation,
                       StudioFileIdentity *identity);
// Whether anything is at the path, including a link that leads nowhere.
bool studioFileExists(const std::string &path);
// Whether both paths lead to one existing file, however they are spelled.
bool isSameStudioFile(const std::string &first, const std::string &second);
// 64-bit seek and tell (long is 32 bits on Windows).
bool seekStudioFile(FILE *file, int64_t offset, int origin);
int64_t tellStudioFile(FILE *file);
// studioCodecDiskFull, studioCodecResourceLimit or studioCodecIoError for the
// errno left by a failed call; studioCodecInvalidArgument when an output file
// exists already.
StudioCodecResult studioFileErrorFromErrno(int error);

// A file being written that remembers its first failure, including one that
// only shows up at flush or close. A file nobody closed is discarded with it.
class StudioOutputFile
{
public:
    StudioOutputFile() = default;
    ~StudioOutputFile();
    StudioOutputFile(const StudioOutputFile &) = delete;
    StudioOutputFile &operator=(const StudioOutputFile &) = delete;

    StudioCodecResult open(const std::string &path,
                           StudioFileCreation creation = studioFileNew);
    bool write(const void *data, size_t size);
    bool flush();
    bool seek(uint64_t offset);
    bool tell(uint64_t *offset);
    // Closes the file if open; false when this or anything before it failed.
    bool close();
    // Closes the file if open and deletes it, unless another file has taken
    // its place. Also works after close(), until the next open().
    void discard() noexcept;
    bool isOpen() const { return mFile != nullptr; }
    StudioCodecResult error() const { return mError; }

private:
    bool fail(int error);

    FILE *mFile = nullptr;
    StudioFileIdentity mIdentity;
    StudioCodecResult mError = studioCodecOk;
};

#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
enum StudioFileOperation
{
    studioFileOpen,
    studioFileWrite,
    studioFileFlush,
    studioFileSeek,
    studioFileClose,
};
// Returns the errno to fail with, or 0 to carry on. Set to nullptr to clear.
extern int (*studioFileFaultForTesting)(StudioFileOperation operation);
#endif
