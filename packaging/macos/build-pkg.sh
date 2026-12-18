#!/bin/bash
# Build the universal desktop client installer on macOS, with no server or startup job.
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

version=$(plutil -extract CFBundleShortVersionString raw "$app/Contents/Info.plist")
bundle=$(plutil -extract CFBundleIdentifier raw "$app/Contents/Info.plist")
[[ "$bundle" == "chat.krug.desktop" && "$version" =~ ^[0-9]+([.][0-9]+)*$ ]] || {
    echo 'Unexpected app identifier or version.' >&2
    exit 1
}
archs=" $(lipo -archs "$app/Contents/MacOS/Krug") "
[[ "$archs" == *" x86_64 "* && "$archs" == *" arm64 "* ]] || {
    echo 'Expected a universal Intel and Apple Silicon app.' >&2
    exit 1
}
mkdir -p "$tmp/root" "$tmp/resources"
copy="$tmp/root/Krug.app"
ditto --noextattr --norsrc --noqtn "$app" "$copy"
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
    --component-plist "$tmp/components.plist" "$tmp/client.pkg"

cat > "$tmp/resources/welcome.html" <<'HTML'
<!doctype html>
<html lang="ru"><head><meta charset="utf-8">
<style>body{font:14px -apple-system,Helvetica,sans-serif;line-height:1.45}h1{font-size:22px}</style>
</head><body>
<h1>Добро пожаловать в «Круг»</h1>
<p>Установщик добавит клиент для переписки и звонков в папку «Программы».</p>
<p>Если «Круг» уже запущен, закройте его перед установкой.</p>
<p>После установки откройте <b>Krug</b> в папке «Программы». Введите адрес сервера и войдите в свой аккаунт. Для регистрации понадобится код приглашения от владельца сервера.</p>
<p>Сервер устанавливается отдельно. Клиент запускается вручную.</p>
</body></html>
HTML

cat > "$tmp/distribution.xml" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Круг</title>
  <welcome file="welcome.html" mime-type="text/html"/>
  <options customize="never" require-scripts="false" hostArchitectures="x86_64,arm64"/>
  <domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>
  <volume-check><allowed-os-versions><os-version min="12.0"/></allowed-os-versions></volume-check>
  <choices-outline><line choice="client"/></choices-outline>
  <choice id="client" visible="false" title="Круг"><pkg-ref id="$bundle.pkg"/></choice>
  <pkg-ref id="$bundle.pkg" version="$version" onConclusion="none">client.pkg</pkg-ref>
</installer-gui-script>
XML
productbuild --distribution "$tmp/distribution.xml" --resources "$tmp/resources" \
    --package-path "$tmp" "$tmp/Krug.pkg"
pkgutil --expand-full "$tmp/Krug.pkg" "$tmp/check"
codesign --verify --deep --strict --all-architectures "$tmp/check/client.pkg/Payload/Krug.app"
mkdir -p "$(dirname "$output")"
mv "$tmp/Krug.pkg" "$output"
printf 'Installer ready: %s\n' "$output"
