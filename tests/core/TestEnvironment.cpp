// Keeps every core test away from the user's own data: settings, running hosts and git
// configuration come from a folder of this test process, removed when it ends.

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include "TestSupport.h"

namespace {

void setVariable(const char* name, const std::string& value) {
#if defined(_WIN32)
  _wputenv_s(maxdaw::files::fromUtf8(name).c_str(), maxdaw::files::fromUtf8(value).c_str());
#else
  value.empty() ? unsetenv(name) : setenv(name, value.c_str(), 1);
#endif
}

class PrivateData : public Catch::EventListenerBase {
 public:
  using Catch::EventListenerBase::EventListenerBase;

  void testRunStarting(const Catch::TestRunInfo&) override {
    folder_.emplace();
    maxdaw::files::writeTextAtomic(folder_->path() / "gitconfig", "");
    setVariable("MAXDAW_DATA_DIR", folder_->utf8() + "/data");
    setVariable("MAXDAW_MEDIA_DIR", "");
    // Nothing a test does shows up in the window in which the human follows the agents. The
    // tests of that window switch it on for a folder of their own.
    setVariable("MAXDAW_LIVE", "off");
    setVariable("MAXDAW_LIVE_DIR", folder_->utf8() + "/live");
    setVariable("MAXDAW_SONG", "");
    setVariable("MAXDAW_LANG", "en");
    setVariable("GIT_CONFIG_GLOBAL", folder_->utf8() + "/gitconfig");
    setVariable("GIT_CONFIG_NOSYSTEM", "1");
    // A repository around the temporary directory is not the one of a test's project.
    setVariable("GIT_CEILING_DIRECTORIES", maxdaw::files::toUtf8(std::filesystem::temp_directory_path().parent_path()));
  }
  void testRunEnded(const Catch::TestRunStats&) override { folder_.reset(); }

 private:
  std::optional<maxdaw::test::TempDir> folder_;
};

}  // namespace

CATCH_REGISTER_LISTENER(PrivateData)
