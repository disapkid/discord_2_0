@echo off
rem The official LiveKit DLL exposes the MSVC C++ ABI. Keep Qt and GoogleTest on the same ABI.
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_DIR=%%i"
call "%VS_DIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 || exit /b 1
pushd "%RUNNER_TEMP%" || exit /b 1
python -m pip install --disable-pip-version-check aqtinstall==3.3.0 || exit /b 1
python -m aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -O qt --modules qtmultimedia qtwebsockets || exit /b 1
vcpkg install --triplet x64-windows-release gtest libvpx "ffmpeg[core,avcodec,swresample]" || exit /b 1

rem Pin the same libyuv revision as macOS for the BT.709 conversion API.
git init yuv || exit /b 1
git -C yuv fetch --depth=1 https://chromium.googlesource.com/libyuv/libyuv 21e4fed99f7985967d2f41349e6492a20ef7eef0 || exit /b 1
git -C yuv checkout --detach FETCH_HEAD || exit /b 1
cmake -S yuv -B yuv-build -G Ninja -DLIBYUV_DISABLE_JPEG=ON -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build yuv-build --target yuv || exit /b 1

rem RNNoise 0.2 has no Windows vcpkg port. Build the portable sources with clang-cl and /MD.
curl.exe -fLSs --retry 3 -o noise.tar.gz https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz || exit /b 1
certutil -hashfile noise.tar.gz SHA256 | findstr /i 90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37 >nul || exit /b 1
tar -xzf noise.tar.gz || exit /b 1
pushd rnnoise-0.2 || exit /b 1
clang-cl /nologo /O2 /MD /std:c11 /Iinclude /c src\denoise.c src\rnn.c src\pitch.c src\kiss_fft.c src\celt_lpc.c src\nnet.c src\nnet_default.c src\parse_lpcnet_weights.c src\rnnoise_data.c src\rnnoise_tables.c || exit /b 1
lib /nologo /out:rnnoise.lib *.obj || exit /b 1
popd

set "QT_ROOT=%RUNNER_TEMP%\qt\6.8.3\msvc2022_64"
set "DEPS=%VCPKG_INSTALLATION_ROOT%\installed\x64-windows-release"
set "KRUG_PREFIX=%QT_ROOT%;%DEPS%;%RUNNER_TEMP%\yuv;%RUNNER_TEMP%\yuv-build;%RUNNER_TEMP%\rnnoise-0.2"
set "PATH=%QT_ROOT%\bin;%DEPS%\bin;%PATH%"
popd
