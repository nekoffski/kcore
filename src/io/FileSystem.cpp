#include <fcntl.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <linux/fs.h>
#include <sys/syscall.h>
#endif
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <glob/glob.hpp>
#include <kcore/Functional.hh>
#include <kcore/Random.hh>
#include <kcore/String.hh>
#include <kcore/io/Env.hh>
#include <kcore/io/FileSystem.hh>
#include <ranges>
#include <sstream>

namespace fs = std::filesystem;

namespace kc {
namespace {

Error fileError(const Str& operation, const Path& path) {
    return Error{
        ErrorCode::fileSystemError, "{} '{}': {}", operation, path.str(),
        std::strerror(errno)
    };
}

class NativeFile : public File {
   public:
    NativeFile(int descriptor, const Path& path)
        : m_descriptor(descriptor), m_path(path) {}
    ~NativeFile() override {
        if (m_descriptor >= 0) {
            ::close(m_descriptor);
        }
    }

    Result<size_t> read(std::span<Byte> buffer) override {
        ssize_t count;
        do {
            count = ::read(m_descriptor, buffer.data(), buffer.size());
        } while (count < 0 && errno == EINTR);
        if (count < 0) {
            return Error::unexpected(fileError("Could not read", m_path));
        }
        return static_cast<size_t>(count);
    }

    Result<void> write(std::span<const Byte> data) override {
        while (not data.empty()) {
            const auto count = ::write(m_descriptor, data.data(), data.size());
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count < 0) {
                return Error::unexpected(fileError("Could not write", m_path));
            }
            if (count == 0) {
                return Error::unexpected(
                    ErrorCode::fileSystemError, "No write progress for '{}'",
                    m_path.str()
                );
            }
            data = data.subspan(static_cast<size_t>(count));
        }
        return {};
    }

    Result<void> close() override {
        if (m_descriptor >= 0 &&
            ::close(std::exchange(m_descriptor, -1)) != 0) {
            return Error::unexpected(fileError("Could not close", m_path));
        }
        return {};
    }

   private:
    int m_descriptor;
    Path m_path;
};

}  // namespace

Result<std::unique_ptr<File>> FileSystem::openFile(
    const Path& path, FileMode mode
) const {
    const auto flags = mode == FileMode::read ? O_RDONLY | O_NOFOLLOW
                                              : O_WRONLY | O_CREAT | O_EXCL;
    const auto descriptor = ::open(path.str().c_str(), flags | O_CLOEXEC, 0600);
    if (descriptor < 0) {
        return Error::unexpected(fileError("Could not open", path));
    }
    return std::make_unique<NativeFile>(descriptor, path);
}

Result<FileInfo> FileSystem::info(const Path& path) const {
    struct stat status{};
    if (::lstat(path.str().c_str(), &status) != 0) {
        if (errno == ENOENT) {
            return Error::unexpected(
                ErrorCode::fileNotFound, "File not found: '{}'", path.str()
            );
        }
        return Error::unexpected(fileError("Could not stat", path));
    }
    auto type = FileInfo::Type::other;
    if (S_ISREG(status.st_mode)) {
        type = FileInfo::Type::regular;
    } else if (S_ISDIR(status.st_mode)) {
        type = FileInfo::Type::directory;
    } else if (S_ISLNK(status.st_mode)) {
        type = FileInfo::Type::symlink;
    }
#ifdef __APPLE__
    const auto modified = status.st_mtimespec;
#else
    const auto modified = status.st_mtim;
#endif
    FileInfo result{
        .type = type,
        .size = type == FileInfo::Type::regular
                    ? static_cast<u64>(status.st_size)
                    : 0,
        .permissions = static_cast<u32>(status.st_mode & 07777),
        .owner = status.st_uid,
        .group = status.st_gid,
        .modified = std::chrono::sys_time<std::chrono::nanoseconds>{
            std::chrono::seconds{modified.tv_sec} +
            std::chrono::nanoseconds{modified.tv_nsec}
        }
    };
    if (type == FileInfo::Type::symlink) {
        std::error_code ec;
        const auto target = fs::read_symlink(path.str(), ec);
        if (ec) {
            return Error::unexpected(
                ErrorCode::fileSystemError, "Could not read link '{}': {}",
                path.str(), ec.message()
            );
        }
        result.linkTarget = target.string();
    }
    return result;
}

Result<bool> FileSystem::equivalent(
    const Path& first, const Path& second
) const {
    std::error_code ec;
    const auto same = fs::equivalent(first.str(), second.str(), ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Could not compare '{}' and '{}': {}",
            first.str(), second.str(), ec.message()
        );
    }
    return same;
}

bool FileSystem::isFile(const Path& path) const {
    std::error_code ec;
    return fs::is_regular_file(path.str(), ec);
}

bool FileSystem::isDirectory(const Path& path) const {
    std::error_code ec;
    return fs::is_directory(path.str(), ec);
}

bool FileSystem::exists(const Path& path) const {
    std::error_code ec;
    return fs::exists(path.str(), ec);
}

Result<void> FileSystem::createSymlink(
    const Str& target, const Path& path
) const {
    std::error_code error;
    fs::create_symlink(target, path.str(), error);
    if (error) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Could not create symlink '{}': {}",
            path.str(), error.message()
        );
    }
    return {};
}

Result<void> FileSystem::rename(const Path& from, const Path& to) const {
    std::error_code error;
    fs::rename(from.str(), to.str(), error);
    if (error) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Could not rename '{}' to '{}': {}",
            from.str(), to.str(), error.message()
        );
    }
    return {};
}

Result<void> FileSystem::renameNoReplace(
    const Path& from, const Path& to
) const {
#if defined(__APPLE__)
    const auto result =
        ::renamex_np(from.str().c_str(), to.str().c_str(), RENAME_EXCL);
#elif defined(__linux__) && defined(SYS_renameat2)
    const auto result = ::syscall(
        SYS_renameat2, AT_FDCWD, from.str().c_str(), AT_FDCWD, to.str().c_str(),
        RENAME_NOREPLACE
    );
#else
    errno = ENOSYS;
    const auto result = -1;
#endif
    if (result != 0) {
        const auto error = errno;
        return Error::unexpected(
            ErrorCode::fileSystemError,
            "Could not exclusively rename '{}' to '{}': {}", from.str(),
            to.str(), std::strerror(error)
        );
    }
    return {};
}

Result<void> FileSystem::copyRecursive(const Path& from, const Path& to) const {
    if (not exists(from)) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Source '{}' does not exist", from.str()
        );
    }

    if (isDirectory(from)) {
        return copyDirectoryRecursive(from, to);
    } else {
        return copyFile(from, to);
    }
}

Result<void> FileSystem::copyFile(const Path& from, const Path& to) const {
    std::error_code ec;
    if (not fs::copy_file(from.str(), to.str(), ec)) {
        return Error::unexpected(
            ErrorCode::fileSystemError,
            "Failed to copy file from '{}' to '{}': {}", from.str(), to.str(),
            ec.message()
        );
    }
    return {};
}

Result<void> FileSystem::copyDirectoryRecursive(
    const Path& from, const Path& to
) const {
    std::error_code ec;
    fs::copy(
        from.str(), to.str(),
        fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec
    );
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError,
            "Failed to copy directory from '{}' to '{}': {}", from.str(),
            to.str(), ec.message()
        );
    }
    return {};
}

Result<u64> FileSystem::fileSize(const Path& path) const {
    if (not isFile(path)) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Path '{}' is not a file", path.str()
        );
    }

    std::error_code ec;
    auto size = fs::file_size(path.str(), ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to get size of '{}': {}",
            path.str(), ec.message()
        );
    }
    return size;
}

std::vector<Path> FileSystem::glob(const Str& pattern) const {
    return glob::glob(pattern) |
           std::views::transform([](const auto& p) { return Path(p); }) |
           std::ranges::to<std::vector<Path>>();
}

namespace {

Result<std::vector<Path>> listEntriesOfType(
    const Path& path, Opt<fs::file_type> type = {}
) {
    std::vector<Path> entries;
    std::error_code ec;
    fs::directory_iterator iterator{path.str(), ec};
    const fs::directory_iterator end;
    while (not ec && iterator != end) {
        const auto matches = not type || iterator->status(ec).type() == *type;
        if (ec) {
            break;
        }
        if (matches) {
            entries.emplace_back(iterator->path().string());
        }
        iterator.increment(ec);
    }
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to list '{}': {}", path.str(),
            ec.message()
        );
    }
    return entries;
}

}  // namespace

Result<std::vector<Path>> FileSystem::listFiles(const Path& path) const {
    return listEntriesOfType(path, fs::file_type::regular);
}

Result<std::vector<Path>> FileSystem::listDirectories(const Path& path) const {
    return listEntriesOfType(path, fs::file_type::directory);
}

Result<std::vector<Path>> FileSystem::listEntries(const Path& path) const {
    return listEntriesOfType(path);
}

Result<void> FileSystem::remove(const Path& path) const {
    std::error_code ec;
    fs::remove(path.str(), ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to remove '{}' - {}",
            path.str(), ec.message()
        );
    }
    return {};
}

Result<void> FileSystem::removeAll(const Path& path) const {
    std::error_code ec;
    fs::remove_all(path.str(), ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to remove all from '{}' - {}",
            path.str(), ec.message()
        );
    }
    return {};
}

Result<void> FileSystem::setPermissions(
    const Path& path, u32 permissions
) const {
    const auto changed = ::chmod(path.str().c_str(), permissions);
    if (changed != 0) {
        return Error::unexpected(
            fileError("Could not set permissions for", path)
        );
    }
    return {};
}

Result<void> FileSystem::setModifiedTime(
    const Path& path, std::chrono::sys_time<std::chrono::nanoseconds> modified
) const {
    const auto seconds = std::chrono::floor<std::chrono::seconds>(modified);
    const timespec times[2]{
        {.tv_sec = 0, .tv_nsec = UTIME_OMIT},
        {.tv_sec = static_cast<time_t>(seconds.time_since_epoch().count()),
         .tv_nsec = static_cast<long>((modified - seconds).count())},
    };
    const auto changed =
        ::utimensat(AT_FDCWD, path.str().c_str(), times, AT_SYMLINK_NOFOLLOW);
    if (changed != 0) {
        return Error::unexpected(
            fileError("Could not set modification time for", path)
        );
    }
    return {};
}

Result<void> FileSystem::touch(const Path& path) const {
    std::ofstream file(path.str(), std::ios::app);
    if (not file.is_open()) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to create or open file '{}'",
            path.str()
        );
    }
    return {};
}

Result<void> FileSystem::createDirectory(const Path& path) const {
    std::error_code ec;
    fs::create_directories(path.str(), ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to create directory '{}'",
            path.str()
        );
    }
    return {};
}

Result<void> FileSystem::createDirectoryNew(const Path& path) const {
    if (::mkdir(path.str().c_str(), 0777) != 0) {
        return Error::unexpected(
            fileError("Could not create new directory", path)
        );
    }
    return {};
}

Result<void> FileSystem::appendFile(
    const Path& path, const Str& content
) const {
    std::ofstream file(path.str(), std::ios::app);
    if (not file.is_open()) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to open file for appending: {}",
            path.str()
        );
    }
    file << content;
    file.flush();
    if (not file) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to append file: {}", path.str()
        );
    }
    return {};
}

Result<void> FileSystem::writeFile(const Path& path, const Str& content) const {
    std::ofstream file(path.str(), std::ios::trunc);
    if (not file.is_open()) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to open file for writing: {}",
            path.str()
        );
    }
    file << content;
    file.flush();
    if (not file) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to write file: {}", path.str()
        );
    }
    return {};
}

Result<void> FileSystem::writeFile(
    const Path& path, std::span<const Byte> data
) const {
    const auto descriptor = ::open(
        path.str().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666
    );
    if (descriptor < 0) {
        return Error::unexpected(fileError("Could not open for writing", path));
    }
    NativeFile file{descriptor, path};
    if (auto result = file.write(data); not result) {
        return result;
    }
    return file.close();
}

Result<void> FileSystem::writeFileAtomic(
    const Path& path, const Str& content
) const {
    const auto temporary = path + ("." + RandomEngine::get().uuid() + ".tmp");
    const auto descriptor = ::open(
        temporary.str().c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600
    );
    if (descriptor < 0) {
        return Error::unexpected(
            fileError("Could not create temporary file for", path)
        );
    }
    KCORE_DEFER {
        std::error_code ignored;
        fs::remove(temporary.str(), ignored);
    };
    NativeFile file{descriptor, temporary};
    const auto bytes = std::span{
        reinterpret_cast<const Byte*>(content.data()), content.size()
    };
    if (auto result = file.write(bytes); not result) {
        return result;
    }
    const auto synced = ::fsync(descriptor);
    if (synced != 0) {
        return Error::unexpected(fileError("Could not sync", temporary));
    }
    if (auto result = file.close(); not result) {
        return result;
    }
    const auto renamed = ::rename(temporary.str().c_str(), path.str().c_str());
    if (renamed != 0) {
        return Error::unexpected(fileError("Could not replace", path));
    }
    const auto parent = path.parent().str().empty() ? Path{"."} : path.parent();
    const auto parentDescriptor =
        ::open(parent.str().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parentDescriptor < 0) {
        return Error::unexpected(
            fileError("Could not open parent directory for", path)
        );
    }
    NativeFile directory{parentDescriptor, parent};
    const auto parentSynced = ::fsync(parentDescriptor);
    if (parentSynced != 0) {
        return Error::unexpected(fileError("Could not sync directory", parent));
    }
    return directory.close();
}

Result<Str> FileSystem::readFile(const Path& path) const {
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file{
        std::fopen(path.str().c_str(), "rb"), &std::fclose
    };
    if (not file or isDirectory(path)) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to open file for reading: {}",
            path.str()
        );
    }
    Str contents;
    std::array<char, 8192> buffer;
    for (;;) {
        const auto count =
            std::fread(buffer.data(), 1, buffer.size(), file.get());
        const auto error = errno;
        contents.append(buffer.data(), count);
        if (std::ferror(file.get())) {
            if (error == EINTR) {
                std::clearerr(file.get());
                continue;
            }
            return Error::unexpected(
                ErrorCode::fileSystemError, "Failed to read file '{}': {}",
                path.str(), std::strerror(error)
            );
        }
        if (count < buffer.size()) {
            break;
        }
    }
    return contents;
}

Result<std::vector<Str>> FileSystem::readLines(const Path& path) const {
    auto content = readFile(path);
    if (not content) {
        return Error::unexpected(content.error());
    }
    std::istringstream file{std::move(*content)};
    std::vector<Str> lines;
    Str line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

Result<std::vector<Byte>> FileSystem::readBinary(const Path& path) const {
    std::ifstream file(path.str(), std::ios::binary | std::ios::ate);
    if (not file.is_open()) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to open file '{}' for reading",
            path.str()
        );
    }
    auto size = file.tellg();
    if (size < 0) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to determine file size: {}",
            path.str()
        );
    }
    file.seekg(0);
    std::vector<Byte> buffer(static_cast<std::size_t>(size) / sizeof(Byte));
    file.read(reinterpret_cast<char*>(buffer.data()), size);
    if (not file) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Failed to read binary file: {}",
            path.str()
        );
    }
    return buffer;
}

const Str& Path::str() const { return m_path; }

Path Path::parent() const {
    auto parentPath = fs::path(m_path).parent_path();
    return Path{parentPath.string()};
}

Str Path::filename() const {
    return fs::path(m_path).filename().replace_extension("").string();
}

Str Path::filenameWithExtension() const {
    return fs::path(m_path).filename().string();
}

Path Path::join(const Path& base, const Path& relative) {
    return Path{fs::path(base.str()) / fs::path(relative.str())};
}

Path Path::cwd() { return Path{fs::current_path().string()}; }

Path Path::lexicallyRelative(const Path& base) const {
    return Path{
        fs::path(m_path).lexically_relative(fs::path(base.str())).string()
    };
}

Path Path::normalized() const {
    return Path{fs::path(m_path).lexically_normal().string()};
}

Result<Path> Path::absolute() const {
    std::error_code ec;
    const auto path = fs::absolute(m_path, ec);
    if (ec) {
        return Error::unexpected(
            ErrorCode::fileSystemError, "Could not resolve '{}': {}", m_path,
            ec.message()
        );
    }
    return Path{path.lexically_normal().string()};
}

bool Path::isAbsolute() const { return fs::path(m_path).is_absolute(); }

Path Path::resolveEnv() const {
    auto path = m_path;
    auto parts = split(path, "/");

    for (auto& part : parts) {
        if (part.starts_with("$")) {
            auto envVar = part.substr(1);
            auto envValue = getEnv(envVar).value_or("");
            part = envValue;
        }
    }
    return kc::join(parts, "/");
}

bool Path::startsWith(const Str& prefix) const {
    return m_path.starts_with(prefix);
}

bool Path::endsWith(const Str& suffix) const {
    if (suffix.size() > m_path.size()) [[unlikely]] {
        return false;
    }
    return std::equal(suffix.rbegin(), suffix.rend(), m_path.rbegin());
}

void Path::append(const Str& suffix) { m_path += suffix; }

Path operator+(const Path& lhs, const Str& suffix) {
    return Path{lhs.str() + suffix};
}

}  // namespace kc
