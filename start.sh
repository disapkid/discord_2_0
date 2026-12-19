#!/bin/sh
# Usage: ./start.sh [domain [https-port]]. Configuration survives restarts.
set -eu
cd "$(dirname "$0")"
umask 077

fail() { printf '%s\n' "$1" >&2; exit 1; }
setting() {
    if [ -f .env ]; then
        sed -n "s/^$1=//p" .env | head -n 1
    fi
}
[ "$#" -le 2 ] || fail 'Использование: ./start.sh [домен [порт]]'
previous=$(setting KRUG_DOMAIN)
domain=${1:-$previous}
if [ -z "$domain" ]; then
    printf 'Домен для комнаты, например chat.example.org → '
    read -r domain
fi
domain=$(printf '%s' "$domain" | tr '[:upper:]' '[:lower:]' | sed 's@^https://@@;s@/$@@')
port=${2:-}
case "$domain" in
    *:*)
        [ "$#" -lt 2 ] || fail 'Укажите порт только один раз.'
        port=${domain##*:}
        domain=${domain%:*}
        [ -n "$port" ] || fail 'После двоеточия нужен номер порта.'
        ;;
esac
case "$domain" in *[!a-z0-9.-]*) fail 'Укажите домен без пути.' ;; esac
if ! printf '%s\n' "$domain" | grep -Eq '^([a-z0-9]([a-z0-9-]*[a-z0-9])?\.)+[a-z]{2,63}$'; then
    fail 'Укажите домен без пути, например chat.example.org.'
fi
if [ -f .env ] && [ "$domain" != "$previous" ]; then
    fail 'Проверьте KRUG_DOMAIN в .env. Для смены домена исправьте эту строку вручную.'
fi
saved_port=$(setting KRUG_HTTPS_PORT)
port=${port:-${saved_port:-8443}}
case "$port" in 7881) fail 'TCP 7881 занят резервным соединением WebRTC.' ;; esac
case "$port" in 0*|*[!0-9]*|??????*) fail 'HTTPS-порт должен быть числом от 1024 до 65535.' ;; esac
[ "$port" -ge 1024 ] && [ "$port" -le 65535 ] || fail 'Разрешены HTTPS-порты от 1024 до 65535.'

saved_mode=$(setting KRUG_TLS_MODE)
mode=${saved_mode:-auto}
if [ -z "$saved_mode" ] && [ -d tls ]; then
    mode=cert
fi
case "$mode" in
    cert)
        for file in tls/fullchain.pem tls/privkey.pem; do
            [ -s "$file" ] && [ -r "$file" ] || fail "Для режима cert нужен доступный файл $file."
        done
        ports="$port"
        ;;
    auto) ports="$port и 80" ;;
    *) fail 'В .env укажите KRUG_TLS_MODE=auto или KRUG_TLS_MODE=cert.' ;;
esac

if docker compose version >/dev/null 2>&1; then
    set -- docker compose
elif command -v docker-compose >/dev/null 2>&1; then
    set -- docker-compose
else
    fail 'Нужен Docker с Compose.'
fi
docker info >/dev/null 2>&1 || fail 'Docker недоступен. Проверьте запуск службы и права текущего пользователя.'
command -v curl >/dev/null 2>&1 || fail 'Для проверки HTTPS нужен curl.'

export KRUG_DOMAIN="$domain" KRUG_HTTPS_PORT="$port" KRUG_TLS_MODE="$mode"
if [ ! -f .env ]; then
    printf 'KRUG_DOMAIN=%s\nKRUG_NAME="Доскорд"\n' "$domain" > .env
fi
secret=$(setting KRUG_LIVEKIT_SECRET)
if [ "$saved_port" != "$port" ] || [ "$saved_mode" != "$mode" ] || [ -z "$secret" ]; then
    # Upgrade legacy settings without evaluating .env as shell code.
    tmp=$(mktemp ./.env.XXXXXX)
    trap 'rm -f "$tmp"' EXIT
    awk '!/^(KRUG_HTTPS_PORT|KRUG_TLS_MODE)=/ && !/^KRUG_LIVEKIT_SECRET=$/' .env > "$tmp"
    printf 'KRUG_HTTPS_PORT=%s\nKRUG_TLS_MODE=%s\n' "$port" "$mode" >> "$tmp"
    if [ -z "$secret" ]; then
        # Read the OS random device. Never print the secret or pass it as an argument.
        secret=$(/usr/bin/od -An -N32 -tx1 /dev/urandom | tr -d ' \n')
        [ "${#secret}" = 64 ] || fail 'Не удалось создать ключ LiveKit.'
        printf 'KRUG_LIVEKIT_SECRET=%s\n' "$secret" >> "$tmp"
    fi
    mv "$tmp" .env
    trap - EXIT
fi
origin="https://$domain:$port"
echo "Доскорд · $origin · TLS $mode · входящие порты TCP $ports, TCP 7881 и UDP 7882"
"$@" config --quiet
[ -d download ] || mkdir -m 755 download
if ! "$@" up -d --build; then
    echo "Проверьте свободные порты TCP $ports и сообщения Docker выше." >&2
    if [ "$mode" = auto ]; then
        echo 'Если 80 занят, см. раздел «Если порт 80 тоже занят» в README.md.' >&2
    fi
    exit 1
fi
echo "Жду сертификат и ответ $origin/health"
i=0
while :; do
    if curl --max-time 4 -fsS -D - -o /dev/null "$origin/health" 2>/dev/null |
        grep -Eiq '^x-krug: *1[[:space:]]*$'; then
        # Inspect the effective Compose setting, including environment overrides.
        registration=$("$@" exec -T krug printenv KRUG_REGISTRATION)
        if [ "$registration" = closed ]; then
            echo "Сервер доступен по адресу $origin. Регистрация закрыта."
            echo 'Если аккаунтов ещё нет, зарегистрируйте владельца. Команда ниже покажет код для первого входа.'
            echo "$* exec -T krug cat /data/krug.sqlite.invite"
            exit 0
        fi
        [ "$registration" = open ] || fail 'Не удалось определить режим регистрации.'
        code=$("$@" exec -T krug cat /data/krug.sqlite.invite)
        test -n "$code"
        echo 'Сервер доступен. Первый аккаунт получает права владельца.'
        echo 'Вставьте ссылку в поле адреса в приложении «Доскорд». Сохраните её в секрете.'
        printf '%s/#invite=%s\n' "$origin" "$code"
        exit 0
    fi
    i=$((i+1))
    if [ "$i" -ge 30 ]; then
        echo "HTTPS пока недоступен. Проверьте DNS, сертификат, доступность TCP $ports и логи ниже." >&2
        "$@" logs --tail=15 krug https
        exit 1
    fi
    sleep 3
done
