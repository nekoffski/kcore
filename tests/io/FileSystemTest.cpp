#include <array>
#include <kcore/io/Env.hh>

#include "TestSupport.hh"

namespace kc::test {
using namespace testing;

TEST(Path, ExtractsNamesParentsAndFormatsPaths) {
    Path path{"/tmp/archive.tar.gz"};
    EXPECT_EQ(path.parent().str(), "/tmp");
    EXPECT_EQ(path.filename(), "archive.tar");
    EXPECT_EQ(path.filenameWithExtension(), "archive.tar.gz");
    EXPECT_EQ(Path{"file"}.parent().str(), "");
    EXPECT_EQ(Path{".hidden"}.filename(), ".hidden");
    EXPECT_EQ(Path::fmt("{}/{}", "tmp", 42).str(), "tmp/42");
    EXPECT_EQ(Path::cwd().str(), std::filesystem::current_path().string());
}

TEST(Path, JoinsPathsAndAppendsSuffixes) {
    EXPECT_EQ(Path::join("/base", "child").str(), "/base/child");
    EXPECT_EQ(Path::join("/base", "/absolute").str(), "/absolute");
    EXPECT_EQ(Path::join("", "child").str(), "child");
    Path path{"file"};
    path.append(".yaml");
    EXPECT_TRUE(path.endsWith(".yaml"));
    EXPECT_TRUE(path.endsWith(""));
    EXPECT_FALSE(path.endsWith(".CONF"));
    EXPECT_FALSE(path.endsWith("longer-than-file.yaml"));
    EXPECT_EQ((path + ".bak").str(), "file.yaml.bak");
    EXPECT_EQ(path.str(), "file.yaml");
}

TEST(Path, ResolvesEnvironmentVariablesByPathComponent) {
    ScopedEnv base{"KCORE_TEST_PATH", "/tmp/base"};
    ScopedEnv missing{"KCORE_TEST_MISSING"};
    EXPECT_EQ(
        Path{"$KCORE_TEST_PATH/file"}.resolveEnv().str(), "/tmp/base/file"
    );
    EXPECT_EQ(
        Path{"/prefix/$KCORE_TEST_MISSING/file"}.resolveEnv().str(),
        "/prefix//file"
    );
    EXPECT_EQ(
        Path{"/prefix/literal$KCORE_TEST_PATH"}.resolveEnv().str(),
        "/prefix/literal$KCORE_TEST_PATH"
    );
}

TEST(Path, NormalizesAndResolvesPathsWithoutRequiringThemToExist) {
    EXPECT_EQ(Path{"/base/./child/../file"}.normalized().str(), "/base/file");
    EXPECT_EQ(Path{"one/../two"}.normalized().str(), "two");
    const auto relative =
        Path{"/base/child/../file"}.lexicallyRelative("/base").normalized();
    EXPECT_EQ(relative.str(), "file");
    EXPECT_TRUE(Path{"/base"}.isAbsolute());
    EXPECT_FALSE(Path{"relative"}.isAbsolute());
    auto resolved = Path{"one/../two"}.absolute();
    ASSERT_TRUE(resolved);
    EXPECT_EQ(resolved->str(), Path::join(Path::cwd(), "two").str());
}

using FileSystemTest = TemporaryDirectory;

TEST_F(FileSystemTest, CreatesDirectoriesAndDistinguishesFilesFromDirectories) {
    const auto directory = path("nested/child");
    auto created = fs.createDirectory(directory);
    ASSERT_TRUE(created);
    EXPECT_TRUE(fs.createDirectory(directory));
    EXPECT_TRUE(fs.exists(directory));
    EXPECT_TRUE(fs.isDirectory(directory));
    EXPECT_FALSE(fs.isFile(directory));
    const auto file = path("file");
    ASSERT_TRUE(fs.touch(file));
    EXPECT_TRUE(fs.exists(file));
    EXPECT_TRUE(fs.isFile(file));
    EXPECT_FALSE(fs.isDirectory(file));
    EXPECT_FALSE(fs.exists(path("missing")));
    EXPECT_FALSE(fs.isFile(path("missing")));
    EXPECT_FALSE(fs.isDirectory(path("missing")));
    EXPECT_FALSE(fs.createDirectory(Path::join(file, "child")));
}

TEST_F(FileSystemTest, WritesAppendsReadsLinesAndPreservesTouchedContent) {
    const auto file = path("data");
    ASSERT_TRUE(fs.writeFile(file, "first\n"));
    ASSERT_TRUE(fs.appendFile(file, "\nlast"));
    ASSERT_TRUE(fs.touch(file));
    auto content = fs.readFile(file);
    ASSERT_TRUE(content);
    EXPECT_EQ(*content, "first\n\nlast");
    auto lines = fs.readLines(file);
    ASSERT_TRUE(lines);
    EXPECT_THAT(*lines, ElementsAre("first", "", "last"));
    ASSERT_TRUE(fs.writeFile(file, "replacement"));
    EXPECT_EQ(*fs.readFile(file), "replacement");
    ASSERT_TRUE(fs.writeFile(file, ""));
    EXPECT_TRUE(fs.readFile(file)->empty());
    EXPECT_TRUE(fs.readLines(file)->empty());
}

TEST_F(FileSystemTest, ReadsBinaryIncludingNullAndHighBytes) {
    const auto file = path("binary");
    ASSERT_TRUE(fs.writeFile(file, Str{"\x00\x01\x7f\xff", 4}));
    auto bytes = fs.readBinary(file);
    ASSERT_TRUE(bytes);
    EXPECT_THAT(*bytes, ElementsAre(0, 1, 127, 255));
    ASSERT_TRUE(fs.writeFile(file, ""));
    EXPECT_TRUE(fs.readBinary(file)->empty());
}

TEST_F(FileSystemTest, WritesBinarySpansIncludingNullAndHighBytes) {
    const auto file = path("binary");
    const std::array<Byte, 8> data{42, 0, 1, 10, 13, 127, 255, 42};
    ASSERT_TRUE(fs.writeFile(file, std::span{data}.subspan(1, 6)));
    auto bytes = fs.readBinary(file);
    ASSERT_TRUE(bytes);
    EXPECT_THAT(*bytes, ElementsAre(0, 1, 10, 13, 127, 255));
}

TEST_F(FileSystemTest, BinaryWritesReplaceAndTruncateExistingFiles) {
    const auto file = path("binary");
    const std::vector<Byte> original{0, 1, 127, 255};
    ASSERT_TRUE(fs.writeFile(file, original));
    const std::array<Byte, 1> replacement{42};
    ASSERT_TRUE(fs.writeFile(file, replacement));
    auto bytes = fs.readBinary(file);
    ASSERT_TRUE(bytes);
    EXPECT_THAT(*bytes, ElementsAre(42));

    ASSERT_TRUE(fs.writeFile(file, std::span<const Byte>{}));
    bytes = fs.readBinary(file);
    ASSERT_TRUE(bytes);
    EXPECT_TRUE(bytes->empty());

    const auto empty = path("empty");
    ASSERT_TRUE(fs.writeFile(empty, std::span<const Byte>{}));
    bytes = fs.readBinary(empty);
    ASSERT_TRUE(bytes);
    EXPECT_TRUE(bytes->empty());
}

TEST_F(FileSystemTest, BinaryWritesReportInvalidDestinations) {
    const std::array<Byte, 1> data{42};
    for (const auto& target : {path("missing/file"), root}) {
        SCOPED_TRACE(target.str());
        auto result = fs.writeFile(target, data);
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().code(), ErrorCode::fileSystemError);
        EXPECT_THAT(result.error().message(), HasSubstr(target.str()));
    }
    EXPECT_FALSE(fs.exists(path("missing/file")));
    EXPECT_TRUE(fs.isDirectory(root));
}

TEST_F(FileSystemTest, MissingFilesAndParentsReturnErrors) {
    const auto missing = path("missing/file");
    EXPECT_FALSE(fs.readFile(missing));
    EXPECT_FALSE(fs.readLines(missing));
    EXPECT_FALSE(fs.readBinary(missing));
    EXPECT_FALSE(fs.writeFile(missing, "data"));
    EXPECT_FALSE(fs.appendFile(missing, "data"));
    EXPECT_FALSE(fs.touch(missing));
    EXPECT_EQ(fs.readFile(missing).error().code(), ErrorCode::fileSystemError);
}

TEST_F(FileSystemTest, ReadingDirectoriesReturnsErrors) {
    EXPECT_FALSE(fs.readFile(root));
    EXPECT_FALSE(fs.readLines(root));
    EXPECT_FALSE(fs.readBinary(root));
}

TEST_F(FileSystemTest, CopiesFilesWithoutOverwritingAndReportsFailures) {
    const auto source = path("source");
    const auto target = path("target");
    ASSERT_TRUE(fs.writeFile(source, "original"));
    ASSERT_TRUE(fs.copyFile(source, target));
    EXPECT_EQ(*fs.readFile(target), "original");
    ASSERT_TRUE(fs.writeFile(source, "changed"));
    EXPECT_FALSE(fs.copyFile(source, target));
    EXPECT_EQ(*fs.readFile(target), "original");
    EXPECT_FALSE(fs.copyFile(path("absent"), path("new")));
    EXPECT_FALSE(fs.copyFile(source, path("missing/target")));
}

TEST_F(FileSystemTest, CopyRecursiveCopiesFilesAndNestedDirectories) {
    ASSERT_TRUE(fs.createDirectory(path("source/nested")));
    ASSERT_TRUE(fs.createDirectory(path("source/empty")));
    ASSERT_TRUE(fs.writeFile(path("source/nested/file"), "content"));
    ASSERT_TRUE(
        fs.copyRecursive(path("source/nested/file"), path("file-copy"))
    );
    auto file = fs.readFile(path("file-copy"));
    ASSERT_TRUE(file);
    EXPECT_EQ(*file, "content");

    ASSERT_TRUE(fs.copyRecursive(path("source"), path("directory-copy")));
    auto nested = fs.readFile(path("directory-copy/nested/file"));
    ASSERT_TRUE(nested);
    EXPECT_EQ(*nested, "content");
    EXPECT_TRUE(fs.isDirectory(path("directory-copy/empty")));
    EXPECT_TRUE(fs.exists(path("source/nested/file")));
}

TEST_F(FileSystemTest, CopyRecursiveRejectsMissingSourcesAndPreservesTargets) {
    auto missing = fs.copyRecursive(path("absent"), path("target"));
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error().code(), ErrorCode::fileSystemError);
    EXPECT_THAT(missing.error().message(), HasSubstr(path("absent").str()));
    EXPECT_FALSE(fs.exists(path("target")));

    ASSERT_TRUE(fs.writeFile(path("target"), "preserved"));
    ASSERT_TRUE(fs.writeFile(path("source-file"), "replacement"));
    ASSERT_TRUE(fs.createDirectory(path("source-directory")));
    for (const auto* source : {"source-file", "source-directory"}) {
        SCOPED_TRACE(source);
        auto result = fs.copyRecursive(path(source), path("target"));
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().code(), ErrorCode::fileSystemError);
        auto target = fs.readFile(path("target"));
        ASSERT_TRUE(target);
        EXPECT_EQ(*target, "preserved");
    }
}

TEST_F(FileSystemTest, CopiesDirectoryTreesAndListsOnlyMatchingEntryTypes) {
    const auto source = path("source");
    ASSERT_TRUE(fs.createDirectory(Path::join(source, "nested")));
    ASSERT_TRUE(fs.writeFile(Path::join(source, "first"), "one"));
    ASSERT_TRUE(fs.writeFile(Path::join(source, "second"), "two"));
    ASSERT_TRUE(fs.writeFile(Path::join(source, "nested/third"), "three"));
    std::vector<Str> files, directories;
    auto listedFiles = fs.listFiles(source);
    auto listedDirectories = fs.listDirectories(source);
    ASSERT_TRUE(listedFiles);
    ASSERT_TRUE(listedDirectories);
    for (const auto& file : *listedFiles) {
        files.push_back(file.filenameWithExtension());
    }
    for (const auto& dir : *listedDirectories) {
        directories.push_back(dir.filenameWithExtension());
    }
    EXPECT_THAT(files, UnorderedElementsAre("first", "second"));
    EXPECT_THAT(directories, ElementsAre("nested"));
    const auto target = path("copy");
    ASSERT_TRUE(fs.copyDirectoryRecursive(source, target));
    EXPECT_EQ(*fs.readFile(Path::join(target, "nested/third")), "three");
    EXPECT_FALSE(fs.copyDirectoryRecursive(path("absent"), path("new")));
}

TEST_F(
    FileSystemTest, RemovingMissingPathsIsIdempotentAndNonemptyDirectoriesFail
) {
    const auto directory = path("directory");
    ASSERT_TRUE(fs.createDirectory(directory));
    const auto file = Path::join(directory, "file");
    ASSERT_TRUE(fs.touch(file));
    EXPECT_FALSE(fs.remove(directory));
    ASSERT_TRUE(fs.remove(file));
    EXPECT_FALSE(fs.exists(file));
    EXPECT_TRUE(fs.remove(file));
    ASSERT_TRUE(fs.touch(file));
    ASSERT_TRUE(fs.removeAll(directory));
    EXPECT_FALSE(fs.exists(directory));
    EXPECT_TRUE(fs.removeAll(directory));
}

TEST_F(FileSystemTest, ListingMissingDirectoriesReturnsErrors) {
    auto files = fs.listFiles(path("absent"));
    auto directories = fs.listDirectories(path("absent"));
    ASSERT_FALSE(files);
    ASSERT_FALSE(directories);
    EXPECT_EQ(files.error().code(), ErrorCode::fileSystemError);
    EXPECT_EQ(directories.error().code(), ErrorCode::fileSystemError);
}

TEST_F(
    FileSystemTest, OpenFilesSupportChunkedBinaryIOAndCheckedIdempotentClose
) {
    const auto target = path("stream");
    auto writer = fs.openFile(target, FileMode::createNew);
    ASSERT_TRUE(writer);
    const std::array<Byte, 4> contents{0, 1, 127, 255};
    EXPECT_TRUE((*writer)->write(std::span{contents}.first(2)));
    EXPECT_TRUE((*writer)->write(std::span{contents}.subspan(2)));
    EXPECT_TRUE((*writer)->write({}));
    EXPECT_TRUE((*writer)->close());
    EXPECT_TRUE((*writer)->close());
    EXPECT_FALSE((*writer)->write(contents));
    auto reader = fs.openFile(target, FileMode::read);
    ASSERT_TRUE(reader);
    std::array<Byte, 3> buffer{};
    auto first = (*reader)->read(buffer);
    ASSERT_TRUE(first);
    EXPECT_EQ(*first, 3);
    EXPECT_THAT(buffer, ElementsAre(0, 1, 127));
    auto second = (*reader)->read(buffer);
    ASSERT_TRUE(second);
    EXPECT_EQ(*second, 1);
    EXPECT_EQ(buffer[0], 255);
    auto end = (*reader)->read(buffer);
    ASSERT_TRUE(end);
    EXPECT_EQ(*end, 0);
    EXPECT_FALSE((*reader)->write(contents));
    EXPECT_TRUE((*reader)->close());
    EXPECT_FALSE((*reader)->read(buffer));
    EXPECT_THAT(*fs.readBinary(target), ElementsAre(0, 1, 127, 255));
}

TEST_F(
    FileSystemTest, OpenFilesReleaseOnDestructionAndNeverOverwriteExistingFiles
) {
    const auto target = path("existing");
    {
        auto writer = fs.openFile(target, FileMode::createNew);
        ASSERT_TRUE(writer);
        const std::array<Byte, 2> data{1, 2};
        ASSERT_TRUE((*writer)->write(data));
    }
    EXPECT_FALSE(fs.openFile(target, FileMode::createNew));
    EXPECT_THAT(*fs.readBinary(target), ElementsAre(1, 2));
    EXPECT_FALSE(fs.openFile(path("missing"), FileMode::read));
    EXPECT_FALSE(fs.openFile(path("missing/parent"), FileMode::createNew));
    std::filesystem::create_symlink(target.str(), path("link").str());
    EXPECT_FALSE(fs.openFile(path("link"), FileMode::createNew));
    EXPECT_FALSE(fs.openFile(path("link"), FileMode::read));
}

TEST_F(
    FileSystemTest, MetadataAndListingsPreserveLinksWithoutFollowingTargets
) {
    ASSERT_TRUE(fs.writeFile(path("file"), "data"));
    ASSERT_TRUE(fs.createDirectory(path("directory")));
    std::filesystem::create_symlink("file", path("link").str());
    std::filesystem::create_symlink("missing", path("broken").str());
    auto file = fs.info(path("file"));
    ASSERT_TRUE(file);
    EXPECT_EQ(file->type, FileInfo::Type::regular);
    EXPECT_EQ(file->size, 4);
    auto directory = fs.info(path("directory"));
    ASSERT_TRUE(directory);
    EXPECT_EQ(directory->type, FileInfo::Type::directory);
    auto link = fs.info(path("broken"));
    ASSERT_TRUE(link);
    EXPECT_EQ(link->type, FileInfo::Type::symlink);
    EXPECT_EQ(link->linkTarget, "missing");
    EXPECT_FALSE(fs.info(path("missing")));
    auto entries = fs.listEntries(root);
    ASSERT_TRUE(entries);
    std::vector<Str> names;
    for (const auto& entry : *entries) {
        names.push_back(entry.filenameWithExtension());
    }
    EXPECT_THAT(
        names, UnorderedElementsAre("file", "directory", "link", "broken")
    );
    EXPECT_FALSE(fs.listEntries(path("missing")));
    EXPECT_TRUE(*fs.equivalent(path("file"), path("link")));
    EXPECT_FALSE(*fs.equivalent(path("file"), path("directory")));
    EXPECT_FALSE(fs.equivalent(path("file"), path("missing")));
}

TEST_F(
    FileSystemTest, SetsPermissionsAndModificationTimesAndReportsMissingPaths
) {
    const auto file = path("file");
    ASSERT_TRUE(fs.writeFile(file, "data"));
    ASSERT_TRUE(fs.setPermissions(file, 0640));
    const auto modified = std::chrono::sys_time<std::chrono::nanoseconds>{
        std::chrono::nanoseconds{1'712'345'678'123'456'789}
    };
    ASSERT_TRUE(fs.setModifiedTime(file, modified));
    auto info = fs.info(file);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->permissions, 0640);
    EXPECT_EQ(info->modified, modified);
    const auto permissionsError = fs.setPermissions(path("missing"), 0600);
    ASSERT_FALSE(permissionsError);
    EXPECT_EQ(permissionsError.error().code(), ErrorCode::fileSystemError);
    const auto timeError = fs.setModifiedTime(path("missing"), modified);
    ASSERT_FALSE(timeError);
    EXPECT_EQ(timeError.error().code(), ErrorCode::fileSystemError);
}

TEST_F(FileSystemTest, SetsSymlinkModificationTimeWithoutChangingItsTarget) {
    const auto file = path("file");
    ASSERT_TRUE(fs.writeFile(file, "data"));
    const auto targetInfo = fs.info(file);
    ASSERT_TRUE(targetInfo);
    std::filesystem::create_symlink("file", path("link").str());
    std::filesystem::create_symlink("missing", path("broken").str());
    const auto modified = std::chrono::sys_time<std::chrono::nanoseconds>{
        std::chrono::nanoseconds{1'712'345'678'123'456'789}
    };
    ASSERT_TRUE(fs.setModifiedTime(path("link"), modified));
    ASSERT_TRUE(fs.setModifiedTime(path("broken"), modified));
    EXPECT_EQ(fs.info(path("link"))->modified, modified);
    EXPECT_EQ(fs.info(path("broken"))->modified, modified);
    EXPECT_EQ(fs.info(file)->modified, targetInfo->modified);
}

TEST_F(FileSystemTest, RecursiveCopiesPreserveSymlinksIncludingBrokenTargets) {
    ASSERT_TRUE(fs.createDirectory(path("source/nested")));
    ASSERT_TRUE(fs.writeFile(path("source/nested/file"), "contents"));
    std::filesystem::create_symlink("nested/file", path("source/link").str());
    std::filesystem::create_symlink("missing", path("source/broken").str());
    std::filesystem::create_directory_symlink(".", path("source/cycle").str());
    ASSERT_TRUE(fs.copyRecursive(path("source"), path("copy")));
    EXPECT_EQ(*fs.readFile(path("copy/nested/file")), "contents");
    EXPECT_EQ(fs.info(path("copy/link"))->type, FileInfo::Type::symlink);
    EXPECT_EQ(fs.info(path("copy/link"))->linkTarget, "nested/file");
    EXPECT_EQ(fs.info(path("copy/broken"))->linkTarget, "missing");
    EXPECT_EQ(fs.info(path("copy/cycle"))->linkTarget, ".");
}

TEST_F(FileSystemTest, StreamReadErrorsCannotBecomeSuccessfulEmptyFiles) {
    struct UnknownType : FileSystem {
        bool isDirectory(const Path&) const override { return false; }
    } filesystem;
    const auto error = filesystem.readFile(root);
    ASSERT_FALSE(error);
    EXPECT_EQ(error.error().code(), ErrorCode::fileSystemError);
    EXPECT_FALSE(filesystem.readLines(root));
    ASSERT_TRUE(fs.writeFile(path("empty"), ""));
    EXPECT_EQ(fs.readFile(path("empty"))->size(), 0);
    const Str large(25'000, 'x');
    ASSERT_TRUE(fs.writeFile(path("large"), large));
    EXPECT_EQ(*fs.readFile(path("large")), large);
}

TEST_F(FileSystemTest, AtomicWritesReplaceContentsAndCleanTemporaryFiles) {
    const auto file = path("atomic.json");
    ASSERT_TRUE(fs.writeFile(file, "old"));
    ASSERT_TRUE(fs.writeFileAtomic(file, "new data"));
    EXPECT_EQ(*fs.readFile(file), "new data");
    EXPECT_EQ(fs.info(file)->permissions, 0600);
    ASSERT_TRUE(fs.writeFileAtomic(file, ""));
    EXPECT_TRUE(fs.readFile(file)->empty());
    EXPECT_EQ(fs.listEntries(file.parent())->size(), 1);
}

TEST_F(
    FileSystemTest, FailedAtomicRenamePreservesTargetAndRemovesTemporaryFile
) {
    const auto directory = path("directory");
    ASSERT_TRUE(fs.createDirectory(directory));
    ASSERT_TRUE(fs.writeFile(path("directory/data"), "original"));
    EXPECT_FALSE(fs.writeFileAtomic(directory, "replace directory"));
    EXPECT_EQ(*fs.readFile(path("directory/data")), "original");
    EXPECT_EQ(fs.listEntries(root)->size(), 1);
    EXPECT_FALSE(fs.writeFileAtomic(path("missing/file"), "data"));
}

TEST_F(FileSystemTest, MissingInfoIsDistinctFromOtherFilesystemErrors) {
    auto missing = fs.info(path("missing"));
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error().code(), ErrorCode::fileNotFound);
    ASSERT_TRUE(fs.writeFile(path("file"), "data"));
    auto invalidParent = fs.info(path("file/child"));
    ASSERT_FALSE(invalidParent);
    EXPECT_EQ(invalidParent.error().code(), ErrorCode::fileSystemError);
}

TEST_F(FileSystemTest, RenamesFilesAndDirectoriesAndReportsFailure) {
    ASSERT_TRUE(fs.writeFile(path("source"), "data"));
    ASSERT_TRUE(fs.rename(path("source"), path("destination")));
    EXPECT_FALSE(fs.exists(path("source")));
    EXPECT_EQ(*fs.readFile(path("destination")), "data");
    ASSERT_TRUE(fs.createDirectory(path("directory")));
    EXPECT_TRUE(fs.rename(path("directory"), path("renamed")));
    EXPECT_TRUE(fs.isDirectory(path("renamed")));
    auto failed = fs.rename(path("missing"), path("output"));
    ASSERT_FALSE(failed);
    EXPECT_EQ(failed.error().code(), ErrorCode::fileSystemError);
}

TEST_F(FileSystemTest, RenamesExclusivelyAndPreservesOccupiedTargets) {
    ASSERT_TRUE(fs.writeFile(path("source"), "source"));
    ASSERT_TRUE(fs.writeFile(path("occupied"), "target"));
    ASSERT_TRUE(fs.createSymlink("missing", path("link")));
    ASSERT_TRUE(fs.createDirectory(path("directory")));

    for (const auto* target : {"occupied", "link", "directory"}) {
        const auto failed = fs.renameNoReplace(path("source"), path(target));
        ASSERT_FALSE(failed);
        EXPECT_EQ(failed.error().code(), ErrorCode::fileSystemError);
        EXPECT_EQ(*fs.readFile(path("source")), "source");
    }
    EXPECT_EQ(*fs.readFile(path("occupied")), "target");
    EXPECT_EQ(fs.info(path("link"))->type, FileInfo::Type::symlink);
    EXPECT_TRUE(fs.isDirectory(path("directory")));

    ASSERT_TRUE(fs.renameNoReplace(path("source"), path("moved")));
    EXPECT_FALSE(fs.exists(path("source")));
    EXPECT_EQ(*fs.readFile(path("moved")), "source");
    EXPECT_FALSE(fs.renameNoReplace(path("missing"), path("moved")));
    EXPECT_EQ(*fs.readFile(path("moved")), "source");

    ASSERT_TRUE(fs.createDirectory(path("other")));
    EXPECT_FALSE(fs.renameNoReplace(path("directory"), path("other")));
    EXPECT_TRUE(fs.isDirectory(path("directory")));
    EXPECT_TRUE(fs.isDirectory(path("other")));
    ASSERT_TRUE(fs.renameNoReplace(path("directory"), path("new-directory")));
    EXPECT_FALSE(fs.exists(path("directory")));
    EXPECT_TRUE(fs.isDirectory(path("new-directory")));
}

TEST_F(FileSystemTest, CreatesOnlyNewSingleDirectories) {
    ASSERT_TRUE(fs.createDirectoryNew(path("folder")));
    EXPECT_TRUE(fs.isDirectory(path("folder")));
    EXPECT_FALSE(fs.createDirectoryNew(path("folder")));
    EXPECT_FALSE(fs.createDirectoryNew(path("missing/child")));
    EXPECT_FALSE(fs.exists(path("missing")));
    ASSERT_TRUE(fs.createSymlink("missing", path("link")));
    EXPECT_FALSE(fs.createDirectoryNew(path("link")));
    EXPECT_EQ(fs.info(path("link"))->type, FileInfo::Type::symlink);
    ASSERT_TRUE(fs.createDirectoryNew(path("folder/child")));
}

TEST_F(FileSystemTest, CreatesSymlinksWithOriginalTargetText) {
    ASSERT_TRUE(fs.createSymlink("missing", path("link")));
    const auto link = fs.info(path("link"));
    ASSERT_TRUE(link);
    EXPECT_EQ(link->type, FileInfo::Type::symlink);
    EXPECT_EQ(link->linkTarget, "missing");
    EXPECT_FALSE(fs.createSymlink("other", path("link")));
}

}  // namespace kc::test
