#include <gtest/gtest.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <string>

namespace {
namespace fs = std::filesystem;
using Names = std::set<std::string>;

const std::map<std::string, Names> dependencies{
    {"server/application", {"domain", "application"}},
    {"client/network", {"protocol", "network"}},
    {"client/protocol", {"protocol", "domain"}},
    {"client/application", {"application", "domain", "protocol", "audio", "video", "platform"}},
    {"client/video", {"video", "domain", "protocol", "platform"}},
    {"client/audio", {"audio", "domain"}},
};

bool startsWith(const std::string& text, std::initializer_list<const char*> prefixes) {
    for (auto prefix : prefixes)
        if (text.rfind(prefix, 0) == 0)
            return true;
    return false;
}

TEST(Architecture, HeaderLocationsAndDirectDependencies) {
    const Names sources{".cpp", ".mm", ".cc", ".cxx"};
    const Names headers{".h", ".hpp"};
    const std::regex include(R"(^\s*#\s*include\s*[<"]([^">]+)[">])");
    for (const std::string area : {"client", "server", "tests"}) {
        ASSERT_TRUE(fs::is_directory(area));
        for (const auto& file : fs::recursive_directory_iterator(area)) {
            if (!file.is_regular_file())
                continue;
            const auto path = file.path();
            const auto ext = path.extension().string();
            if (!sources.count(ext) && !headers.count(ext))
                continue;
            SCOPED_TRACE(path.generic_string());
            auto part = path.begin();
            ++part;
            if (area != "tests")
                EXPECT_EQ(part->string(), sources.count(ext) ? "src" : "include");
            const auto layer = ++part == path.end() ? "" : part->string();
            const auto rule = dependencies.find(area + "/" + layer);
            std::ifstream in(path);
            ASSERT_TRUE(in);
            for (std::string line; std::getline(in, line);) {
                std::smatch match;
                if (!std::regex_search(line, match, include))
                    continue;
                const std::string name = match[1];
                SCOPED_TRACE(name);
                const fs::path inc(name);
                const auto module = inc.begin()->string();
                EXPECT_FALSE(sources.count(inc.extension().string()));
                EXPECT_EQ(std::find(inc.begin(), inc.end(), ".."), inc.end());
                if (layer == "domain") {
                    EXPECT_FALSE(
                        startsWith(name, {"Q", "libav", "libyuv", "vpx/", "sqlite3", "openssl/", "httplib",
                                          "drogon/", "trantor/", "nlohmann/", "windows.", "winrt/", "d3d",
                                          "dxgi", "pulse/", "rnnoise", "sys/", "netinet/", "unistd."}));
                    if (inc.extension() == ".hpp")
                        EXPECT_EQ(module, "domain");
                } else if (rule != dependencies.end()) {
                    if (inc.extension() == ".hpp" && module != "nlohmann")
                        EXPECT_TRUE(rule->second.count(module));
                    if (area == "server")
                        EXPECT_FALSE(startsWith(
                            name, {"httplib", "drogon/", "trantor/", "sqlite3", "openssl/", "sys/"}));
                    else
                        EXPECT_FALSE(startsWith(name, {"QtWidgets", "QDialog", "QLabel", "QWidget",
                                                       "QApplication", "QPushButton", "QMainWindow"}));
                }
            }
        }
    }
}
} // namespace
