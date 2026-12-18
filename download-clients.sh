#!/bin/sh
# Optional v1.0.2 installers for the local Caddy download directory.
set -eu
CDPATH= cd "$(dirname "$0")"
base=https://github.com/disapkid/discord_2_0/releases/download/v1.0.2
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

fetch Krug-Windows-Setup.exe c842368dc78d26917e2b20d522949064479531606595be57f64949aed49f890c
fetch Krug-macOS.pkg a3f513d5ab7e0e690500cc75b50a3f74dd39c45f2cdff5f91e4c3e6226d9f04a
fetch Krug-Arch-Setup.tar.gz 12a990a71e4c68e8ff8c01812fabc384f72abbb20829908c0fc72ccd4a7ac86d
echo 'Три установщика проверены и готовы в download/.'
