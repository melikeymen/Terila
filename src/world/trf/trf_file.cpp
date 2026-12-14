#include "world/trf/trf_file.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

namespace terila::world::trf {

    namespace {

        std::string system_error_detail(const char* what) {
            return std::string(what) + ": " + std::strerror(errno);
        }

#ifdef _WIN32

        std::string windows_error_detail(const char* what) {
            return std::string(what) + " (windows error " + std::to_string(GetLastError()) + ")";
        }

        std::wstring wide_path(const std::filesystem::path& path) {
            std::wstring text = path.wstring();
            if (text.size() >= 240 && text.rfind(L"\\\\?\\", 0) != 0) {
                text = L"\\\\?\\" + std::filesystem::absolute(path).wstring();
            }
            return text;
        }

        HANDLE raw_handle(void* handle) noexcept {
            return reinterpret_cast<HANDLE>(handle);
        }

        OVERLAPPED offset_only(std::uint64_t offset) noexcept {
            OVERLAPPED overlapped{};
            overlapped.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
            overlapped.OffsetHigh = static_cast<DWORD>(offset >> 32);
            return overlapped;
        }

        // Sets the logical size of a region. _chsize_s grows a file by writing zeroes through
        // it, which allocates every block of a sparse region; SetEndOfFile only moves the end
        // of the file, so the unwritten tail stays unallocated and a region costs what it
        // actually stores.
        std::expected<void, TrfError> set_file_size(HANDLE handle, std::uint64_t size) {
            LARGE_INTEGER target;
            target.QuadPart = static_cast<LONGLONG>(size);
            if (SetFilePointerEx(handle, target, nullptr, FILE_BEGIN) == 0 ||
                SetEndOfFile(handle) == 0) {
                return std::unexpected(make_error(TrfErrorCode::Io,
                    windows_error_detail("cannot size region")));
            }
            return {};
        }

#else

        std::expected<void, TrfError> set_file_size(int fd, std::uint64_t size) {
            if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
                return std::unexpected(make_error(TrfErrorCode::Io,
                    system_error_detail("cannot size region")));
            }
            return {};
        }

#endif

    }

    TrfFile::~TrfFile() {
        close();
    }

    TrfFile::TrfFile(TrfFile&& other) noexcept : handle_(other.handle_) {
#ifdef _WIN32
        other.handle_ = nullptr;
#else
        other.handle_ = -1;
#endif
    }

    TrfFile& TrfFile::operator=(TrfFile&& other) noexcept {
        if (this != &other) {
            close();
            handle_ = other.handle_;
#ifdef _WIN32
            other.handle_ = nullptr;
#else
            other.handle_ = -1;
#endif
        }
        return *this;
    }

    void TrfFile::close() noexcept {
        if (!valid()) {
            return;
        }
#ifdef _WIN32
        CloseHandle(raw_handle(handle_));
        handle_ = nullptr;
#else
        ::close(handle_);
        handle_ = -1;
#endif
    }

    std::expected<TrfFile, TrfError> TrfFile::open(const std::filesystem::path& path) {
        TrfFile file;
#ifdef _WIN32
        file.handle_ = CreateFileW(wide_path(path).c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file.handle_ == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            file.handle_ = nullptr;
            const auto code = (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                ? TrfErrorCode::NotFound
                : TrfErrorCode::Io;
            return std::unexpected(make_error(code, windows_error_detail("cannot open region")));
        }
#else
        file.handle_ = ::open(path.c_str(), O_RDWR);
        if (file.handle_ < 0) {
            const auto code = errno == ENOENT ? TrfErrorCode::NotFound : TrfErrorCode::Io;
            return std::unexpected(make_error(code, system_error_detail("cannot open region")));
        }
#endif
        return file;
    }

    std::expected<void, TrfError> TrfFile::create(const std::filesystem::path& path,
        std::uint64_t size) {

        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            return {};
        }

#ifdef _WIN32
        HANDLE handle = CreateFileW(wide_path(path).c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            return std::unexpected(make_error(TrfErrorCode::Io,
                windows_error_detail("cannot create region")));
        }

        DWORD returned = 0;
        // Sparse before the extension; otherwise the file becomes dense.
        DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);

        if (auto sized = set_file_size(handle, size); !sized) {
            CloseHandle(handle);
            std::filesystem::remove(path, ec);
            return sized;
        }

        CloseHandle(handle);
        return {};
#else
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            return std::unexpected(make_error(TrfErrorCode::Io,
                system_error_detail("cannot create region")));
        }
        if (auto sized = set_file_size(fd, size); !sized) {
            ::close(fd);
            std::filesystem::remove(path, ec);
            return sized;
        }
        ::close(fd);
        return {};
#endif
    }

    std::expected<void, TrfError> TrfFile::replace(const std::filesystem::path& from,
        const std::filesystem::path& to) {

#ifdef _WIN32
        if (MoveFileExW(wide_path(from).c_str(), wide_path(to).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return {};
        }
        return std::unexpected(make_error(TrfErrorCode::Io, "cannot replace region file"));
#else
        std::error_code ec;
        std::filesystem::rename(from, to, ec);
        if (ec) {
            return std::unexpected(make_error(TrfErrorCode::Io, "cannot replace region file"));
        }
        return {};
#endif
    }

    std::expected<void, TrfError> TrfFile::remove(const std::filesystem::path& path) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (ec) {
            return std::unexpected(make_error(TrfErrorCode::Io, "cannot remove file"));
        }
        return {};
    }

    std::expected<void, TrfError> TrfFile::sync_directory(const std::filesystem::path& directory) {
#ifdef _WIN32
        (void)directory;
        return {};
#else
        const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY);
        if (fd < 0) {
            return std::unexpected(make_error(TrfErrorCode::Io, system_error_detail("cannot open directory")));
        }
        const bool ok = ::fsync(fd) == 0;
        ::close(fd);
        if (!ok) {
            return std::unexpected(make_error(TrfErrorCode::Io, system_error_detail("cannot sync directory")));
        }
        return {};
#endif
    }

    std::expected<void, TrfError> TrfFile::read_at(std::uint64_t offset,
        std::span<std::byte> out) const {

        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "read from a closed region"));
        }
        if (out.empty()) {
            return {};
        }

        std::size_t done = 0;
#ifdef _WIN32
        const HANDLE handle = raw_handle(handle_);
        while (done < out.size()) {
            const std::size_t left = out.size() - done;
            const DWORD want = static_cast<DWORD>(std::min<std::size_t>(left, 0x7FFFFFFFu));
            OVERLAPPED overlapped = offset_only(offset + done);
            DWORD read = 0;
            if (ReadFile(handle, out.data() + done, want, &read, &overlapped) == 0) {
                if (GetLastError() == ERROR_HANDLE_EOF) {
                    break;
                }
                return std::unexpected(make_error(TrfErrorCode::Io,
                    windows_error_detail("read failed")));
            }
            if (read == 0) {
                break;
            }
            done += read;
        }
#else
        while (done < out.size()) {
            const ssize_t read = pread(handle_, out.data() + done, out.size() - done,
                static_cast<off_t>(offset + done));
            if (read < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return std::unexpected(make_error(TrfErrorCode::Io,
                    system_error_detail("read failed")));
            }
            if (read == 0) {
                break;
            }
            done += static_cast<std::size_t>(read);
        }
#endif

        if (done != out.size()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "short read: expected " +
                std::to_string(out.size()) + " bytes, got " + std::to_string(done)));
        }
        return {};
    }

    std::expected<void, TrfError> TrfFile::write_at(std::uint64_t offset,
        std::span<const std::byte> data) {

        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "write to a closed region"));
        }
        if (data.empty()) {
            return {};
        }

        std::size_t done = 0;
#ifdef _WIN32
        const HANDLE handle = raw_handle(handle_);
        while (done < data.size()) {
            const std::size_t left = data.size() - done;
            const DWORD want = static_cast<DWORD>(std::min<std::size_t>(left, 0x7FFFFFFFu));
            OVERLAPPED overlapped = offset_only(offset + done);
            DWORD written = 0;
            if (WriteFile(handle, data.data() + done, want, &written, &overlapped) == 0) {
                return std::unexpected(make_error(TrfErrorCode::Io,
                    windows_error_detail("write failed")));
            }
            if (written == 0) {
                break;
            }
            done += written;
        }
#else
        while (done < data.size()) {
            const ssize_t written = pwrite(handle_, data.data() + done, data.size() - done,
                static_cast<off_t>(offset + done));
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return std::unexpected(make_error(TrfErrorCode::Io,
                    system_error_detail("write failed")));
            }
            if (written == 0) {
                break;
            }
            done += static_cast<std::size_t>(written);
        }
#endif

        if (done != data.size()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "short write: expected " +
                std::to_string(data.size()) + " bytes, got " + std::to_string(done)));
        }
        return {};
    }

    std::expected<void, TrfError> TrfFile::resize(std::uint64_t size) {
        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "resize on a closed region"));
        }
#ifdef _WIN32
        return set_file_size(raw_handle(handle_), size);
#else
        return set_file_size(handle_, size);
#endif
    }

    std::expected<void, TrfError> TrfFile::lock_exclusive() {
        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "lock on a closed region"));
        }
#ifdef _WIN32
        OVERLAPPED overlapped{};
        if (!LockFileEx(raw_handle(handle_),
                LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlapped)) {
            const DWORD error = GetLastError();
            if (error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING) {
                return std::unexpected(make_error(TrfErrorCode::Locked,
                    "another process holds the region lock"));
            }
            return std::unexpected(make_error(TrfErrorCode::Io,
                "cannot lock region (windows error " + std::to_string(error) + ")"));
        }
        return {};
#else
        if (flock(handle_, LOCK_EX | LOCK_NB) != 0) {
            return std::unexpected(make_error(
                errno == EWOULDBLOCK ? TrfErrorCode::Locked : TrfErrorCode::Io,
                system_error_detail("cannot lock region")));
        }
        return {};
#endif
    }

    std::expected<void, TrfError> TrfFile::barrier() {
        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "barrier on a closed region"));
        }
#ifdef _WIN32
        if (!FlushFileBuffers(raw_handle(handle_))) {
            return std::unexpected(make_error(TrfErrorCode::Io,
                windows_error_detail("barrier failed")));
        }
#else
        if (fdatasync(handle_) != 0) {
            return std::unexpected(make_error(TrfErrorCode::Io, system_error_detail("barrier failed")));
        }
#endif
        return {};
    }

    std::expected<std::uint64_t, TrfError> TrfFile::size() const {
        if (!valid()) {
            return std::unexpected(make_error(TrfErrorCode::Io, "size of a closed region"));
        }
#ifdef _WIN32
        LARGE_INTEGER length;
        if (!GetFileSizeEx(raw_handle(handle_), &length)) {
            return std::unexpected(make_error(TrfErrorCode::Io,
                windows_error_detail("cannot read the region size")));
        }
        return static_cast<std::uint64_t>(length.QuadPart);
#else
        struct stat info {};
        if (fstat(handle_, &info) != 0) {
            return std::unexpected(make_error(TrfErrorCode::Io,
                system_error_detail("cannot read the region size")));
        }
        return static_cast<std::uint64_t>(info.st_size);
#endif
    }

}
