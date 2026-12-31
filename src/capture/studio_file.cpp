#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__ANDROID__)
#include <android/api-level.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#include "studio_file.h"

#include <atomic>
#include <cerrno>
#include <cstring>

#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
int (*studioFileFaultForTesting)(StudioFileOperation) = nullptr;
#define STUDIO_FILE_FAULT(operation)                                  \
    if (studioFileFaultForTesting != nullptr)                         \
    {                                                                 \
        const int injected = studioFileFaultForTesting(operation);    \
        if (injected != 0)                                            \
            return fail(injected);                                    \
    }
#else
#define STUDIO_FILE_FAULT(operation)
#endif

namespace
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    int injectedFault(StudioFileOperation operation)
    {
        return studioFileFaultForTesting != nullptr
                   ? studioFileFaultForTesting(operation)
                   : 0;
    }
#define STUDIO_FILE_INJECTED(operation) injectedFault(operation)
#else
#define STUDIO_FILE_INJECTED(operation) 0
#endif

    // A name no other file has, unless a crash left one behind: the caller
    // then asks again.
    std::string temporaryName()
    {
        static std::atomic<unsigned int> counter{0};
#ifdef _WIN32
        const int process = _getpid();
#else
        const long process = static_cast<long>(getpid());
#endif
        return ".studio-" + std::to_string(process) + "-" +
               std::to_string(counter.fetch_add(1)) + ".part";
    }
    constexpr int temporaryNameTries = 100;
}

#ifdef _WIN32
namespace
{
    // Empty when the text is not valid UTF-8.
    std::wstring wideFromUtf8(const std::string &text)
    {
        const int length = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1, nullptr, 0);
        if (length <= 1)
            return std::wstring();
        std::wstring wide(static_cast<size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1,
                            &wide[0], length);
        wide.resize(static_cast<size_t>(length) - 1);
        return wide;
    }

    uint64_t fileIndex(const BY_HANDLE_FILE_INFORMATION &information)
    {
        return (static_cast<uint64_t>(information.nFileIndexHigh) << 32) |
               information.nFileIndexLow;
    }

    bool fileInformation(const std::string &path,
                         BY_HANDLE_FILE_INFORMATION *information)
    {
        const std::wstring widePath = wideFromUtf8(path);
        if (widePath.empty())
            return false;
        const HANDLE handle = CreateFileW(
            widePath.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        const bool known =
            GetFileInformationByHandle(handle, information) != 0;
        CloseHandle(handle);
        return known;
    }
}
#endif

FILE *openStudioFile(const std::string &path, const char *mode)
{
    if (path.empty())
        return nullptr;
#ifdef _WIN32
    const std::wstring widePath = wideFromUtf8(path);
    const std::wstring wideMode = wideFromUtf8(mode);
    if (widePath.empty() || wideMode.empty())
    {
        errno = EINVAL;
        return nullptr;
    }
    return _wfopen(widePath.c_str(), wideMode.c_str());
#else
    return fopen(path.c_str(), mode);
#endif
}

#ifdef _WIN32
namespace
{
    int errnoFromWindows(DWORD error)
    {
        switch (error)
        {
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:
            return EEXIST;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_NAME:
            return ENOENT;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_WRITE_PROTECT:
            return EACCES;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return ENOSPC;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
            return ENOMEM;
        case ERROR_TOO_MANY_OPEN_FILES:
            return EMFILE;
        default:
            return EIO;
        }
    }

    // The argument that renames an open file to [path], failing if anything
    // is there. Empty when the path cannot be used.
    std::vector<unsigned char> renameArgument(const std::wstring &path)
    {
        const DWORD size =
            GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (size == 0)
            return {};
        std::wstring full(size, L'\0');
        const DWORD length =
            GetFullPathNameW(path.c_str(), size, &full[0], nullptr);
        if (length == 0 || length >= size)
            return {};
        const size_t bytes = static_cast<size_t>(length) * sizeof(wchar_t);
        // The structure ends in one character already, for the final zero.
        std::vector<unsigned char> argument(sizeof(FILE_RENAME_INFO) + bytes);
        auto *info = reinterpret_cast<FILE_RENAME_INFO *>(argument.data());
        info->ReplaceIfExists = FALSE;
        info->RootDirectory = nullptr;
        info->FileNameLength = static_cast<DWORD>(bytes);
        memcpy(info->FileName, full.c_str(), bytes);
        return argument;
    }

    // A FILE of its own on the open file, or nullptr with errno set.
    FILE *streamOn(HANDLE file)
    {
        HANDLE copy = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), file, GetCurrentProcess(),
                             &copy, 0, FALSE, DUPLICATE_SAME_ACCESS))
        {
            errno = errnoFromWindows(GetLastError());
            return nullptr;
        }
        const int descriptor = _open_osfhandle(
            reinterpret_cast<intptr_t>(copy), _O_BINARY | _O_NOINHERIT);
        if (descriptor < 0)
        {
            CloseHandle(copy);
            errno = EMFILE;
            return nullptr;
        }
        FILE *stream = _fdopen(descriptor, "w+b");
        if (stream == nullptr)
        {
            const int error = errno;
            _close(descriptor);
            errno = error;
        }
        return stream;
    }
}

FILE *createStudioFile(const std::string &path, StudioFileCreation creation,
                       StudioFilePin *pin)
{
    pin->release();
    const int injected = STUDIO_FILE_INJECTED(studioFileOpen);
    if (injected != 0)
    {
        errno = injected;
        return nullptr;
    }
    std::wstring name = wideFromUtf8(path);
    if (name.empty())
    {
        errno = path.empty() ? ENOENT : EINVAL;
        return nullptr;
    }
    const bool published = creation == studioFilePublished;
    std::wstring folder;
    if (published)
    {
        if (studioFileExists(path))
        {
            errno = EEXIST;
            return nullptr;
        }
        pin->mRename = renameArgument(name);
        if (pin->mRename.empty())
        {
            errno = EINVAL;
            return nullptr;
        }
        const size_t end = name.find_last_of(L"/\\:");
        folder = name.substr(0, end == std::wstring::npos ? 0 : end + 1);
    }
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD error = 0;
    for (int i = 0; i < (published ? temporaryNameTries : 1); ++i)
    {
        if (published)
            name = folder + wideFromUtf8(temporaryName());
        // Standalone temp files (studioFilePublished) need DELETE for
        // handle-based rename and cleanup. Live capture files omit DELETE at
        // open time so readers without FILE_SHARE_DELETE (such as Dart's
        // _wopen) can still read the growing or paused WAV; cleanup acquires
        // DELETE from the same open handle via ReOpenFile.
        const DWORD access = published
            ? (GENERIC_READ | GENERIC_WRITE | DELETE)
            : (GENERIC_READ | GENERIC_WRITE);
        file = CreateFileW(
            name.c_str(), access,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            creation == studioFileReplace ? CREATE_ALWAYS : CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        error = file == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (errnoFromWindows(error) != EEXIST)
            break;
    }
    if (file == INVALID_HANDLE_VALUE)
    {
        pin->release();
        errno = errnoFromWindows(error);
        return nullptr;
    }
    pin->mFile = file;
    FILE *stream = streamOn(file);
    if (stream == nullptr)
    {
        const int failure = errno;
        pin->remove();
        errno = failure;
    }
    return stream;
}

bool StudioFilePin::remove() noexcept
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    ++removalsForTesting;
#endif
    FILE_DISPOSITION_INFO disposition;
    disposition.DeleteFile = TRUE;
    bool removed = false;
    if (mFile != nullptr)
    {
        HANDLE target = mFile;
        HANDLE reopened = INVALID_HANDLE_VALUE;
        if (mRename.empty())
        {
            reopened = ReOpenFile(
                mFile, DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
            target = reopened;
        }
        if (target != INVALID_HANDLE_VALUE)
            removed = SetFileInformationByHandle(
                          target, FileDispositionInfo, &disposition,
                          sizeof(disposition)) != 0;
        if (reopened != INVALID_HANDLE_VALUE)
            CloseHandle(reopened);
    }
    release();
    return removed;
}

int StudioFilePin::publish() noexcept
{
    if (mFile != nullptr && !mRename.empty())
    {
        const int injected = STUDIO_FILE_INJECTED(studioFilePublish);
        if (injected != 0)
            return injected;
        if (!SetFileInformationByHandle(mFile, FileRenameInfo, mRename.data(),
                                        static_cast<DWORD>(mRename.size())))
            return errnoFromWindows(GetLastError());
    }
    release();
    return 0;
}

void StudioFilePin::release() noexcept
{
    if (mFile != nullptr)
        CloseHandle(mFile);
    mFile = nullptr;
    mRename.clear();
}
#else
namespace
{
    bool isSameFile(const struct stat &a, const struct stat &b)
    {
        return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
    }

    // Closes the descriptor without losing the errno of what went wrong.
    void closeQuietly(int *descriptor) noexcept
    {
        const int error = errno;
        if (*descriptor >= 0)
            ::close(*descriptor);
        *descriptor = -1;
        errno = error;
    }

    // A FILE of its own on the open file, or nullptr with errno set.
    FILE *streamOn(int file)
    {
#ifdef __EMSCRIPTEN__
        int descriptor = dup(file);
#else
        int descriptor = fcntl(file, F_DUPFD_CLOEXEC, 0);
#endif
        if (descriptor < 0)
            return nullptr;
        FILE *stream = fdopen(descriptor, "w+b");
        if (stream == nullptr)
            closeQuietly(&descriptor);
        return stream;
    }

    // Renames within the folder in one step, or fails with EEXIST when anything
    // has the new name. Not link() and unlink(): Android does not let apps make
    // hard links.
    int renameToNewName(int folder, const char *from, const char *to) noexcept
    {
#if defined(__APPLE__)
        return renameatx_np(folder, from, folder, to, RENAME_EXCL) == 0
                   ? 0
                   : errno;
#elif defined(__linux__) && defined(__NR_renameat2)
#if defined(__ANDROID__)
        // Before Android 11 the system may end an app that makes this call.
        if (android_get_device_api_level() < 30)
            return ENOSYS;
#endif
        constexpr unsigned int noReplace = 1; // RENAME_NOREPLACE
        return syscall(__NR_renameat2, folder, from, folder, to, noReplace) ==
                       0
                   ? 0
                   : errno;
#else
        (void)folder;
        (void)from;
        (void)to;
        return ENOSYS;
#endif
    }

    // Whether the disk or the system has no such rename, as with exFAT cards.
    bool cannotRenameToNewName(int error)
    {
        return error == ENOSYS || error == EINVAL || error == ENOTSUP ||
               error == EOPNOTSUPP || error == EPERM;
    }
}

FILE *createStudioFile(const std::string &path, StudioFileCreation creation,
                       StudioFilePin *pin)
{
    pin->release();
    const int injected = STUDIO_FILE_INJECTED(studioFileOpen);
    if (injected != 0)
    {
        errno = injected;
        return nullptr;
    }
    if (path.empty())
    {
        errno = ENOENT;
        return nullptr;
    }
    const size_t slash = path.rfind('/');
    const std::string folder = slash == std::string::npos ? "."
                               : slash == 0               ? "/"
                                            : path.substr(0, slash);
    pin->mName = slash == std::string::npos ? path : path.substr(slash + 1);
    if (pin->mName.empty())
    {
        errno = EISDIR;
        return nullptr;
    }
    pin->mFolder = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (pin->mFolder < 0)
    {
        // The first exports could always write to a file whose folder the app
        // may not open, such as one the user picked in a save panel.
        if (creation != studioFileReplace)
            return nullptr;
        pin->mFolder = AT_FDCWD;
        pin->mName = path;
    }
    const bool published = creation == studioFilePublished;
    if (published)
    {
        struct stat there;
        const bool taken = fstatat(pin->mFolder, pin->mName.c_str(), &there,
                                   AT_SYMLINK_NOFOLLOW) == 0;
        if (taken || errno != ENOENT)
        {
            const int error = taken ? EEXIST : errno;
            pin->release();
            errno = error;
            return nullptr;
        }
        pin->mFinalName.swap(pin->mName);
    }
    for (int i = 0; i < (published ? temporaryNameTries : 1); ++i)
    {
        if (published)
            pin->mName = temporaryName();
        pin->mFile = openat(
            pin->mFolder, pin->mName.c_str(),
            O_RDWR | O_CREAT |
                (creation == studioFileReplace ? O_TRUNC : O_EXCL) | O_CLOEXEC,
            0666);
        if (pin->mFile >= 0 || errno != EEXIST)
            break;
    }
    FILE *stream = pin->mFile >= 0 ? streamOn(pin->mFile) : nullptr;
    if (stream == nullptr)
    {
        const int error = errno;
        pin->remove();
        errno = error;
    }
    return stream;
}

bool StudioFilePin::holdsFileNamed(const std::string &name) const noexcept
{
    struct stat held;
    struct stat there;
    return mFile >= 0 && fstat(mFile, &held) == 0 &&
           fstatat(mFolder, name.c_str(), &there, AT_SYMLINK_NOFOLLOW) == 0 &&
           isSameFile(held, there);
}

bool StudioFilePin::remove() noexcept
{
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    ++removalsForTesting;
#endif
    const bool removed =
        holdsFileNamed(mName) && unlinkat(mFolder, mName.c_str(), 0) == 0;
    release();
    return removed;
}

int StudioFilePin::publish() noexcept
{
    if (mFile >= 0 && !mFinalName.empty())
    {
        int error = STUDIO_FILE_INJECTED(studioFilePublish);
        if (error == 0)
            error = holdsFileNamed(mName)
                        ? renameToNewName(mFolder, mName.c_str(),
                                          mFinalName.c_str())
                        : EIO;
        if (cannotRenameToNewName(error))
            error = publishCopy();
        if (error != 0)
            return error;
    }
    release();
    return 0;
}

// For disks that cannot rename without replacing: creates the real file, which
// fails if anything is there, and copies the finished one into it. The one case
// in which a failure has a file at the real path to delete, this one's own.
int StudioFilePin::publishCopy() noexcept
{
    StudioFilePin copy;
    copy.mName.swap(mFinalName);
    copy.mFolder = mFolder;
    copy.mFile = openat(mFolder, copy.mName.c_str(),
                        O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    int error = copy.mFile < 0 ? errno : 0;
    char block[16384];
    off_t offset = 0;
    while (error == 0)
    {
        error = STUDIO_FILE_INJECTED(studioFileCopy);
        if (error != 0)
            break;
        const ssize_t count = pread(mFile, block, sizeof(block), offset);
        if (count == 0)
            break;
        if (count < 0)
        {
            error = errno == EINTR ? 0 : errno;
            continue;
        }
        // A short write only moves the offset less far.
        const ssize_t written =
            pwrite(copy.mFile, block, static_cast<size_t>(count), offset);
        if (written > 0)
            offset += written;
        else if (written == 0)
            error = EIO;
        else if (errno != EINTR)
            error = errno;
    }
    // Some disks only tell when the file is closed that it did not fit. The
    // copy stays held meanwhile, to be deleted then.
    if (error == 0)
    {
        const int closing = dup(copy.mFile);
        if (closing < 0 || ::close(closing) != 0)
            error = errno;
    }
    if (error == 0 && !copy.holdsFileNamed(copy.mName))
        error = EEXIST;
    if (error != 0 && copy.mFile >= 0 && copy.holdsFileNamed(copy.mName))
        unlinkat(mFolder, copy.mName.c_str(), 0);
    copy.mFolder = -1; // This pin's own.
    mFinalName.swap(copy.mName);
    if (error == 0)
        remove();
    return error;
}

void StudioFilePin::release() noexcept
{
    closeQuietly(&mFile);
    closeQuietly(&mFolder);
    mName.clear();
    mFinalName.clear();
}
#endif

bool studioFileExists(const std::string &path)
{
#ifdef _WIN32
    const std::wstring widePath = wideFromUtf8(path);
    return !widePath.empty() &&
           GetFileAttributesW(widePath.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat status;
    return lstat(path.c_str(), &status) == 0;
#endif
}

bool isSameStudioFile(const std::string &first, const std::string &second)
{
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION a;
    BY_HANDLE_FILE_INFORMATION b;
    return fileInformation(first, &a) && fileInformation(second, &b) &&
           a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
           fileIndex(a) == fileIndex(b);
#else
    struct stat a;
    struct stat b;
    return stat(first.c_str(), &a) == 0 && stat(second.c_str(), &b) == 0 &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
#endif
}

bool seekStudioFile(FILE *file, int64_t offset, int origin)
{
#ifdef _WIN32
    return _fseeki64(file, offset, origin) == 0;
#else
    return fseeko(file, static_cast<off_t>(offset), origin) == 0;
#endif
}

int64_t tellStudioFile(FILE *file)
{
#ifdef _WIN32
    return _ftelli64(file);
#else
    return static_cast<int64_t>(ftello(file));
#endif
}

StudioCodecResult studioFileErrorFromErrno(int error)
{
    if (error == ENOSPC)
        return studioCodecDiskFull;
#ifdef EDQUOT
    if (error == EDQUOT)
        return studioCodecDiskFull;
#endif
    if (error == EEXIST)
        return studioCodecInvalidArgument;
    if (error == ENOMEM || error == EMFILE || error == ENFILE)
        return studioCodecResourceLimit;
    return studioCodecIoError;
}

StudioOutputFile::~StudioOutputFile()
{
    discard();
}

void StudioOutputFile::discard() noexcept
{
    // Closed first: Windows deletes a file with its last handle.
    if (mFile != nullptr)
        fclose(mFile);
    mFile = nullptr;
    mPin.remove();
}

bool StudioOutputFile::fail(int error)
{
    if (mError == studioCodecOk)
        mError = studioFileErrorFromErrno(error);
    return false;
}

StudioCodecResult StudioOutputFile::open(const std::string &path,
                                         StudioFileCreation creation)
{
    discard();
    mError = studioCodecOk;
    errno = 0;
    mFile = createStudioFile(path, creation, &mPin);
    if (mFile == nullptr)
        fail(errno);
    return mError;
}

bool StudioOutputFile::write(const void *data, size_t size)
{
    if (mFile == nullptr || mError != studioCodecOk)
        return false;
    STUDIO_FILE_FAULT(studioFileWrite)
    errno = 0;
    return fwrite(data, 1, size, mFile) == size || fail(errno);
}

bool StudioOutputFile::flush()
{
    if (mFile == nullptr || mError != studioCodecOk)
        return false;
    STUDIO_FILE_FAULT(studioFileFlush)
    errno = 0;
    return fflush(mFile) == 0 || fail(errno);
}

bool StudioOutputFile::seek(uint64_t offset)
{
    if (mFile == nullptr || mError != studioCodecOk)
        return false;
    STUDIO_FILE_FAULT(studioFileSeek)
    errno = 0;
    return seekStudioFile(mFile, static_cast<int64_t>(offset), SEEK_SET) ||
           fail(errno);
}

bool StudioOutputFile::tell(uint64_t *offset)
{
    if (mFile == nullptr || mError != studioCodecOk)
        return false;
    errno = 0;
    const int64_t position = tellStudioFile(mFile);
    if (position < 0)
        return fail(errno);
    *offset = static_cast<uint64_t>(position);
    return true;
}

bool StudioOutputFile::close()
{
    if (mFile == nullptr)
        return mError == studioCodecOk;
    errno = 0;
    // fclose() releases the file even when it fails.
    const bool closed = fclose(mFile) == 0;
    const int error = errno;
    mFile = nullptr;
    STUDIO_FILE_FAULT(studioFileClose)
    if (!closed)
        fail(error);
    return mError == studioCodecOk;
}

bool StudioOutputFile::commit()
{
    if (!close())
        return false;
    const int error = mPin.publish();
    return error == 0 || fail(error);
}
