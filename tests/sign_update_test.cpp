#include "support/process.hpp"
#include "application/ports.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <set>

namespace {
using namespace test;
using Json = nlohmann::json;
std::string decode(const std::string& encoded) {
    std::string bytes(encoded.size(), '\0');
    int count = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
                                reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    if (count < 0)
        throw std::runtime_error("Invalid base64");
    for (auto it = encoded.rbegin(); it != encoded.rend() && *it == '='; ++it)
        --count;
    return bytes.substr(0, count);
}

class Signing : public testing::Test {
  protected:
    TempDir tmp;
    const fs::path root = tmp.path, release = root / "release files", key = root / "temporary key.pem",
                   manifest = release / "krug-update.json";
    fs::path script = fs::path(KRUG_SOURCE_DIR) / "packaging/sign-update.py";
    const std::string version = "1.1.2";
    const std::vector<std::string> names{"Krug-Windows-Setup.exe", "Krug-macOS.pkg",
                                         "krug-desktop-1.1.2-1-x86_64.pkg.tar.zst"};

    int run(Args args) { return Process(root, args).wait(); }
    void SetUp() override {
        fs::create_directory(release);
        ASSERT_EQ(run({"openssl", "genpkey", "-algorithm", "ED25519", "-out", key}), 0);
        write(manifest, "previous");
        for (size_t i = 0; i < names.size(); ++i)
            write(release / names[i], std::string(1048577 + i, char(i)));
    }
    int sign(const std::string& v, const fs::path& signer) {
        return run({KRUG_PYTHON, script, "--key", signer, "--version", v, "--dir", release});
    }
    std::set<fs::path> contents() {
        std::set<fs::path> result;
        for (const auto& entry : fs::directory_iterator(release))
            result.insert(entry.path());
        return result;
    }
    void rejected(const std::string& v, const fs::path& signer, const std::string& reason = "") {
        const auto before = contents();
        EXPECT_NE(sign(v, signer), 0);
        EXPECT_EQ(read(manifest), "previous");
        EXPECT_EQ(contents(), before);
        EXPECT_NE(read(root / "process.log").find(reason), std::string::npos);
    }
};

TEST_F(Signing, SignatureCoversExactVersionAndFileDigests) {
    fs::remove(manifest);
    ASSERT_EQ(sign(version, key), 0) << read(root / "process.log");
    const auto raw = read(manifest);
    ASSERT_EQ(sign(version, key), 0);
    EXPECT_EQ(read(manifest), raw);
    auto outer = Json::parse(raw);
    ASSERT_EQ(outer.size(), 2u);
    const auto payload = decode(outer.at("payload"));
    Json files = Json::object();
    for (const auto& name : names) {
        const auto bytes = read(release / name);
        files[name] = {{"size", bytes.size()}, {"sha256", identity::digest(bytes)}};
    }
    const Json expected = {{"app", "chat.krug.desktop"}, {"version", version}, {"files", files}};
    EXPECT_EQ(Json::parse(payload), expected);
    ASSERT_EQ(run({"openssl", "pkey", "-in", key, "-pubout", "-out", "public.pem"}), 0);
    write(root / "payload", payload);
    write(root / "signature", decode(outer.at("signature")));
    const Args verify = {"openssl",    "pkeyutl", "-verify", "-rawin",   "-pubin",   "-inkey",
                         "public.pem", "-in",     "payload", "-sigfile", "signature"};
    ASSERT_EQ(run(verify), 0);
    auto modified = payload;
    modified.replace(modified.find(version), version.size(), "1.1.3");
    write(root / "payload", modified);
    EXPECT_NE(run(verify), 0);
}

TEST_F(Signing, BetaKeepsStableManifestAndNumericPackageName) {
    const auto beta = release / "krug-update-beta.json";
    auto signBeta = [&](const std::string& number) {
        return run({KRUG_PYTHON, script, "--key", key, "--version", version, "--dir", release,
                    "--beta", number});
    };
    ASSERT_EQ(signBeta("1"), 0) << read(root / "process.log");
    const auto raw = read(beta);
    const auto payload = Json::parse(decode(Json::parse(raw).at("payload")));
    EXPECT_EQ(payload.at("version"), "1.1.2-beta.1");
    for (const auto& name : names)
        EXPECT_EQ(payload.at("files").at(name).at("sha256"), identity::digest(read(release / name)));
    for (auto invalid : {"", "0", "01", "1.2", "../1", "１"}) {
        SCOPED_TRACE(invalid);
        EXPECT_NE(signBeta(invalid), 0);
        EXPECT_EQ(read(beta), raw);
    }
    EXPECT_EQ(read(manifest), "previous");
}

TEST_F(Signing, InvalidVersionsNeverReplacePreviousManifest) {
    for (auto v : {"", "1.1", "v1.1.2", "1.01.2", "1.1.2.0", "1.1.2-rc", "1.1.2\n", "1.1.２",
                   "2147483648.1.2", "../1.1.2"}) {
        SCOPED_TRACE(v);
        rejected(v, key, "версию");
    }
}

TEST_F(Signing, MissingEmptyOrLinkedInstaller) {
    const auto file = release / names.back();
    fs::remove(file);
    rejected(version, key);
    write(file, "");
    rejected(version, key);
    fs::remove(file);
    fs::create_symlink(release / names.front(), file);
    rejected(version, key);
}

TEST_F(Signing, RejectsKeyInsideCheckoutOrReleaseAndLinkedKeys) {
    const auto checkout = root / "checkout";
    const auto copy = checkout / "packaging/sign-update.py";
    fs::create_directories(copy.parent_path());
    fs::copy_file(script, copy);
    script = copy;
    for (const auto& folder : {checkout, release}) {
        const auto unsafe = folder / "test.pem";
        write(unsafe, "placeholder");
        rejected(version, unsafe, "вне проекта");
        fs::create_symlink(unsafe, root / "alias");
        rejected(version, root / "alias", "вне проекта");
        fs::remove(root / "alias");
    }
    fs::create_hard_link(key, release / "linked.pem");
    rejected(version, key);
}

TEST_F(Signing, RejectsWrongKeyTypeAndInvalidPem) {
    const auto other = root / "other.pem";
    ASSERT_EQ(run({"openssl", "genpkey", "-algorithm", "X25519", "-out", other}), 0);
    rejected(version, other, "Ed25519");
    write(other, "not a private key");
    rejected(version, other);
}
} // namespace
