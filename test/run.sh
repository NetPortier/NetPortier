#!/bin/sh
# Essais du cœur du firmware sur un Mac ou sous Linux (clang et libssl-dev),
# sans carte ni box (environ 20 s).
# SAN=thread ./test/run.sh : cherche les accès concurrents à la mémoire.
set -e
cd "$(dirname "$0")/.."
SAN=${SAN:-address,undefined}
AJ=${ARDUINOJSON:-$(ls -d .pio/libdeps/*/ArduinoJson/src 2>/dev/null | head -1)}
[ -n "$AJ" ] || { echo "ArduinoJson absent : lancer « pio run » d'abord, ou ARDUINOJSON=/chemin/src" >&2; exit 1; }
SRC=${SRC:-src}
LIBS=; [ "$(uname)" = Darwin ] || LIBS="-lcrypto -pthread"
B=test/build/$SAN; mkdir -p "$B"
python3 gen_assets.py
pids=
for f in "$SRC"/core/*.cpp test/host_main.cpp; do
  clang++ -std=c++17 -g -O1 -Wall -Wextra -fsanitize="$SAN" -I"$AJ" -c "$f" -o "$B/$(basename "$f" .cpp).o" & pids="$pids $!"
done
for p in $pids; do wait "$p"; done
clang++ -fsanitize="$SAN" "$B"/*.o $LIBS -o "$B/netportier_host"
NETPORTIER_HOST="$PWD/$B/netportier_host" python3 test/test_netportier.py "$@"
