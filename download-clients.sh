#!/bin/sh
# Optional v1.1.1 installers for the local Caddy download directory.
set -eu
CDPATH= cd "$(dirname "$0")"
base=https://github.com/disapkid/discord_2_0/releases/download/v1.1.1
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

fetch Krug-Windows-Setup.exe 9ef386a476e32afb5683a6640f41e961349fb9b9d6222a9df0271b466d05ed4b
fetch Krug-macOS.pkg e14f5ed1376e4c571bf4ee84db09c3daca08fa96b6271a808fdf03ad5670ce68
fetch Krug-Arch-Setup.tar.gz 02cf9656e68197c1cea2b24bdadbc4d96253af7d058d892eb93b8ebe853e1060
echo 'Три установщика проверены и готовы в download/.'
