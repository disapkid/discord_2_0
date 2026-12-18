#!/bin/sh
# Optional v1.1.4 installers for the local Caddy download directory.
set -eu
CDPATH= cd "$(dirname "$0")"
base=https://github.com/disapkid/discord_2_0/releases/download/v1.1.4
[ ! -L download ] || { echo 'Папка download не должна быть ссылкой.' >&2; exit 1; }
mkdir -p download
chmod 755 download
cd download

tmp=
trap 'if [ -n "$tmp" ]; then rm -f "$tmp"; fi' 0
trap 'exit 1' HUP INT TERM

verify() {
    printf '%s  %s\n' "$sum" "$1" | sha256sum -c - >/dev/null
}

fetch() {
    name=$1
    sum=$2
    if [ -L "$name" ] || [ -d "$name" ]; then
        echo "Ожидался обычный файл download/$name" >&2
        exit 1
    fi
    if [ -f "$name" ] && verify "$name" 2>/dev/null; then
        chmod 644 "$name"
        echo "Уже проверен  $name"
        return
    fi

    echo "Скачиваю  $name"
    tmp=$(mktemp .krug.XXXXXXXX)
    curl -q -fsSL --proto '=https' --proto-redir '=https' --retry 2 \
        --connect-timeout 15 --max-time 300 -o "$tmp" "$base/$name"
    verify "$tmp" || { echo "Не совпала SHA-256 для $name" >&2; exit 1; }
    chmod 644 "$tmp"
    mv -f "$tmp" "$name"
    tmp=
}

fetch Krug-Windows-Setup.exe ce05e62e0ca5f3b532deb0cb9d9cac1f1d6a5b6ccce9bfb2fdf1b0ae0c306fb0
fetch Krug-macOS.pkg 6ebe874f30461012f0d918ebeefe4791368d45cef986c6f60be28c6126ac9641
fetch Krug-Arch-Setup.tar.gz 6c0a36f2267e6ff20ac3a8d945b1e98991131e667c59ad6cfda7cb734889d933
echo 'Три установщика проверены и готовы в download/.'
