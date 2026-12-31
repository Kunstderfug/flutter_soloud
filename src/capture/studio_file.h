#pragma once

#include "fork/studio_codec_types.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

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
    // New as well, but written under a temporary name in the same folder.
    // Nothing is at the path until StudioFilePin::publish() moves the finished
    // file there, and a failure only ever has the temporary file to delete.
    studioFilePublished,
};

// Holds on to a file this code created, so that cleaning up deletes that file
// and never another one somebody has put in its place.
//
// Windows deletes through the handle that created the file. No path is looked
// up again, so there is nothing to mistake.
//
// POSIX can only delete by name: there is no funlink(fd). The pin therefore
// keeps two descriptors open, the folder's and the file's own, also after the
// FILE is closed. While the file is held its inode number cannot be given to
// another file, and the name is looked up in the folder the file was created
// in, wherever that folder has been moved. remove() compares the two and
// deletes the name only if it is still this file. What remains is another
// program replacing the file between that comparison and the unlinkat() right
// after it. Studio rules that out for a take, which has to be at its final path
// while it records to survive a crash: its staging folder belongs to whoever
// holds the job.lock there. The Studio encoders do not depend on that, as they
// use studioFilePublished.
class StudioFilePin
{
public:
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    static inline thread_local unsigned removalsForTesting = 0;
#endif
    StudioFilePin() = default;
    ~StudioFilePin() { release(); }
    StudioFilePin(const StudioFilePin &) = delete;
    StudioFilePin &operator=(const StudioFilePin &) = delete;

    // Deletes the file, unless something else is at its name by now, and lets
    // go of it. Close the FILE first: on Windows the file only goes with the
    // last handle. False when nothing was deleted.
    bool remove() noexcept;
    // Keeps the file. One made with studioFilePublished moves to its real path
    // in one step that fails with EEXIST rather than replace anything. Returns
    // 0, or an errno with the file still held, for remove(). Close the FILE
    // first, so that everything is in it.
    int publish() noexcept;
    // Lets go of the file, which stays where it is.
    void release() noexcept;

private:
    friend FILE *createStudioFile(const std::string &path,
                                  StudioFileCreation creation,
                                  StudioFilePin *pin);
#ifdef _WIN32
    void *mFile = nullptr;
    // What the system call that moves the file takes; empty when it is at its
    // real path already.
    std::vector<unsigned char> mRename;
#else
    bool holdsFileNamed(const std::string &name) const noexcept;
    int publishCopy() noexcept;

    int mFolder = -1;
    int mFile = -1;
    std::string mName;
    // The real name of a file under a temporary one, otherwise empty.
    std::string mFinalName;
#endif
};

// Opens an output file for writing and reading back, held by [pin], which lets
// go of what it held before. Fails without leaving a new file behind.
FILE *createStudioFile(const std::string &path, StudioFileCreation creation,
                       StudioFilePin *pin);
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
// only shows up at flush or close. A file nobody committed is discarded with it.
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
    // Closes the file and keeps it, moving it to its real path if it is under a
    // temporary name. False when this or anything before it failed; the file
    // is then still there to discard.
    bool commit();
    // Closes the file if open and deletes it, unless another file has taken
    // its place. Does nothing once the file is committed.
    void discard() noexcept;
    bool isOpen() const { return mFile != nullptr; }
    StudioCodecResult error() const { return mError; }

private:
    bool close();
    bool fail(int error);

    FILE *mFile = nullptr;
    StudioFilePin mPin;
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
    // Right before a finished file moves to its real path. ENOTSUP is a disk
    // that cannot move without replacing, which makes it a copy.
    studioFilePublish,
    // Before each block of that copy.
    studioFileCopy,
};
// Returns the errno to fail with, or 0 to carry on. Set to nullptr to clear.
extern int (*studioFileFaultForTesting)(StudioFileOperation operation);
#endif
