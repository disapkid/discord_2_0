#!/bin/sh
# Optional v1.1.0 installers for the local Caddy download directory.
set -eu
CDPATH= cd "$(dirname "$0")"
base=https://github.com/disapkid/discord_2_0/releases/download/v1.1.0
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

fetch Krug-Windows-Setup.exe 8e64f87881534b047af93a770645dd97b117d3b4d5444247f3f5b376df533eae
fetch Krug-macOS.pkg e0288fc62cd0f9d63dde7e5ebbb8e136e8076d08acf9c4220eb177d4a3daf970
fetch Krug-Arch-Setup.tar.gz 6bb28971db4f48feb7c0daaa916fb63dcc41fa235136deff9f6647ee58bf86bf
echo 'Три установщика проверены и готовы в download/.'
