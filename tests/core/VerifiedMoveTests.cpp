#include <fstream>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "TestSupport.h"
#include "core/util/Drives.h"
#include "core/util/VerifiedMove.h"

using namespace maxdaw;
using namespace maxdaw::test;
using files::VerifiedMove;

namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& content) {
  files::createDirectories(file.parent_path());
  files::writeTextAtomic(file, content);
}

// More than one copy block, and different at every offset.
std::string recording(char seed, std::size_t size = (3u << 20) + 777) {
  std::string content(size, '\0');
  unsigned value = static_cast<unsigned char>(seed);
  for (auto& c : content) c = static_cast<char>((value = value * 1103515245u + 12345u) >> 16);
  return content;
}

std::size_t fileCount(const fs::path& directory) {
  std::size_t count = 0;
  files::walkFiles(directory, [&](const fs::path&) { ++count; });
  return count;
}

#if defined(_WIN32)
// Another program that has the file open and shares it only as `share` says.
struct OpenElsewhere {
  HANDLE handle;
  OpenElsewhere(const fs::path& file, DWORD share)
      : handle(CreateFileW(file.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr)) {
    REQUIRE(handle != INVALID_HANDLE_VALUE);
  }
  ~OpenElsewhere() { CloseHandle(handle); }
};

bool makeJunction(const fs::path& link, const fs::path& target) {
  const std::wstring command = L"cmd /c mklink /J \"" + fs::path(link).make_preferred().wstring() + L"\" \"" +
                               fs::path(target).make_preferred().wstring() + L"\" >nul";
  return _wsystem(command.c_str()) == 0;
}
#endif

}  // namespace

TEST_CASE("a verified move leaves one good copy of every file, at the new place", "[move]") {
  TempDir temp;
  const auto from = temp.path() / "projeto" / "audio";
  const auto to = temp.path() / files::fromUtf8("mídia") / "audio";
  const std::string voice = recording('v');
  write(from / files::fromUtf8("Refrão.wav"), voice);
  write(from / "takes" / "take 1.wav", recording('t', 1 << 20));  // exactly one block
  write(from / "empty.wav", "");
  const auto written = fs::last_write_time(from / files::fromUtf8("Refrão.wav"));

  VerifiedMove move({{from, to}});
  CHECK(move.files() == 3);
  CHECK(move.bytes() == voice.size() + (1 << 20));
  CHECK_FALSE(fs::exists(to));  // looking changes nothing

  double last = -1;
  bool forward = true;
  move.copy([&](double fraction, const std::string&) {
    forward = forward && fraction >= last && fraction <= 1.0;
    last = fraction;
    return true;
  });
  CHECK(forward);
  CHECK(last == 1.0);
  // Both places are complete until the caller says that the copies are in use.
  CHECK(fileCount(from) == 3);
  CHECK(fileCount(to) == 3);

  move.removeOriginals(std::chrono::milliseconds(500));
  CHECK(move.movedFiles() == 3);
  CHECK(move.movedBytes() == move.bytes());
  CHECK(move.kept().empty());
  CHECK_FALSE(fs::exists(from));  // and no empty folders stay behind
  CHECK(files::readText(to / files::fromUtf8("Refrão.wav")) == voice);
  CHECK(files::readText(to / "takes" / "take 1.wav") == recording('t', 1 << 20));
  CHECK(fs::file_size(to / "empty.wav") == 0);
  CHECK(fs::last_write_time(to / files::fromUtf8("Refrão.wav")) == written);
  CHECK(fileCount(to) == 3);  // no .part left
}

TEST_CASE("a move that was interrupted loses nothing and can be run again", "[move]") {
  TempDir temp;
  const auto from = temp.path() / "from";
  const auto to = temp.path() / "to";
  const std::string one = recording('1'), two = recording('2'), three = recording('3');
  write(from / "1.wav", one);
  write(from / "2.wav", two);
  write(from / "3.wav", three);
  const auto originalsAreWhole = [&] {
    return files::readText(from / "1.wav") == one && files::readText(from / "2.wav") == two && files::readText(from / "3.wav") == three;
  };

  SECTION("stopped while copying") {
    VerifiedMove move({{from, to}});
    // The second report of a file comes 100 ms after the first at the earliest: stop at
    // the first one that is not the start.
    int reports = 0;
    const auto error = expectError([&] { move.copy([&](double, const std::string&) { return ++reports < 1; }); });
    CHECK(error.code == errc::cancelled);
    CHECK_FALSE(error.hint.empty());
    CHECK(originalsAreWhole());
    CHECK(fileCount(to) == 0);  // half a copy is not left behind
  }
  SECTION("killed after copying, before anything was deleted") {
    { VerifiedMove(std::vector<VerifiedMove::Folder>{{from, to}}).copy(); }
    CHECK(originalsAreWhole());
    CHECK(fileCount(to) == 3);
  }
  SECTION("killed in the middle of a file and of the deleting") {
    write(to / "1.wav", one);
    fs::remove(from / "1.wav");
    write(to / "2.wav.moving.part", two.substr(0, 1000));
    write(to / "3.wav", three);

    VerifiedMove move({{from, to}});
    CHECK(move.files() == 2);
    move.copy();
    CHECK(files::readText(from / "2.wav") == two);
    move.removeOriginals(std::chrono::milliseconds(500));
    CHECK(move.movedFiles() == 2);
    CHECK(files::readText(to / "1.wav") == one);
    CHECK(files::readText(to / "2.wav") == two);
    CHECK(files::readText(to / "3.wav") == three);
    CHECK(fileCount(to) == 3);
    CHECK_FALSE(fs::exists(from));
    return;
  }

  VerifiedMove again({{from, to}});
  again.copy();
  again.removeOriginals(std::chrono::milliseconds(500));
  CHECK(again.movedFiles() == 3);
  CHECK(files::readText(to / "1.wav") == one);
  CHECK(files::readText(to / "2.wav") == two);
  CHECK(files::readText(to / "3.wav") == three);
  CHECK(fileCount(to) == 3);
}

TEST_CASE("a move never replaces a file that has the name already", "[move]") {
  TempDir temp;
  const auto project = temp.path() / "project";
  const auto media = temp.path() / "media";
  write(project / "audio" / "vox.wav", "old take");
  write(media / "audio" / "vox.wav", "new take");
  write(project / "audio" / "same.wav", "same");
  write(media / "audio" / "same.wav", "same");
  write(project / "renders" / "Song.wav", "monday");
  write(project / "renders" / "Song-2.wav", "tuesday");
  write(media / "renders" / "Song.wav", "wednesday");

  VerifiedMove move({{project / "audio", media / "audio"}, {project / "renders", media / "renders", /*renameOnConflict=*/true}});
  REQUIRE(move.kept().size() == 1);
  CHECK(move.kept()[0].file == project / "audio" / "vox.wav");
  CHECK(move.kept()[0].conflict);
  move.copy();
  move.removeOriginals(std::chrono::milliseconds(500));

  CHECK(files::readText(project / "audio" / "vox.wav") == "old take");
  CHECK(files::readText(media / "audio" / "vox.wav") == "new take");
  CHECK_FALSE(fs::exists(project / "audio" / "same.wav"));
  CHECK(files::readText(media / "renders" / "Song.wav") == "wednesday");
  std::set<std::string> renders;
  files::walkFiles(media / "renders", [&](const fs::path& file) { renders.insert(files::readText(file)); });
  CHECK(renders == std::set<std::string>{"monday", "tuesday", "wednesday"});
  CHECK_FALSE(fs::exists(project / "renders"));
}

TEST_CASE("files of the same name from two folders: the first one keeps it", "[move]") {
  TempDir temp;
  const auto first = temp.path() / "first";
  const auto second = temp.path() / "second";
  const auto to = temp.path() / "to";
  write(first / "vox.wav", "in use");
  write(second / "vox.wav", "shadowed");
  write(first / "both.wav", "both");
  write(second / "both.wav", "both");

  VerifiedMove move({{first, to}, {second, to}});
  move.copy();
  move.removeOriginals(std::chrono::milliseconds(500));
  CHECK(files::readText(to / "vox.wav") == "in use");
  CHECK(files::readText(second / "vox.wav") == "shadowed");
  CHECK(files::readText(to / "both.wav") == "both");
  CHECK_FALSE(fs::exists(second / "both.wav"));
  CHECK_FALSE(fs::exists(first));
  REQUIRE(move.kept().size() == 1);
  CHECK(move.movedFiles() == 3);
}

TEST_CASE("an original that changed after it was copied is not deleted", "[move]") {
  TempDir temp;
  const auto from = temp.path() / "from";
  const auto to = temp.path() / "to";
  write(from / "a.wav", "first version");
  write(from / "b.wav", "stays");
  VerifiedMove move({{from, to}});
  move.copy();
  write(from / "a.wav", "second version, recorded since");
  fs::remove(to / "b.wav");  // the copy is gone: the original is the only one
  move.removeOriginals(std::chrono::milliseconds(100));
  CHECK(files::readText(from / "a.wav") == "second version, recorded since");
  CHECK(files::readText(from / "b.wav") == "stays");
  CHECK(move.movedFiles() == 0);
  CHECK(move.kept().size() == 2);
}

TEST_CASE("unfinished files and files somebody wants to keep stay", "[move]") {
  TempDir temp;
  const auto from = temp.path() / "from";
  write(from / "Song.wav.part", "being exported");
  write(from / "named.wav", "x");
  write(from / "free.wav", "y");
  VerifiedMove move({{from, temp.path() / "to"}},
                    [](const fs::path& file) { return file.filename() == "named.wav" ? std::string("because") : std::string(); });
  CHECK(move.files() == 1);
  REQUIRE(move.kept().size() == 2);
  move.copy();
  move.removeOriginals(std::chrono::milliseconds(100));
  CHECK(fs::exists(from / "Song.wav.part"));
  CHECK(fs::exists(from / "named.wav"));
  CHECK_FALSE(fs::exists(from / "free.wav"));
}

TEST_CASE("a move into its own folder is refused, or is nothing to do", "[move]") {
  TempDir temp;
  const auto audio = temp.path() / "audio";
  write(audio / "vox.wav", "only one");
  CHECK(VerifiedMove({{audio, temp.path() / "." / "audio"}}).files() == 0);
  const auto error = expectError([&] { VerifiedMove move({{audio, audio / "media" / "audio"}}); });
  CHECK(error.code == errc::state);
  CHECK(files::readText(audio / "vox.wav") == "only one");
}

#if defined(_WIN32)

TEST_CASE("links are never followed, and a linked folder never costs the only copy", "[move]") {
  TempDir temp;
  const auto project = temp.path() / "project";
  const auto media = temp.path() / "media";
  files::createDirectories(project);
  files::createDirectories(media);

  SECTION("the project's audio folder is a junction to the media folder") {
    write(media / "audio" / "vox.wav", "only one");
    REQUIRE(makeJunction(project / "audio", media / "audio"));
    VerifiedMove move({{project / "audio", media / "audio"}});
    move.copy();
    move.removeOriginals(std::chrono::milliseconds(100));
    CHECK(move.movedFiles() == 0);
    CHECK(files::readText(media / "audio" / "vox.wav") == "only one");
  }
  SECTION("the media folder is a junction to the project's audio folder") {
    write(project / "audio" / "vox.wav", "only one");
    REQUIRE(makeJunction(media / "audio", project / "audio"));
    VerifiedMove move({{project / "audio", media / "audio"}});
    move.copy();
    move.removeOriginals(std::chrono::milliseconds(100));
    CHECK(files::readText(project / "audio" / "vox.wav") == "only one");
  }
  SECTION("a junction inside the folder stays, and so does what it points to") {
    write(temp.path() / "library" / "kick.wav", "shared sample");
    write(project / "audio" / "vox.wav", "vox");
    REQUIRE(makeJunction(project / "audio" / "library", temp.path() / "library"));
    VerifiedMove move({{project / "audio", media / "audio"}});
    REQUIRE(move.kept().size() == 1);
    move.copy();
    move.removeOriginals(std::chrono::milliseconds(100));
    CHECK(files::readText(temp.path() / "library" / "kick.wav") == "shared sample");
    CHECK(files::isLink(project / "audio" / "library"));
    CHECK(files::readText(media / "audio" / "vox.wav") == "vox");
    CHECK_FALSE(fs::exists(media / "audio" / "library"));
  }
  SECTION("one folder under two names the file system does not connect") {
    // What a network share of this computer looks like.
    write(project / "audio" / "vox.wav", "only one");
    std::wstring share = fs::absolute(project / "audio").make_preferred().wstring();
    share = L"\\\\localhost\\" + share.substr(0, 1) + L"$" + share.substr(2);
    std::error_code ec;
    if (!fs::is_directory(share, ec)) SKIP("no administrative share on this computer");
    try {
      VerifiedMove move({{project / "audio", share}});
      move.copy();
      move.removeOriginals(std::chrono::milliseconds(100));
    } catch (const CommandError& e) {
      CHECK(e.code == errc::state);
    }
    CHECK(files::readText(project / "audio" / "vox.wav") == "only one");
  }
}

TEST_CASE("files in use: an unreadable one stops the move, one still playing stays", "[move]") {
  TempDir temp;
  const auto from = temp.path() / "from";
  const auto to = temp.path() / "to";
  write(from / "a.wav", "aaa");
  write(from / "b.wav", "bbb");

  SECTION("cannot be read: nothing is deleted at all") {
    VerifiedMove move({{from, to}});
    {
      const OpenElsewhere locked(from / "b.wav", 0);
      const auto error = expectError([&] { move.copy(); });
      CHECK(error.code == errc::io);
      CHECK(std::string(error.what()).find("b.wav") != std::string::npos);
      CHECK(error.hint.find("still in its place") != std::string::npos);
    }
    CHECK(files::readText(from / "a.wav") == "aaa");
    CHECK(files::readText(from / "b.wav") == "bbb");
    CHECK(fileCount(to) == 1);  // the good copy of a.wav stays for the next time
  }
  SECTION("open for playing: its copy is made, the original stays and is reported") {
    VerifiedMove move({{from, to}});
    {
      const OpenElsewhere playing(from / "b.wav", FILE_SHARE_READ | FILE_SHARE_WRITE);
      move.copy();
      move.removeOriginals(std::chrono::milliseconds(150));
    }
    CHECK(move.movedFiles() == 1);
    REQUIRE(move.kept().size() == 1);
    CHECK(move.kept()[0].file == from / "b.wav");
    CHECK(files::readText(from / "b.wav") == "bbb");
    CHECK(files::readText(to / "b.wav") == "bbb");

    VerifiedMove again({{from, to}});
    again.copy();
    again.removeOriginals(std::chrono::milliseconds(150));
    CHECK(again.movedFiles() == 1);
    CHECK_FALSE(fs::exists(from));
  }
}

#endif

TEST_CASE("the drive for audio: a separate SSD with room, else the next best", "[drives]") {
  const auto drive = [](const char* root, std::uint64_t freeGb, std::optional<bool> ssd, bool external, unsigned disk) {
    DriveInfo info;
    info.root = root;
    info.freeBytes = freeGb << 30;
    info.totalBytes = 1000ull << 30;
    info.ssd = ssd;
    info.external = external;
    info.disk = disk;
    return info;
  };
  const DriveInfo system = drive("C:/", 160, true, false, 0);
  const DriveInfo projects = drive("D:/", 600, true, false, 1);
  const DriveInfo secondPartition = drive("P:/", 700, true, false, 1);
  const DriveInfo externalSsd = drive("S:/", 400, true, true, 2);
  const DriveInfo usbDisk = drive("E:/", 900, std::nullopt, true, 3);
  const DriveInfo hardDisk = drive("H:/", 800, false, false, 4);
  const DriveInfo fullSsd = drive("F:/", 5, true, false, 5);
  const auto best = [](const std::vector<DriveInfo>& drives, const std::optional<DriveInfo>& project) {
    const DriveInfo* found = recommendDrive(drives, project);
    return found == nullptr ? std::string() : found->root;
  };

  CHECK(best({system, projects, usbDisk}, projects) == "C:/");
  CHECK(best({system, projects, secondPartition, externalSsd, usbDisk}, projects) == "S:/");
  CHECK(best({system, projects, usbDisk}, std::nullopt) == "D:/");  // nothing open: most room
  CHECK(best({projects, fullSsd, usbDisk, hardDisk}, projects) == "D:/");
  CHECK(best({usbDisk, hardDisk}, std::nullopt) == "H:/");
  CHECK(best({usbDisk}, std::nullopt) == "E:/");
  CHECK(best({}, std::nullopt).empty());
}

TEST_CASE("free space is checked before anything big is written", "[drives]") {
  TempDir temp;
  CHECK_NOTHROW(requireFreeSpace(temp.path() / "not" / "yet" / "there", 1, "a test"));
  const auto error = expectError([&] { requireFreeSpace(temp.path() / "new", 1ull << 60, "the song"); });
  CHECK(error.code == errc::io);
  CHECK(std::string(error.what()).find("the song") != std::string::npos);
  CHECK(error.hint.find("media.info") != std::string::npos);

  const auto here = driveOf(temp.path() / "not there yet");
  REQUIRE(here.has_value());
  CHECK(here->totalBytes > 0);
  CHECK(here->freeBytes <= here->totalBytes);
  CHECK_FALSE(listDrives().empty());
}
