#!/usr/bin/env bash
# Use the executable from the tested image and deployment files from the same source archive.
set -euo pipefail
out=${1:?Укажите каталог с Krug-Server.tar.gz}
binary=${2:?Укажите исполняемый файл сервера Linux x86-64}
source_archive="$out/Krug-Server.tar.gz"
bundle="$out/Krug-Server-linux-amd64.tar.gz"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

export LC_ALL=C
readelf -h "$binary" > "$tmp/elf"
grep -Eq 'Class: +ELF64' "$tmp/elf"
grep -Eq 'Machine: +Advanced Micro Devices X86-64' "$tmp/elf"
grep -Eq 'Type: +(EXEC|DYN) ' "$tmp/elf"
tar -xzf "$source_archive" -C "$tmp" krug/{.env.example,compose.yaml,compose.tls.yaml,Caddyfile,Caddyfile.cert,Krug.routes,start.sh,download-clients.sh,README.md,licenses}
root="$tmp/krug"
install -m 755 "$binary" "$root/krug-linux-amd64"
printf '%s\n' '*' '!krug-linux-amd64' '!licenses/' > "$root/.dockerignore"

# Keep the same unprivileged runtime, dependencies and entry point in both packages.
tar -xOzf "$source_archive" krug/Dockerfile | sed -n '/^FROM .* AS runtime$/,$p' > "$tmp/runtime"
grep -Fxq 'COPY --from=build /src/build/krug /usr/local/bin/krug' "$tmp/runtime"
{
    echo 'FROM scratch AS build'
    echo 'COPY krug-linux-amd64 /src/build/krug'
    cat "$tmp/runtime"
} > "$root/Dockerfile"
tar -czf "$bundle" -C "$tmp" krug
gzip -t "$bundle"
