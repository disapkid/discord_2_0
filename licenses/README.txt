Third-party components in Krug 1.0.2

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
Windows runtime libraries from LLVM-MinGW 20240619 are covered by LLVM.txt.

The server uses cpp-httplib 0.72.0 and nlohmann/json 3.12.0, both MIT.
Source and notices are under vendor/ in the companion source archive.
The Mac local server uses OpenSSL 4.1.0 (OpenSSL.txt) and SQLite 3.54.0
(public domain, https://sqlite.org/). Linux builds use system libraries.
