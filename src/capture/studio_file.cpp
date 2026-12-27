#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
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

bool removeStudioFile(const std::string &path)
{
    if (path.empty())
        return false;
#ifdef _WIN32
    const std::wstring widePath = wideFromUtf8(path);
    return !widePath.empty() && _wremove(widePath.c_str()) == 0;
#else
    return remove(path.c_str()) == 0;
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
    if (error == ENOMEM || error == EMFILE || error == ENFILE)
        return studioCodecResourceLimit;
    return studioCodecIoError;
}

StudioOutputFile::~StudioOutputFile()
{
    close();
}

bool StudioOutputFile::fail(int error)
{
    if (mError == studioCodecOk)
        mError = studioFileErrorFromErrno(error);
    return false;
}

StudioCodecResult StudioOutputFile::open(const std::string &path)
{
    close();
    mError = studioCodecOk;
    errno = 0;
    mFile = openStudioFile(path, "w+b");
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
