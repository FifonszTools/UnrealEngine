// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include <dna3/Fragment.h>
#include <dna3/Types.h>

#include <pma/ScopedPtr.h>
#include <trio/Stream.h>
#include <trio/streams/FileStream.h>
#include <trio/types/Parameters.h>
#include <trio/types/Status.h>

#include <n2io/Macros.h>
#include <n2io/TypeDefs.h>
#include <n2io/Utils.h>

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#else
    #include <cerrno>
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif
N2IO_IGNORE_STDLIB_WARNINGS_POP

// Whole-file byte helpers: the reads and writes on trio::FileStream (UTF-8
// paths + project allocator), the part file on the system's own calls for
// what the stream has none of - an exclusive creation, a flush to the
// device, a move. Reads land in a std::vector because the converters take
// raw input bytes. The DNA / RDF / RAF readers' verdict - their parse status, and
// the stream failure a reader folds into it - is sc::Status, read by the
// converters after reader->read(); nothing here reports through it.

namespace dna3tools {

// A transfer's verdict: its trio::Result passing with every requested byte
// moved; one short of the request is a refusal.
inline bool transferred(const trio::Result& result, std::size_t size) {
    return result && (bytesOf(result) == size);
}

// A stream's size as a buffer length. A null `length` and a size std::size_t
// cannot hold are refused, `*length` then left as it was.
N2IO_IGNORE_USELESS_CAST_PUSH
inline bool lengthOf(std::uint64_t size, std::size_t* length) {
    if (length == nullptr) {
        return false;
    }
    const std::size_t narrowed = static_cast<std::size_t>(size);
    if (static_cast<std::uint64_t>(narrowed) != size) {
        return false;
    }
    *length = narrowed;
    return true;
}
N2IO_IGNORE_USELESS_CAST_POP

// What a caller does of an image at a file version above the newest this
// build types: one that only reads it reads it; one that writes it back
// refuses it.
enum class NewerImage {
    Read,
    Refused
};

// `subject`'s file version `stated`, above the newest this build types,
// stated under `caller` with what the caller does of it.
inline void noteNewerFileVersion(const char* caller, const char* subject, n2io::VersionType stated, NewerImage image) {
    const auto latest = static_cast<n2io::VersionType>(dna3::FileVersion::latest);
    std::fprintf(stderr,
                 "%s: %s states file version %u.%u; this build types none above %u.%u and %s\n",
                 caller,
                 subject,
                 static_cast<unsigned>(n2io::high16(stated)),
                 static_cast<unsigned>(n2io::low16(stated)),
                 static_cast<unsigned>(n2io::high16(latest)),
                 static_cast<unsigned>(n2io::low16(latest)),
                 image == NewerImage::Read ? "reads it as stored, a unit it does not declare left unread" : "refuses it");
}

// Whether the load of `subject` answered NewerFileVersion - the image
// stands as stored, at a file version above the newest this build types -
// noted under `caller`. A reader notes it behind the structural gate: an
// image that gate refuses is a refusal, nothing of it read. Any other answer
// prints nothing.
inline bool noteNewerFileVersion(const char* caller, const char* subject, const dna3::Result& loaded, NewerImage image) {
    if (loaded.status != dna3::Status::NewerFileVersion) {
        return false;
    }
    noteNewerFileVersion(caller, subject, static_cast<n2io::VersionType>(loaded.data), image);
    return true;
}

// A null `outBytes` is refused; a refusal leaves `*outBytes` as it was.
inline bool readFileBytes(const std::string& path, std::vector<char>* outBytes) {
    if (outBytes == nullptr) {
        return false;
    }
    auto file = pma::makeScoped<trio::FileStream>(path.c_str(), trio::AccessMode::Read, trio::OpenMode::Binary);
    if (!file->open()) {
        return false;
    }
    std::size_t length = 0u;
    if (!lengthOf(file->size(), &length)) {
        return false;
    }
    std::vector<char> bytes(length);
    const bool read = bytes.empty() || transferred(file->read(bytes.data(), bytes.size()), bytes.size());
    const trio::Result closed = file->close();
    if (!read || !closed) {
        return false;
    }
    outBytes->swap(bytes);
    return true;
}

// A refused write or close leaves the destination as trio::FileStream leaves it.
inline bool writeFileBytes(const std::string& path, const char* data, std::size_t size) {
    auto file = pma::makeScoped<trio::FileStream>(path.c_str(), trio::AccessMode::Write, trio::OpenMode::Binary);
    if (!file->open()) {
        return false;
    }
    const bool written = (size == 0u) || transferred(file->write(data, size), size);
    const trio::Result closed = file->close();
    return written && closed;
}

inline bool writeFileBytes(const std::string& path, const std::vector<char>& bytes) {
    return writeFileBytes(path, bytes.data(), bytes.size());
}

// `source` rewound and read whole. A null `source` or `outBytes`, a failing
// seek or read, a size std::size_t cannot hold and fewer bytes delivered than
// its size are refused, `*outBytes` then left as it was.
inline bool readStreamBytes(trio::BoundedIOStream* source, std::vector<char>* outBytes) {
    if ((source == nullptr) || (outBytes == nullptr) || !source->seek(0u)) {
        return false;
    }
    std::size_t length = 0u;
    if (!lengthOf(source->size(), &length)) {
        return false;
    }
    std::vector<char> bytes(length);
    if (!bytes.empty() && !transferred(source->read(bytes.data(), bytes.size()), bytes.size())) {
        return false;
    }
    outBytes->swap(bytes);
    return true;
}

// Copies a converter's result out to disk: readStreamBytes ahead of the
// destination's opening, so a refused source leaves the destination as it
// was.
inline bool writeFileFromStream(const std::string& path, trio::BoundedIOStream* source) {
    std::vector<char> bytes;
    return readStreamBytes(source, &bytes) && writeFileBytes(path, bytes);
}

#if defined(_WIN32)
// A UTF-8 path as the wide one trio::FileStream opens where TRiO is built
// with TRIO_UNICODE, its WIN32 default.
inline std::wstring widePath(const std::string& path) {
    const int length = static_cast<int>(path.size());
    const int wideLength = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), length, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(wideLength > 0 ? wideLength : 0), L'\0');
    if (wideLength > 0) {
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), length, &wide[0], wideLength);
    }
    return wide;
}
#endif

// Whether `path` names nothing: no file, no directory, no link. A path whose
// state the system does not tell names something, so its caller refuses it
// rather than write where a file may stand.
inline bool namesNothing(const std::string& path) {
#if defined(_WIN32)
    if (GetFileAttributesW(widePath(path).c_str()) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    const DWORD error = GetLastError();
    return (error == ERROR_FILE_NOT_FOUND) || (error == ERROR_PATH_NOT_FOUND);
#else
    struct stat info{};
    return (::lstat(path.c_str(), &info) != 0) && (errno == ENOENT);
#endif
}

// The file a result is written to beside `path`, `path` + ".part", and moved
// onto `path` from: nothing is ever written into the file `path` names, so it
// stands byte for byte until the move and after any refusal. The object holds
// the part file open from create() to the move and writes and flushes it
// through that handle. On Windows it moves and removes it through the handle
// too, which shares the file for reading alone, so no other process removes
// or renames it: the name is the object's until the handle closes. On POSIX
// a file is moved and removed by its name, which is anyone's to unlink, so
// ahead of rename(2) and of unlink(2) the name is compared with the handle
// (device and inode), and a name that is another file is neither moved nor
// removed; a file put under the name between that comparison and the call
// is the one moved or removed - the window POSIX leaves, and outside it the
// object removes no file but the part file it made.
class PartFile {
public:
    // create()'s verdict: Made, Standing where the part file's name names
    // something, Mode where the permission bits of the file `path` names
    // are not told or not taken by the part file, else the system's reason
    // for making none.
    enum class Created {
        Made,
        Standing,
        Name,
        Directory,
        Permission,
        Mode,
        Refused
    };

    explicit PartFile(const std::string& path_) :
        path{path_},
        part{path_ + ".part"},
        file{noFile()},
        made{false} {
    }

    ~PartFile() {
        discard();
    }

    PartFile(const PartFile&) = delete;
    PartFile& operator=(const PartFile&) = delete;

    const std::string& name() const {
        return part;
    }

    // Makes the part file where its name names nothing - of two objects on
    // one `path` one makes it, and a file, directory or link found there is
    // Standing and left as it was - with, where the system has them, the
    // permission bits of the file `path` names, a link there read through.
    // An object makes one part file in its life: a call behind the one that
    // made it is Refused, moved, removed or held as that file may be.
    Created create() {
        if (made) {
            return Created::Refused;
        }
#if defined(_WIN32)
        const std::wstring wide = widePath(part);
        file = CreateFileW(wide.c_str(),
                           GENERIC_WRITE | DELETE,
                           FILE_SHARE_READ,
                           nullptr,
                           CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
        if (file != noFile()) {
            made = true;
            return Created::Made;
        }
        switch (GetLastError()) {
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:
            return Created::Standing;
        case ERROR_INVALID_NAME:
        case ERROR_FILENAME_EXCED_RANGE:
            return Created::Name;
        case ERROR_PATH_NOT_FOUND:
        case ERROR_DIRECTORY:
            // The answer for a path longer than the system takes too.
            return directoryStands(wide) ? Created::Name : Created::Directory;
        case ERROR_ACCESS_DENIED:
            // The answer for a directory standing under the name too.
            return GetFileAttributesW(wide.c_str()) != INVALID_FILE_ATTRIBUTES ? Created::Standing : Created::Permission;
        default:
            return Created::Refused;
        }
#else
        file = ::open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (file == noFile()) {
            switch (errno) {
            case EEXIST:
                return Created::Standing;
            case ENAMETOOLONG:
                return Created::Name;
            case ENOENT:
            case ENOTDIR:
                return Created::Directory;
            case EACCES:
            case EPERM:
            case EROFS:
                return Created::Permission;
            default:
                return Created::Refused;
            }
        }
        made = true;
        // Only a `path` naming nothing leaves the part file the bits it was
        // made with: a file there whose bits the system does not tell is
        // not replaced under other ones.
        struct stat replaced{};
        const bool permitted =
            (::stat(path.c_str(), &replaced) == 0) ? (::fchmod(file, replaced.st_mode & 07777u) == 0) : (errno == ENOENT);
        if (!permitted) {
            discard();
            return Created::Mode;
        }
        return Created::Made;
#endif
    }

    // `source` read whole (readStreamBytes), written to the part file and
    // flushed to its device, then the part file moved onto `path` in one
    // step, replacing a file `path` names: `path` names the earlier file or
    // the moved one at every instant. A refusal - ahead of create(), the
    // source, a file at `path` its user may not write, the write or the
    // flush, a name that is no longer the part file's, a directory at
    // `path`, a file the system does not let go - removes the part file.
    bool moveOnto(trio::BoundedIOStream* source) {
        std::vector<char> bytes;
        const bool moved = (file != noFile()) && readStreamBytes(source, &bytes) && writable() && written(bytes) && renamed();
        if (moved) {
            close();
        } else {
            discard();
        }
        return moved;
    }

private:
#if defined(_WIN32)
    using File = HANDLE;

    static File noFile() {
        return INVALID_HANDLE_VALUE;
    }

    // Whether the directory `wide` names a file in stands; a path naming
    // none is of the working directory.
    static bool directoryStands(const std::wstring& wide) {
        const std::size_t end = wide.find_last_of(L"\\/");
        if (end == std::wstring::npos) {
            return true;
        }
        const DWORD attributes = GetFileAttributesW(wide.substr(0u, end + 1u).c_str());
        return (attributes != INVALID_FILE_ATTRIBUTES) && ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0u);
    }

    bool written(const std::vector<char>& bytes) {
        std::size_t done = 0u;
        while (done < bytes.size()) {
            const std::size_t chunk = std::min<std::size_t>(bytes.size() - done, 0x40000000u);
            DWORD taken = 0u;
            if ((WriteFile(file, bytes.data() + done, static_cast<DWORD>(chunk), &taken, nullptr) == 0) || (taken == 0u)) {
                return false;
            }
            done += taken;
        }
        return FlushFileBuffers(file) != 0;
    }

    bool renamed() {
        const std::wstring onto = widePath(path);
        const std::size_t nameSize = onto.size() * sizeof(wchar_t);
        // FILE_RENAME_INFO ends in the first character of the name it holds.
        std::vector<FILE_RENAME_INFO> buffer(2u + (nameSize / sizeof(FILE_RENAME_INFO)));
        FILE_RENAME_INFO* const info = buffer.data();
        info->ReplaceIfExists = TRUE;
        info->FileNameLength = static_cast<DWORD>(nameSize);
        std::memcpy(info->FileName, onto.c_str(), nameSize + sizeof(wchar_t));
        const DWORD size = static_cast<DWORD>(buffer.size() * sizeof(FILE_RENAME_INFO));
        return SetFileInformationByHandle(file, FileRenameInfo, info, size) != 0;
    }

    void close() {
        CloseHandle(file);
        file = noFile();
    }

    void discard() {
        if (file != noFile()) {
            FILE_DISPOSITION_INFO disposition = {TRUE};
            SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
            close();
        }
    }
#else
    using File = int;

    static File noFile() {
        return -1;
    }

    bool ownsName() const {
        struct stat held{};
        struct stat named{};
        return (::fstat(file, &held) == 0) && (::lstat(part.c_str(), &named) == 0) && (held.st_dev == named.st_dev) &&
               (held.st_ino == named.st_ino);
    }

    bool written(const std::vector<char>& bytes) {
        std::size_t done = 0u;
        while (done < bytes.size()) {
            const ssize_t taken = ::write(file, bytes.data() + done, bytes.size() - done);
            if (taken > 0) {
                done += static_cast<std::size_t>(taken);
            } else if ((taken == 0) || (errno != EINTR)) {
                return false;
            }
        }
        return ::fsync(file) == 0;
    }

    bool renamed() {
        return ownsName() && (::rename(part.c_str(), path.c_str()) == 0);
    }

    void close() {
        ::close(file);
        file = noFile();
    }

    void discard() {
        if (file != noFile()) {
            if (ownsName()) {
                ::unlink(part.c_str());
            }
            close();
        }
    }
#endif

    // Whether the system lets the running user write the file `path` names,
    // asked as a write into an existing file asks it: by an open of the file
    // for writing, which writes nothing here. The move is not that question
    // - the directory lets any file in it be replaced, whoever owns it and
    // whatever its access list, and the part file takes of the replaced file
    // its permission bits and nothing else. A path naming nothing is the
    // move's to make; a link naming nothing names something (namesNothing)
    // and is refused. Asked once: the move goes by this answer, so a file
    // its user is kept from only behind it is replaced, as the directory
    // lets it be.
    bool writable() const {
#if defined(_WIN32)
        const HANDLE asked = CreateFileW(widePath(path).c_str(),
                                         GENERIC_WRITE,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr,
                                         OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL,
                                         nullptr);
        if (asked == INVALID_HANDLE_VALUE) {
            return namesNothing(path);
        }
        // A write into the path makes its file over the one there, which
        // the system refuses over a hidden or a system file: the opened
        // file's attributes, a link at the path read through.
        BY_HANDLE_FILE_INFORMATION opened{};
        const bool told = GetFileInformationByHandle(asked, &opened) != 0;
        CloseHandle(asked);
        return told && ((opened.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0u);
#else
        // A FIFO no process reads is not waited on. A regular file the
        // system would have the open wait for - a lease another process
        // holds - is waited for, as a write into it waits.
        int asked = ::open(path.c_str(), O_WRONLY | O_NONBLOCK | O_NOCTTY);
        if ((asked == -1) && (errno == EWOULDBLOCK)) {
            struct stat named{};
            if ((::stat(path.c_str(), &named) == 0) && S_ISREG(named.st_mode)) {
                asked = ::open(path.c_str(), O_WRONLY | O_NOCTTY);
            }
        }
        if (asked == -1) {
            return namesNothing(path);
        }
        ::close(asked);
        return true;
#endif
    }

    std::string path;
    std::string part;
    File file;
    bool made;
};

}  // namespace dna3tools
