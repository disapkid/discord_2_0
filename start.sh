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

saved_udp=$(setting KRUG_UDP_PORTS)
udp_ports=${KRUG_UDP_PORTS:-${saved_udp:-8788-8795}}
udp_ports=$(printf '%s' "$udp_ports" | sed 's/^[[:blank:]]*//;s/[[:blank:]]*$//')
[ -n "$udp_ports" ] || fail 'В KRUG_UDP_PORTS укажите до 16 UDP-портов от 1024 до 65535 (например 8788-8795 или 8788,8790) либо off.'
udp_yaml=""
case "$udp_ports" in
    0|off|OFF|none|NONE)
        compose_files=compose.yaml
        udp_label="выкл"
        ;;
    *)
        udp_yaml=$(awk -v spec="$udp_ports" 'BEGIN {
            gsub(/^[ \t]+|[ \t]+$/, "", spec)
            if (spec == "" || substr(spec, 1, 1) == "," || substr(spec, length(spec), 1) == ",")
                exit 1
            n = split(spec, items, ",")
            count = 0
            for (i = 1; i <= n; i++) {
                item = items[i]
                gsub(/^[ \t]+|[ \t]+$/, "", item)
                if (item == "")
                    exit 1
                m = split(item, bounds, "-")
                if (m < 1 || m > 2)
                    exit 1
                gsub(/^[ \t]+|[ \t]+$/, "", bounds[1])
                if (bounds[1] !~ /^[1-9][0-9][0-9][0-9][0-9]?$/)
                    exit 1
                first = bounds[1] + 0
                if (m == 2) {
                    gsub(/^[ \t]+|[ \t]+$/, "", bounds[2])
                    if (bounds[2] !~ /^[1-9][0-9][0-9][0-9][0-9]?$/)
                        exit 1
                    last = bounds[2] + 0
                } else {
                    last = first
                }
                if (first < 1024 || last > 65535 || last < first || (last - first + 1) > 16)
                    exit 1
                for (p = first; p <= last; p++) {
                    if (!(p in seen)) {
                        seen[p] = 1
                        if (++count > 16)
                            exit 1
                        ports[count] = p
                    }
                }
            }
            if (count < 1)
                exit 1
            for (i = 2; i <= count; i++) {
                v = ports[i]
                j = i - 1
                while (j >= 1 && ports[j] > v) {
                    ports[j + 1] = ports[j]
                    j--
                }
                ports[j + 1] = v
            }
            print "services:"
            print "  krug:"
            print "    ports:"
            start = ports[1]
            prev = ports[1]
            for (i = 2; i <= count; i++) {
                if (ports[i] == prev + 1) {
                    prev = ports[i]
                } else {
                    if (start == prev)
                        printf "      - \"%d:%d/udp\"\n", start, start
                    else
                        printf "      - \"%d-%d:%d-%d/udp\"\n", start, prev, start, prev
                    start = prev = ports[i]
                }
            }
            if (start == prev)
                printf "      - \"%d:%d/udp\"\n", start, start
            else
                printf "      - \"%d-%d:%d-%d/udp\"\n", start, prev, start, prev
        }') || fail 'В KRUG_UDP_PORTS укажите до 16 UDP-портов от 1024 до 65535 (например 8788-8795 или 8788,8790) либо off.'
        udp_ports=$(printf '%s' "$udp_ports" | tr -d ' \t')
        compose_files=compose.yaml:compose.udp.yaml
        udp_label="$udp_ports"
        ;;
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

saved_compose=$(setting COMPOSE_FILE)
export KRUG_DOMAIN="$domain" KRUG_HTTPS_PORT="$port" KRUG_TLS_MODE="$mode" KRUG_UDP_PORTS="$udp_ports" COMPOSE_FILE="$compose_files"
if [ -n "$udp_yaml" ]; then
    tmp_udp=$(mktemp ./compose.udp.XXXXXX)
    trap 'rm -f "$tmp_udp"' EXIT
    printf '%s\n' "$udp_yaml" > "$tmp_udp"
    mv "$tmp_udp" compose.udp.yaml
    trap - EXIT
else
    rm -f compose.udp.yaml
fi
if [ ! -f .env ]; then
    printf 'KRUG_DOMAIN=%s\nKRUG_NAME="Доскорд"\n' "$domain" > .env
fi
if [ "$saved_port" != "$port" ] || [ "$saved_mode" != "$mode" ] ||
   [ "$saved_udp" != "$udp_ports" ] || [ "$saved_compose" != "$compose_files" ]; then
    # Upgrade legacy settings without evaluating .env as shell code.
    tmp=$(mktemp ./.env.XXXXXX)
    trap 'rm -f "$tmp"' EXIT
    awk '!/^(KRUG_HTTPS_PORT|KRUG_TLS_MODE|KRUG_UDP_PORTS|COMPOSE_FILE)=/' .env > "$tmp"
    printf 'KRUG_HTTPS_PORT=%s\nKRUG_TLS_MODE=%s\nKRUG_UDP_PORTS=%s\nCOMPOSE_FILE=%s\n' \
        "$port" "$mode" "$udp_ports" "$compose_files" >> "$tmp"
    mv "$tmp" .env
    trap - EXIT
fi
origin="https://$domain:$port"
echo "Доскорд · $origin · TLS $mode · входящие порты TCP $ports · UDP $udp_label"
"$@" config --quiet
if [ "${KRUG_CONFIG_ONLY:-0}" = 1 ]; then
    exit 0
fi
[ -d download ] || mkdir -m 755 download
if ! "$@" up -d --build; then
    if [ -n "$udp_yaml" ]; then
        echo "Проверьте свободные порты TCP $ports, UDP $udp_label и сообщения Docker выше." >&2
    else
        echo "Проверьте свободные порты TCP $ports и сообщения Docker выше." >&2
    fi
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
