#!/bin/sh
# Standalone local demo on Apple Silicon. Only loopback is bound.
set -eu
cd "$(dirname "$0")"
umask 077
mkdir -p local-data
if [ ! -s local-data/krug.sqlite.invite ]; then
    /usr/bin/openssl rand -hex 12 >local-data/krug.sqlite.invite
fi
unset KRUG_ORIGIN KRUG_INVITE
export KRUG_PORT=8787 KRUG_BIND=127.0.0.1 KRUG_DB="$PWD/local-data/krug.sqlite"
./krug-server &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
trap 'exit 0' INT TERM HUP
i=0
until /usr/bin/curl --noproxy '*' -sf --max-time 1 http://127.0.0.1:8787/health >/dev/null; do
    kill -0 "$pid"
    i=$((i+1))
    if [ "$i" -ge 20 ]; then echo 'Не удалось запустить локальный сервер.' >&2; exit 1; fi
    sleep 0.25
done
kill -0 "$pid"
echo 'При первом входе вставьте эту ссылку в поле адреса в приложении «Доскорд».'
printf 'http://127.0.0.1:8787/#invite=%s\n' "$(cat local-data/krug.sqlite.invite)"
echo 'Этот адрес работает только на вашем Mac. Остановка сервера — Ctrl+C.'
if [ -d Krug.app ]; then /usr/bin/open Krug.app; fi
wait "$pid"
