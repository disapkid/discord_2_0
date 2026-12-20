#!/bin/sh
# Optional v1.2.1-beta.2 installers for the local Caddy download directory.
set -eu
CDPATH= cd "$(dirname "$0")"
base=https://github.com/disapkid/discord_2_0/releases/download/v1.2.1-beta.2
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

fetch Krug-Windows-Setup.exe 663e97c45f45f22ebe3a4a3c334bc16beb99c3d5959551695df3161742051b91
fetch Krug-macOS.pkg 7dcd998f9041f317946d947111540292b8d3c15bc8965d4bda4057fe6e48e1c9
fetch Krug-Arch-Setup.tar.gz b5bcd41e0132f7c6bf59d1c19ca083e07659702ea8e005437e7b6416899ac170
echo 'Три установщика проверены и готовы в download/.'
