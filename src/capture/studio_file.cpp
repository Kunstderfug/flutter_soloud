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
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "studio_file.h"

#include <cerrno>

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

bool StudioFileIdentity::setPath(const std::string &path)
{
    mKnown = false;
#ifdef _WIN32
    mPath = wideFromUtf8(path);
#else
    mPath = path;
#endif
    return !mPath.empty();
}

bool StudioFileIdentity::remember(int descriptor) noexcept
{
#ifdef _WIN32
    const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(descriptor));
    BY_HANDLE_FILE_INFORMATION information;
    mKnown = handle != INVALID_HANDLE_VALUE &&
             GetFileInformationByHandle(handle, &information) != 0;
    if (mKnown)
    {
        mVolume = information.dwVolumeSerialNumber;
        mIndex = fileIndex(information);
    }
#else
    struct stat status;
    mKnown = fstat(descriptor, &status) == 0;
    if (mKnown)
    {
        mVolume = static_cast<uint64_t>(status.st_dev);
        mIndex = static_cast<uint64_t>(status.st_ino);
    }
#endif
    return mKnown;
}

bool StudioFileIdentity::remove() noexcept
{
    if (!mKnown)
        return false;
    mKnown = false;
#ifdef _WIN32
    // Checked and deleted through one handle, so the file that is deleted is
    // the file that was checked. A link is opened itself, not what it leads to.
    const HANDLE handle = CreateFileW(
        mPath.c_str(), DELETE | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION information;
    FILE_DISPOSITION_INFO disposition;
    disposition.DeleteFile = TRUE;
    const bool removed =
        GetFileInformationByHandle(handle, &information) != 0 &&
        information.dwVolumeSerialNumber == mVolume &&
        fileIndex(information) == mIndex &&
        SetFileInformationByHandle(handle, FileDispositionInfo, &disposition,
                                   sizeof(disposition)) != 0;
    CloseHandle(handle);
    return removed;
#else
    struct stat status;
    return lstat(mPath.c_str(), &status) == 0 &&
           static_cast<uint64_t>(status.st_dev) == mVolume &&
           static_cast<uint64_t>(status.st_ino) == mIndex &&
           unlink(mPath.c_str()) == 0;
#endif
}

FILE *createStudioFile(const std::string &path, StudioFileCreation creation,
                       StudioFileIdentity *identity)
{
    const bool usablePath = identity->setPath(path);
#if defined(FLUTTER_SOLOUD_CAPTURE_TESTING)
    if (studioFileFaultForTesting != nullptr)
    {
        const int injected = studioFileFaultForTesting(studioFileOpen);
        if (injected != 0)
        {
            errno = injected;
            return nullptr;
        }
    }
#endif
    if (!usablePath)
    {
        errno = path.empty() ? ENOENT : EINVAL;
        return nullptr;
    }
    const bool replace = creation == studioFileReplace;
#ifdef _WIN32
    int descriptor = -1;
    const int openError = _wsopen_s(
        &descriptor, identity->mPath.c_str(),
        _O_RDWR | _O_CREAT | (replace ? _O_TRUNC : _O_EXCL) | _O_BINARY |
            _O_NOINHERIT,
        _SH_DENYNO, _S_IREAD | _S_IWRITE);
    if (openError != 0)
    {
        errno = openError;
        return nullptr;
    }
#else
    const int descriptor =
        ::open(path.c_str(),
               O_RDWR | O_CREAT | (replace ? O_TRUNC : O_EXCL) | O_CLOEXEC,
               0666);
    if (descriptor < 0)
        return nullptr;
#endif
    identity->remember(descriptor);
#ifdef _WIN32
    FILE *file = _fdopen(descriptor, "w+b");
#else
    FILE *file = fdopen(descriptor, "w+b");
#endif
    if (file == nullptr)
    {
        const int error = errno;
#ifdef _WIN32
        _close(descriptor);
#else
        ::close(descriptor);
#endif
        identity->remove();
        errno = error;
    }
    return file;
}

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
    if (mFile != nullptr)
        discard();
}

void StudioOutputFile::discard() noexcept
{
    // Closed first: Windows does not delete open files.
    if (mFile != nullptr)
        fclose(mFile);
    mFile = nullptr;
    mIdentity.remove();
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
    close();
    mError = studioCodecOk;
    errno = 0;
    mFile = createStudioFile(path, creation, &mIdentity);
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
