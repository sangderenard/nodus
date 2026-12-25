#!/usr/bin/env bash
# A Nodus instance that runs compiled laws for another one, as a systemd unit of its own beside whatever else the
# machine does: it yields the processor to everything else, and it is gone after a reboot unless started again.
#   sudo worker_host.sh start <frontend_shell> <folder> <user> <broker host> <broker port> <prefix> <key file> <offered cable> <laws.json> [<offered cable for rows>]
#   sudo worker_host.sh stop | status
# SHARE_GRAPH=1 in front of start also lets the other instance look at this one's graph (read only); it is off otherwise.
# WORKER_MEMORY=12G in front of start gives it that much memory at most (2G unless said): a whole canvas laid here needs more.
# The hub link meets the other instance at its UDP broker. The work cable has no key here: it is asked for over the hub.
set -euo pipefail
unit=${WORKER_UNIT:-nodus-worker}   # another name runs a second worker beside the first
case "${1:-}" in
  start)
    [ $# -eq 10 ] || [ $# -eq 11 ] || { sed -n '2,8p' "$0"; exit 2; }
    shell=$2 folder=$3 user=$4 broker=$5 port=$6 prefix=$7 key=$8 cable=$9 laws=${10}
    rows=()   # the other instance may also send rows, as source: compiled and run here (row_worker.cpp)
    [ $# -eq 11 ] && rows=(--hub-cable "home:rows:${11}" --offer-rows "rows:$folder/rows")
    share=(); [ "${SHARE_GRAPH:-0}" = 1 ] && share=(--share-graph home)
    systemd-run --quiet --collect --unit="$unit" --uid="$user" --working-directory="$folder" \
      -p Nice=19 -p CPUWeight=10 -p MemoryMax="${WORKER_MEMORY:-2G}" -p Restart=on-failure -p RestartSec=5 \
      "$shell" --canvas "$folder/worker.canvas" --new-canvas --offscreen --rate 200 \
      --keep-link "home:udp-dialer:$broker:$port:$prefix:$key" --hub-cable "home:jobs:$cable" --offer-worker "jobs:$laws" "${rows[@]}" "${share[@]}"
    sleep 2; systemctl --no-pager --lines=5 status "$unit" ;;
  stop) systemctl stop "$unit" ;;
  status) systemctl --no-pager --lines=20 status "$unit" ;;
  *) sed -n '2,8p' "$0"; exit 2 ;;
esac
