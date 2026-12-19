#!/usr/bin/env bash
# Use the pinned Qt SDK on Apple Silicon, independent of Homebrew bottles.
set -euo pipefail
test "$(uname -m)" = arm64
cd "${RUNNER_TEMP:?}"
prefix=$RUNNER_TEMP/deps
mkdir -p "$prefix/include" "$prefix/lib"
python3 -m venv aqt-env
aqt-env/bin/python -m pip install --disable-pip-version-check aqtinstall==3.3.0
aqt-env/bin/aqt install-qt mac desktop 6.8.3 clang_64 -O qt --modules qtmultimedia qtwebsockets

extract_sources() {
    local dir=$1 url=$2 hash=$3
    curl --fail --location --retry 3 -o "$dir.tar.gz" "$url"
    echo "$hash  $dir.tar.gz" | shasum -a 256 -c -
    mkdir "$dir"
    tar -xf "$dir.tar.gz" -C "$dir" --strip-components=1
}

extract_sources gtest https://codeload.github.com/google/googletest/tar.gz/52eb8108c5bdec04579160ae17225d66034bd723 \
    745c55415660044610f7fcd3af7a6420d5de16a7dbb9ebfe2e131275676232be
cmake -S gtest -B gtest-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_GMOCK=OFF -DCMAKE_INSTALL_PREFIX="$prefix"
cmake --build gtest-build --target install

extract_sources vpx https://codeload.github.com/webmproject/libvpx/tar.gz/d168454ecd099805c675d4a98c66f4891373302a \
    5f6519823db1cc67fba023dc5dcf33abcd3fbab65d7e3c6f1d8ff00917a8c1c6
(cd vpx && ./configure --target=generic-gnu --disable-vp9 --disable-examples --disable-tools \
    --disable-unit-tests --disable-docs --prefix="$prefix" && make -j3 && make install)

extract_sources noise https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz \
    90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37
# The 0.2 tarball omits the Opus helper used by vec_neon.h on arm64.
printf '%s\n' '#include <string.h>' '#define OPUS_CLEAR(dst,n) memset((dst), 0, (n) * sizeof(*(dst)))' > noise/src/os_support.h
(cd noise && ./configure --disable-shared && make -j3)
cp noise/include/rnnoise.h "$prefix/include/"
cp noise/.libs/librnnoise.a "$prefix/lib/"

git init yuv
git -C yuv fetch --depth=1 https://chromium.googlesource.com/libyuv/libyuv 21e4fed99f7985967d2f41349e6492a20ef7eef0
git -C yuv checkout --detach FETCH_HEAD
cmake -S yuv -B yuv-build -G Ninja -DLIBYUV_DISABLE_JPEG=ON -DCMAKE_BUILD_TYPE=Release
cmake --build yuv-build --target yuv
cp yuv-build/libyuv.a "$prefix/lib/"
cp -R yuv/include/. "$prefix/include/"

# Qt ships matching universal dylibs but no public FFmpeg headers.
extract_sources ffmpeg https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz \
    40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6
(cd ffmpeg && ./configure --disable-everything --disable-autodetect --disable-programs --disable-doc \
    --disable-x86asm --disable-avcodec --disable-avformat --disable-avfilter --disable-avdevice \
    --disable-swscale --enable-swresample --prefix="$prefix" && make -j3 install-headers)
