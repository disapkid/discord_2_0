#!/usr/bin/env bash
# Launch only as the current user. Elevation applies to pacman alone.
set -u
cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")" || exit 1
package='krug-desktop-1.1.1-1-x86_64.pkg.tar.zst'
client='portable/krug-desktop'

finish() {
    printf '\n%s\n' "$2"
    read -r -p 'Нажмите Enter, чтобы закрыть окно. ' _ || true
    exit "$1"
}

printf '\n  КРУГ    /    Arch Linux  ·  x86_64\n\n'
[[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] ||
    finish 1 'Эта сборка предназначена для Arch Linux на x86_64.'
(( EUID != 0 )) || finish 1 'Откройте установщик от обычного пользователя без sudo.'
command -v pacman >/dev/null || finish 1 'Для этой сборки нужна система с pacman.'
printf 'Проверяю контрольные суммы файлов…\n'
sha256sum -c SHA256SUMS || finish 1 'Проверка не прошла. Скачайте заново и распакуйте весь архив.'

printf '\n  1   Установить «Круг» для всех пользователей через pacman\n'
printf '  2   Запустить без установки и без прав администратора\n'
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
        read -r -p 'Перейти к установке? [д/Н] ' answer || exit 0
        case "$answer" in
            д|Д|да|Да|ДА|y|Y|yes|YES) ;;
            *) exit 0 ;;
        esac
        "$elevate" pacman -U "./$package" ||
            finish 1 'Установка отменена или завершилась с ошибкой. Сообщение pacman оставлено выше.'
        finish 0 'Готово. Запустите «Круг» (Krug) из меню приложений.'
        ;;
    2)
        [[ -x "$client" ]] || finish 1 'У файла portable/krug-desktop нет права запуска. Проверьте свойства файла и папки.'
        printf '\nЗапускаю переносимую версию. Закройте приложение, чтобы вернуться в терминал.\n'
        "./$client" && exit 0
        printf '\nКлиент завершился с ошибкой. Проверьте вывод выше.\n'
        printf 'Недостающие зависимости по данным pacman (если есть)\n'
        pacman -T 'qt6-base>=6.12' qt6-svg qt6-websockets qt6-multimedia qt6-multimedia-ffmpeg qt6-wayland libvpx libyuv libpulse rnnoise pipewire xdg-desktop-portal || true
        finish 1 "Для установки с зависимостями выберите пункт 1 или выполните sudo pacman -U ./$package"
        ;;
    *) exit 0 ;;
esac
