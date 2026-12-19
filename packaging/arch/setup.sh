#!/usr/bin/env bash
# Launch only as the current user. Elevation applies to pacman alone.
set -u
cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")" || exit 1
package='krug-desktop-1.2.1-1-x86_64.pkg.tar.zst'
release=${package#krug-desktop-}
release=${release%-x86_64.pkg.tar.zst}
client='portable/krug-desktop'

finish() {
    printf '\n%s\n' "$2"
    read -r -p 'Нажмите Enter, чтобы закрыть окно. ' _ || true
    exit "$1"
}

confirm() {
    local answer
    read -r -p "$1 [д/Н] " answer || return 1
    case "$answer" in
        д|Д|да|Да|ДА|y|Y|yes|YES) return 0 ;;
        *) return 1 ;;
    esac
}

action() {
    if [[ -z "$1" ]]; then
        printf 'Установить'
    elif [[ "$1" == "$release" ]]; then
        printf 'Переустановить'
    elif command -v vercmp >/dev/null && [[ "$(vercmp "$1" "$release")" == 1 ]]; then
        printf 'Установить предыдущую версию'
    else
        printf 'Обновить'
    fi
}

launch() {
    [[ -x "$1" ]] || finish 1 "У файла $1 нет права запуска. Проверьте свойства файла и папки."
    printf '\nЗапускаю %s. Закройте приложение, чтобы вернуться в терминал.\n' "$1"
    "$1" && exit 0
    printf '\nКлиент завершился с ошибкой. Проверьте вывод выше.\n'
    printf 'Недостающие зависимости по данным pacman (если есть)\n'
    pacman -T 'qt6-base>=6.12' qt6-svg qt6-websockets qt6-multimedia qt6-multimedia-ffmpeg qt6-wayland \
        ffmpeg 'libavcodec.so=63-64' 'libavutil.so=61-64' 'libswresample.so' libvpx libyuv libpulse rnnoise pipewire xdg-desktop-portal curl openssl-3 || true
    finish 1 "Для установки с зависимостями выберите пункт 1 или выполните sudo pacman -U ./$package"
}

# A local receipt describes only files this installer owns. Never interpret file
# names or execute commands from a receipt in the user-selected directory.
legacy_files=(krug-desktop Lucide.txt libvpx-LICENSE.txt libvpx-PATENTS.txt libyuv-LICENSE.txt libyuv-PATENTS.txt RNNoise.txt Monocypher.txt)
rtc_files=(liblivekit.so liblivekit_ffi.so LiveKit.txt)
files=("${legacy_files[@]}" "${rtc_files[@]}")
receipt='.doscord-portable'
manifest() (
    cd -P -- "$1" || exit 1
    printf 'doscord-portable %s\n' "$2"
    shift 2
    sha256sum -- "$@"
)

inspect_copy() {
    local target=$1 item line actual
    previous=''
    [[ ! -L "$target" ]] || finish 1 'Укажите саму папку, а не символическую ссылку.'
    [[ -e "$target" ]] || return 0
    [[ -d "$target" && -O "$target" && -w "$target" && -x "$target" ]] ||
        finish 1 'Выберите свою папку с правом записи.'
    for item in "$receipt" "${files[@]}"; do
        [[ ! -L "$target/$item" ]] || finish 1 "Обнаружена символическая ссылка $item. Выберите другую папку."
        if [[ -e "$target/$item" ]]; then
            [[ -f "$target/$item" && -O "$target/$item" && -f "$target/$receipt" ]] ||
                finish 1 "Файл $item уже занят. Выберите другую папку, чтобы сохранить свои файлы."
        fi
    done
    [[ -f "$target/$receipt" ]] || return 0
    IFS= read -r line < "$target/$receipt" || finish 1 'Не удалось прочитать сведения об установленной копии.'
    [[ "$line" =~ ^doscord-portable[[:space:]]([0-9]+\.[0-9]+\.[0-9]+-[0-9]+)$ ]] ||
        finish 1 'Не удалось определить версию. Выберите другую папку.'
    previous=${BASH_REMATCH[1]}
    # A pre-WebRTC receipt owns none of the new paths.
    local owned=("${legacy_files[@]}")
    for item in "${rtc_files[@]}"; do
        if [[ -e "$target/$item" ]]; then owned=("${files[@]}"); break; fi
    done
    actual=$(manifest "$target" "$previous" "${owned[@]}") && [[ "$actual" == "$(<"$target/$receipt")" ]] ||
        finish 1 'Файлы установленной копии изменены. Чтобы сохранить их, выберите другую папку.'
}

install_portable() {
    local target previous was item stage replace=-n
    local default="$HOME/.local/opt/doscord"
    printf '\nУкажите отдельную папку приложения. Введите путь без кавычек, можно с пробелами.\n'
    IFS= read -r -p "Папка [$default]: " target || exit 0
    target=${target:-$default}
    case "$target" in
        '~/'*) target="$HOME/${target:2}" ;;
        /*) ;;
        *) finish 1 'Нужен абсолютный путь или путь с ~/ в начале.' ;;
    esac
    while [[ "$target" != / && "$target" == */ ]]; do target=${target%/}; done
    inspect_copy "$target"
    was=$previous
    [[ -z "$was" ]] || printf 'В выбранной папке уже установлен «Доскорд» %s.\n' "$was"
    printf 'Папка установки  %s\n' "$target"
    printf 'Обновление из клиента через pacman установит системную версию в /usr/bin.\n'
    printf 'Чтобы обновить эту копию, снова выберите пункт 3 и ту же папку.\n'
    confirm "$(action "$was") «Доскорд» ($release) в этой папке?" || exit 0

    umask 077
    mkdir -p -- "$target" || finish 1 'Не удалось создать папку.'
    stage=$(mktemp -d "$target/.doscord.XXXXXXXX") || finish 1 'Не удалось подготовить копию.'
    trap 'for item in "${files[@]}" "$receipt"; do rm -f -- "$stage/$item"; done; rmdir -- "$stage"' EXIT
    for item in "${files[@]}"; do
        cp -- "portable/$item" "$stage/$item" || finish 1 'Не удалось скопировать файлы.'
    done
    chmod u+x "$stage/krug-desktop" || finish 1 'Не удалось разрешить запуск приложения.'
    manifest "$stage" "$release" "${files[@]}" > "$stage/$receipt" || finish 1 'Не удалось проверить копию.'
    [[ "$(<"$stage/$receipt")" == "$(manifest portable "$release" "${files[@]}")" ]] ||
        finish 1 'Контрольные суммы копии не совпадают.'
    inspect_copy "$target"
    [[ "$previous" == "$was" ]] || finish 1 'Содержимое папки изменилось. Запустите установщик заново.'
    [[ -z "$was" ]] || replace=-f
    for item in "${files[@]}" "$receipt"; do
        mv "$replace" -- "$stage/$item" "$target/$item" && [[ ! -e "$stage/$item" ]] ||
            finish 1 "Не удалось установить $item."
    done
    trap - EXIT
    rmdir -- "$stage"
    printf '\nУстановлено. Для запуска откройте %s/krug-desktop\n' "$target"
    confirm 'Запустить «Доскорд» сейчас?' || exit 0
    launch "$target/krug-desktop"
}

printf '\n  Доскорд    /    Arch Linux  ·  x86_64  ·  %s\n\n' "$release"
[[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] ||
    finish 1 'Эта сборка предназначена для Arch Linux на x86_64.'
(( EUID != 0 )) || finish 1 'Откройте установщик от обычного пользователя без sudo.'
command -v pacman >/dev/null || finish 1 'Для этой сборки нужна система с pacman.'
printf 'Проверяю контрольные суммы файлов…\n'
sha256sum -c SHA256SUMS || finish 1 'Проверка не прошла. Скачайте заново и распакуйте весь архив.'

installed=''
if info=$(pacman -Q krug-desktop 2>/dev/null); then
    installed=${info#krug-desktop }
    printf '\nУстановленная системная версия  %s  ·  /usr/bin/krug-desktop\n' "$installed"
fi
printf '\n  1   %s «Доскорд» для всех пользователей через pacman (/usr/bin)\n' "$(action "$installed")"
printf '  2   Запустить без установки и без прав администратора\n'
printf '  3   Установить или обновить в своей папке без прав администратора\n'
printf '  0   Выйти\n\n'
read -r -p 'Выберите действие [0]: ' choice || exit 0
case "$choice" in
    1)
        if command -v sudo >/dev/null; then
            elevate=sudo
        elif command -v doas >/dev/null; then
            elevate=doas
        else
            finish 1 "Нет sudo или doas. Администратор может выполнить в этой папке pacman -U ./$package"
        fi
        printf '\nБудет выполнена команда\n  %s pacman -U ./%s\n\n' "$elevate" "$package"
        printf 'pacman покажет изменения и при необходимости загрузит зависимости.\n'
        printf 'Местный пакет не подписан. Продолжайте только если доверяете источнику.\n'
        confirm "$(action "$installed") «Доскорд» ($release) через pacman?" || exit 0
        "$elevate" pacman -U "./$package" ||
            finish 1 'Установка отменена или завершилась с ошибкой. Сообщение pacman оставлено выше.'
        finish 0 'Готово. Запустите «Доскорд» из меню приложений.'
        ;;
    2) launch "./$client" ;;
    3) install_portable ;;
    *) exit 0 ;;
esac
