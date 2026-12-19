#!/bin/bash
# Build the Apple Silicon desktop client installer, with no server or startup job.
set -euo pipefail

if [[ $# != 2 || ! -d "$1/Contents" || "$2" != *.pkg ]]; then
    echo "Usage: $0 /path/to/Krug.app /output/path/Krug-macOS.pkg" >&2
    exit 2
fi
app=$1
output=$2
project=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/krug-pkg.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT

plist="$app/Contents/Info.plist"
version=$(plutil -extract CFBundleShortVersionString raw "$plist")
bundle=$(plutil -extract CFBundleIdentifier raw "$plist")
pattern='^(0|[1-9][0-9]{0,9})([.](0|[1-9][0-9]{0,9})){2}$'
[[ "$bundle" == "chat.krug.desktop" && "$version" =~ $pattern &&
   "$(plutil -extract CFBundleVersion raw "$plist")" == "$version" &&
   "$(plutil -extract CFBundleExecutable raw "$plist")" == Krug &&
   "$(plutil -extract CFBundlePackageType raw "$plist")" == APPL ]] || {
    echo 'Unexpected app identifier or version.' >&2
    exit 1
}
[[ "$(lipo -archs "$app/Contents/MacOS/Krug")" == arm64 ]] || {
    echo "Для клиента нужна сборка arm64 для Apple Silicon." >&2
    exit 1
}
mkdir -p "$tmp/root" "$tmp/resources" "$tmp/scripts"
sed "s/@PACKAGE_VERSION@/$version/g" "$project/packaging/macos/preinstall.in" > "$tmp/scripts/preinstall"
chmod 755 "$tmp/scripts/preinstall"
copy="$tmp/root/Krug.app"
# ditto thins universal Qt binaries and silently omits Intel-only files.
# Walk the original bundle so a missing plugin also fails the build.
ditto --arch arm64 --noextattr --norsrc --noqtn "$app" "$copy"
for name in Frameworks/liblivekit.dylib Frameworks/liblivekit_ffi.dylib PlugIns/platforms/libqcocoa.dylib; do
    [[ "$(lipo -archs "$copy/Contents/$name")" == arm64 ]] || {
        echo "В пакете нет версии $name для Apple Silicon." >&2
        exit 1
    }
done
find "$app/Contents" -type f -print0 | while IFS= read -r -d '' binary; do
    name=${binary#"$app"/}
    kind=$(file -b "$binary")
    [[ $kind == Mach-O* ]] || continue
    [[ -f "$copy/$name" && "$(lipo -archs "$copy/$name")" == arm64 ]] || {
        echo "Несовместимый компонент для Apple Silicon: $name" >&2
        exit 1
    }
done
ditto --noextattr --norsrc --noqtn "$project/licenses" "$copy/Contents/Resources/licenses"
codesign --force --deep --sign - "$copy"
codesign --verify --deep --strict --all-architectures "$copy"

cat > "$tmp/components.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><array><dict>
  <key>RootRelativeBundlePath</key><string>Krug.app</string>
  <key>BundleIsRelocatable</key><false/>
  <key>BundleIsVersionChecked</key><true/>
  <key>BundleHasStrictIdentifier</key><true/>
  <key>BundleOverwriteAction</key><string>upgrade</string>
</dict></array></plist>
PLIST

pkgbuild --root "$tmp/root" --install-location /Applications \
    --identifier "$bundle.pkg" --version "$version" --ownership recommended \
    --scripts "$tmp/scripts" \
    --component-plist "$tmp/components.plist" "$tmp/client.pkg"

cat > "$tmp/resources/welcome.html" <<'HTML'
<!doctype html>
<html lang="ru"><head><meta charset="utf-8">
<style>body{font:14px -apple-system,Helvetica,sans-serif;line-height:1.45}h1{font-size:22px}</style>
</head><body>
<h1>Добро пожаловать в «Доскорд»</h1>
<p>Для установки нужен Mac с процессором Apple Silicon и macOS 12.3 или новее.</p>
<p>По умолчанию выбран каталог «Программы». На шаге настройки можно выбрать другую папку. Для обновления выберите ту же папку, где находится Krug.app.</p>
<p>Перед обновлением закройте «Доскорд». Установщик проверит версию в выбранной папке. Более новая версия останется на месте.</p>
<p>После установки откройте <b>Доскорд</b> (Krug.app) в выбранной папке. Введите адрес сервера и войдите в свой аккаунт. Для регистрации понадобится код приглашения от владельца сервера.</p>
<p>Сервер устанавливается отдельно. Клиент запускается вручную.</p>
</body></html>
HTML

cat > "$tmp/distribution.xml" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Доскорд</title>
  <welcome file="welcome.html" mime-type="text/html"/>
  <options customize="always" require-scripts="false" hostArchitectures="arm64"/>
  <domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>
  <volume-check><allowed-os-versions><os-version min="12.3"/></allowed-os-versions></volume-check>
  <choices-outline><line choice="client"/></choices-outline>
  <choice id="client" visible="true" start_selected="true" customLocation="/Applications"
          customLocationAllowAlternateVolumes="true" title="Доскорд $version"
          description="Для обновления выберите папку, где уже находится Krug.app.">
    <pkg-ref id="$bundle.pkg"/>
  </choice>
  <pkg-ref id="$bundle.pkg" version="$version" onConclusion="none">client.pkg</pkg-ref>
  <pkg-ref id="$bundle.pkg"><must-close><app id="$bundle"/></must-close></pkg-ref>
</installer-gui-script>
XML
productbuild --distribution "$tmp/distribution.xml" --resources "$tmp/resources" \
    --package-path "$tmp" "$tmp/Krug.pkg"
pkgutil --expand-full "$tmp/Krug.pkg" "$tmp/check"
test "$(xmllint --xpath 'string(//options/@hostArchitectures)' "$tmp/check/Distribution")" = arm64
test -x "$tmp/check/client.pkg/Scripts/preinstall"
cmp "$tmp/scripts/preinstall" "$tmp/check/client.pkg/Scripts/preinstall"
codesign --verify --deep --strict --all-architectures "$tmp/check/client.pkg/Payload/Krug.app"
mkdir -p "$(dirname "$output")"
mv "$tmp/Krug.pkg" "$output"
printf 'Installer ready: %s\n' "$output"
