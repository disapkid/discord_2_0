#include "support/process.hpp"
#include <gtest/gtest.h>

namespace {
using namespace test;
class Launcher : public testing::Test {
  protected:
    TempDir tmp;
    const fs::path home = tmp.path, bin = home / "bin", config = home / ".env";
    const std::string domain = "chat.example.org";
    const std::string invite = "testInvite0123456789";
    std::string output;

    void stub(const std::string& name, const std::string& script) {
        write(bin / name, "#!/bin/sh\nset -eu\n" + script + "\n");
        fs::permissions(bin / name, fs::perms::owner_all);
    }
    void SetUp() override {
        fs::copy_file(fs::path(KRUG_SOURCE_DIR) / "start.sh", home / "start.sh");
        fs::create_directory(bin);
        for (auto tool : {"awk", "dirname", "grep", "head", "mkdir", "mktemp", "mv", "rm", "sed", "tr"}) {
            auto path = fs::path("/usr/bin") / tool;
            fs::create_symlink(fs::exists(path) ? path : fs::path("/bin") / tool, bin / tool);
        }
        stub("docker", R"sh(
case " $* " in
  *" version "*) echo "Docker Compose version v2.32.0" ;;
  *" up "*) echo started >> "$HOME/start.log"; test ! -f "$HOME/fail-up" ;;
  *" exec -T krug printenv KRUG_REGISTRATION "*)
    mode=$(sed -n 's/^KRUG_REGISTRATION=//p' .env)
    echo "${KRUG_REGISTRATION:-${mode:-open}}" ;;
  *" exec "*|*" run "*) echo read >> "$HOME/invite.log"; echo "$TEST_INVITE" ;;
esac)sh");
        fs::create_symlink(bin / "docker", bin / "docker-compose");
        stub("curl", R"sh(
for arg do
    case "$arg" in http://*|https://*) echo "$arg" >> "$HOME/urls.log" ;; esac
done
printf 'HTTP/2 200\r\nX-Krug: 1\r\n\r\n')sh");
        stub("sleep", "exit 0");
    }
    int launch(Args args = {}, const std::string& mode = "") {
        for (auto file : {"urls.log", "start.log", "invite.log"})
            write(home / file, "");
        Args cmd{"/usr/bin/env",          "-i",      "PATH=" + bin.string(), "HOME=" + home.string(),
                 "TEST_INVITE=" + invite, "LC_ALL=C"};
        if (!mode.empty())
            cmd.push_back("KRUG_REGISTRATION=" + mode);
        cmd.insert(cmd.end(), {"/bin/sh", "./start.sh"});
        cmd.insert(cmd.end(), args.begin(), args.end());
        const int result = Process(home, cmd).wait();
        output = read(home / "process.log");
        return result;
    }
    void check(int port, Args args = {}, const std::string& mode = "") {
        ASSERT_EQ(launch(args, mode), 0) << output;
        const auto origin = "https://" + domain + ":" + std::to_string(port);
        EXPECT_FALSE(read(home / "start.log").empty());
        EXPECT_NE(output.find(origin + "/#invite=" + invite), std::string::npos);
        EXPECT_NE(read(home / "urls.log").find(origin + "/health\n"), std::string::npos);
    }
};

TEST_F(Launcher, DefaultAndCustomPortSurviveRestart) {
    check(8443, {domain});
    ASSERT_TRUE(fs::is_regular_file(config));
    check(8443);
    check(9443, {domain, "9443"});
    EXPECT_NE(read(config).find("KRUG_HTTPS_PORT=9443"), std::string::npos);
    check(9443);
}

TEST_F(Launcher, LiveKitSecretIsPrivateStableAndUnique) {
    check(8443, {domain});
    const std::string key = "KRUG_LIVEKIT_SECRET=";
    const auto first = read(config);
    const auto pos = first.find(key);
    ASSERT_NE(pos, std::string::npos);
    const auto value = first.substr(pos + key.size(), 64);
    ASSERT_EQ(value.size(), 64u);
    EXPECT_EQ(value.find_first_not_of("0123456789abcdef"), std::string::npos);
    EXPECT_EQ(output.find(value), std::string::npos);
    check(9443, {domain, "9443"});
    EXPECT_NE(read(config).find(key + value), std::string::npos);
    EXPECT_EQ(output.find(value), std::string::npos);
    write(config, "KRUG_DOMAIN=" + domain + "\n");
    check(8443);
    EXPECT_EQ(read(config).find(value), std::string::npos);
    EXPECT_NE(read(config).find(key), std::string::npos);
}

TEST_F(Launcher, ParsesHttpsWithPort) {
    check(9443, {"https://" + domain + ":9443/"});
}

TEST_F(Launcher, PreservesCustomNameInLegacyConfig) {
    const std::string name = "KRUG_NAME=\"Вечер с друзьями\"";
    write(config, "KRUG_DOMAIN=" + domain + "\n" + name + "\n");
    check(8443);
    EXPECT_NE(read(config).find(name), std::string::npos);
    check(9443, {domain, "9443"});
    check(9443);
    EXPECT_NE(read(config).find(name), std::string::npos);
}

TEST_F(Launcher, ClosedRegistrationNeverReadsOrPrintsInvite) {
    for (bool overrideMode : {true, false}) {
        write(config,
              "KRUG_DOMAIN=" + domain + "\nKRUG_REGISTRATION=" + (overrideMode ? "open" : "closed") + "\n");
        ASSERT_EQ(launch({}, overrideMode ? "closed" : ""), 0);
        EXPECT_NE(output.find("https://" + domain + ":8443"), std::string::npos);
        EXPECT_NE(output.find("Регистрация закрыта"), std::string::npos);
        EXPECT_NE(output.find("docker compose exec -T krug cat /data/krug.sqlite.invite"), std::string::npos);
        EXPECT_EQ(output.find("#invite="), std::string::npos);
        EXPECT_EQ(output.find(invite), std::string::npos);
        EXPECT_TRUE(read(home / "invite.log").empty());
    }
    check(8443, {}, "open");
}

TEST_F(Launcher, MissingKeyDoesNotDisableCertificateMode) {
    const auto tls = home / "tls";
    fs::create_directory(tls);
    write(tls / "fullchain.pem", "fixture");
    write(tls / "privkey.pem", "fixture");
    check(8443, {domain});
    fs::remove(tls / "privkey.pem");
    EXPECT_NE(launch(), 0);
    EXPECT_NE(read(config).find("KRUG_TLS_MODE=cert"), std::string::npos);
    EXPECT_TRUE(read(home / "start.log").empty());
    EXPECT_TRUE(read(home / "urls.log").empty());
}

TEST_F(Launcher, ComposeFailureStopsLaunch) {
    write(home / "fail-up", "");
    EXPECT_NE(launch({domain}), 0);
    EXPECT_FALSE(read(home / "start.log").empty());
    EXPECT_TRUE(read(home / "urls.log").empty());
    EXPECT_EQ(output.find(invite), std::string::npos);
}

TEST_F(Launcher, RejectsInvalidPortsBeforeStartingDocker) {
    for (auto port : {"443", "80", "0", "65536", "garbage", "9443abc"}) {
        SCOPED_TRACE(port);
        EXPECT_NE(launch({domain, port}), 0);
        EXPECT_TRUE(read(home / "start.log").empty());
        EXPECT_TRUE(read(home / "urls.log").empty());
    }
}
} // namespace
