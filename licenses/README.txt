Third-party components in Doscord (Krug) 1.2.1-beta.2

The desktop program dynamically links Qt 6.8.3 (macOS, Windows) or the
system Qt 6 libraries (Arch). Qt modules include Core, Gui, Widgets, Network,
WebSockets, Svg, Multimedia and DBus where applicable. Qt is provided under
the GNU Lesser General Public License version 3, with the GNU GPL version 3
incorporated by reference. See LGPL-3.0.txt and GPL-3.0.txt. The desktop
source is included in the companion source archive, with CMake build files
for relinking to another Qt installation. Source for the upstream Qt release
is available at https://download.qt.io/archive/qt/6.8/6.8.3/submodules/ .
The Qt multimedia plugin uses dynamically linked FFmpeg libraries. See
LGPL-2.1.txt and https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz .
On Arch, Qt and FFmpeg are supplied by the distribution.
The Lucide 0.468.0 icons are covered by Lucide.txt.
Windows builds use the Microsoft Visual C++ runtime.

WebRTC calls use LiveKit C++ SDK 1.13.2 and its matching LiveKit FFI 0.17.0
(Copyright LiveKit, Apache License 2.0, see LiveKit.txt).
https://github.com/livekit/client-sdk-cpp/tree/v1.13.2
https://github.com/livekit/rust-sdks/tree/2a680901

The HTTP and WebSocket server links Drogon 1.9.14, Trantor 78e480f5
and JsonCpp 1.9.6. See Drogon.txt, Trantor.txt and JsonCpp.txt.
See server/install-drogon.cmake for sources and server/drogon-1.9.14.patch
for changes to HTTP request headers and WebSocket fragmentation.
The server uses cpp-httplib 0.72.0 for outgoing LiveKit requests
and nlohmann/json 3.12.0 for the application protocol, both MIT.
Source and notices are under vendor/ in the companion source archive.
The Mac local server uses OpenSSL 4.1.0 (OpenSSL.txt) and SQLite 3.54.1
(public domain, https://sqlite.org/). Linux builds use system libraries.

Screen sharing uses libvpx (VP8) and libyuv. Windows and macOS binaries
include libvpx v1.17.0 and libyuv revision 21e4fed99f7985967d2f41349e6492a20ef7eef0.
See libvpx-LICENSE.txt, libvpx-PATENTS.txt, libyuv-LICENSE.txt and
libyuv-PATENTS.txt. Upstream sources are available at
https://github.com/webmproject/libvpx/tree/v1.17.0
https://chromium.googlesource.com/libyuv/libyuv/+/21e4fed99f7985967d2f41349e6492a20ef7eef0

Microphone noise suppression uses RNNoise 0.2. The Windows and macOS
distributions include RNNoise and its default model. See RNNoise.txt.
Source https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz
SHA-256 90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37
Arch uses distribution packages for RNNoise and the PulseAudio client library.

Desktop update signatures use Monocypher 4.0.3 (including the optional
Ed25519 module). See Monocypher.txt and the notices in vendor/monocypher.
https://monocypher.org/download/monocypher-4.0.3.tar.gz

Audio conversion links to FFmpeg shared libraries libswresample and libavutil.
Optional H.264 encoding and decoding use libavcodec (see FFmpeg above).
Arch uses the system FFmpeg packages.
On Windows the client additionally uses the shared FFmpeg 9.1 libraries
from vcpkg (avcodec, avutil and swresample). Source code is available at
https://github.com/FFmpeg/FFmpeg/tree/n9.1 and the build recipe at
https://github.com/microsoft/vcpkg/tree/master/ports/ffmpeg .
The Windows build uses the NVENC API header from nv-codec-headers
n12.1.14.0 (MIT license, see NVENC.txt and vendor/nvcodec/nvEncodeAPI.h).
https://github.com/FFmpeg/nv-codec-headers/tree/n12.1.14.0
The NVENC runtime comes from the user's NVIDIA driver and is not included.
