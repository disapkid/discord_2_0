#!/bin/sh
# Linux, Docker Compose. Re-running preserves the invitation, database and files.
set -eu
cd "$(dirname "$0")"
umask 077
domain=${1:-}
if [ -z "$domain" ] && [ -f .env ]; then
    domain=$(sed -n 's/^KRUG_DOMAIN=//p' .env | head -n 1)
fi
if [ -z "$domain" ]; then
    printf 'Домен для комнаты, например chat.example.org → '
    read -r domain
fi
domain=$(printf '%s' "$domain" | tr '[:upper:]' '[:lower:]' | sed 's@^https://@@;s@/$@@')
if ! printf '%s\n' "$domain" | grep -Eq '^([a-z0-9]([a-z0-9-]*[a-z0-9])?\.)+[a-z]{2,63}$'; then
    echo 'Укажите домен без пути и номера порта.' >&2
    exit 1
fi
if [ -f .env ] && ! grep -Fxq "KRUG_DOMAIN=$domain" .env; then
    echo 'В .env уже указан другой домен. Для смены адреса исправьте KRUG_DOMAIN в .env.' >&2
    exit 1
fi
if docker compose version >/dev/null 2>&1; then
    set -- docker compose
elif command -v docker-compose >/dev/null 2>&1; then
    set -- docker-compose
else
    echo 'Нужен Docker с Compose.' >&2
    exit 1
fi
if ! docker info >/dev/null 2>&1; then
    echo 'Docker недоступен. Проверьте запуск службы и права текущего пользователя.' >&2
    exit 1
fi
if ! command -v curl >/dev/null 2>&1; then
    echo 'Для проверки HTTPS нужен curl.' >&2
    exit 1
fi
export KRUG_DOMAIN="$domain"
if [ ! -f .env ]; then
    printf 'KRUG_DOMAIN=%s\nKRUG_NAME="Свой круг"\n' "$domain" > .env
fi
"$@" config --quiet
"$@" up -d --build
echo "Жду сертификат и ответ https://$domain/health"
i=0
while :; do
    if curl --max-time 4 -fsS -D - -o /dev/null "https://$domain/health" 2>/dev/null |
        grep -Eiq '^x-krug: *1[[:space:]]*$'; then
        code=$("$@" exec -T krug cat /data/krug.sqlite.invite)
        test -n "$code"
        echo 'Сервер доступен. Первый аккаунт получает права владельца.'
        echo 'Вставьте ссылку в поле адреса в приложении «Круг». Сохраните её в секрете.'
        printf 'https://%s/#invite=%s\n' "$domain" "$code"
        exit 0
    fi
    i=$((i+1))
    if [ "$i" -ge 30 ]; then
        echo 'HTTPS пока недоступен. Проверьте DNS, доступность TCP 443 и логи ниже.' >&2
        "$@" logs --tail=15 krug https
        exit 1
    fi
    sleep 3
done
