#!/usr/bin/env bash
# Build from the commit only. Never copy the checkout, local DB or keys.
set -euo pipefail
out=${1:?Укажите каталог для архивов}
tag=${2:-}
version=$(git show HEAD:CMakeLists.txt | sed -nE 's/^project\(krug VERSION ([0-9.]+) LANGUAGES CXX\)$/\1/p')
release=$(git show HEAD:client/include/app/version.hpp | sed -nE 's/^inline constexpr char krugVersion\[\] = "([0-9.]+(-beta\.[1-9][0-9]*)?)";$/\1/p')
if [[ ! $version =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]] ||
   [[ "${release%-beta.*}" != "$version" || ( -n "$tag" && "$tag" != "v$release" ) ]]; then
    echo 'Тег vX.Y.Z или vX.Y.Z-beta.N должен совпадать с версиями клиента и CMake.' >&2
    exit 1
fi
git show HEAD:client/include/app/version.hpp | grep -Fx "inline constexpr char krugVersion[] = \"$release\";"
git show HEAD:client/Info.plist | grep -Fx "<key>CFBundleShortVersionString</key><string>$version</string>"
git show HEAD:client/Info.plist | grep -Fx "<key>CFBundleVersion</key><string>$version</string>"
git show HEAD:packaging/windows/setup.nsi | grep -Fx "!define VERSION \"$version\""
git show HEAD:packaging/arch/PKGBUILD | grep -Fx "pkgver=$version"

if git ls-tree -r --name-only HEAD | grep -Ei '(^|/)(\.env($|\.[^/]+$)|tls/|download/|[^/]*\.(key|pem|p12|pfx|invite|sqlite[^/]*|db(-[^/]*)?|files|uploads)(/|$))' | grep -vFx '.env.example'; then
    echo 'В коммите обнаружены файлы, которые нельзя включать в архивы.' >&2
    exit 1
fi
mkdir -p "$out"
git archive --format=zip --prefix=krug/ -o "$out/Krug-source.zip" HEAD
git archive --format=tar.gz --prefix=krug/ -o "$out/Krug-Server.tar.gz" HEAD -- \
    CMakeLists.txt Dockerfile .dockerignore .env.example compose.yaml compose.tls.yaml \
    Caddyfile Caddyfile.cert Krug.routes start.sh download-clients.sh README.md \
    server vendor/httplib.h vendor/httplib.LICENSE vendor/nlohmann \
    licenses/Drogon.txt licenses/Trantor.txt licenses/JsonCpp.txt \
    licenses/cpp-httplib.txt licenses/nlohmann-json.txt licenses/OpenSSL.txt \
    tests/{domain,outbox,store,hub,start,drogon,integration}_test.cpp tests/support/process.hpp
unzip -tq "$out/Krug-source.zip"
gzip -t "$out/Krug-Server.tar.gz"
