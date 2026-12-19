#!/usr/bin/env bash
# Run at the repository root after makepkg, with the output directory as argument.
set -euo pipefail
out=${1:?Укажите каталог для пакета и архива}
name=Krug-Arch-Setup
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
bundle=$stage/$name
mkdir -p "$out" "$bundle/portable"
package=$(sed -n "s/^package='\(krug-desktop-[0-9.-]*-x86_64.pkg.tar.zst\)'$/\1/p" packaging/arch/setup.sh)
[[ -n "$package" && -f "packaging/arch/$package" ]]
pacman -Qp "packaging/arch/$package"
cp "packaging/arch/$package" "$out/"
cp "$out/$package" "$bundle/"
bsdtar -xf "$out/$package" -C "$stage" usr/bin/krug-desktop usr/lib/krug-desktop
ldd "$stage/usr/bin/krug-desktop" > "$stage/dependencies"
if grep -F 'not found' "$stage/dependencies"; then exit 1; fi
install -m755 "$stage/usr/bin/krug-desktop" "$bundle/portable/"
install -m644 "$stage/usr/lib/krug-desktop"/liblivekit{,_ffi}.so "$bundle/portable/"
patchelf --set-rpath '$ORIGIN' "$bundle/portable/krug-desktop"
ldd "$bundle/portable/krug-desktop" > "$stage/dependencies"
if grep -F 'not found' "$stage/dependencies"; then exit 1; fi
cp licenses/{LiveKit,Lucide,Monocypher,RNNoise,libvpx-{LICENSE,PATENTS},libyuv-{LICENSE,PATENTS}}.txt "$bundle/portable/"
cp packaging/arch/{setup.sh,Setup.txt} "$bundle/"
cp packaging/arch/Setup.desktop "$bundle/Установить Доскорд.desktop"
(
    cd "$bundle"
    sha256sum "$package" portable/* setup.sh Setup.txt 'Установить Доскорд.desktop' > SHA256SUMS
    sha256sum -c SHA256SUMS
)
tar -czf "$out/$name.tar.gz" -C "$stage" "$name"
gzip -t "$out/$name.tar.gz"
