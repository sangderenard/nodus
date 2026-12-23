#!/usr/bin/env bash
# A Nodus instance that runs compiled laws for another one, as a systemd unit of its own beside whatever else the
# machine does: it yields the processor to everything else, and it is gone after a reboot unless started again.
#   sudo worker_host.sh start <frontend_shell> <folder> <user> <broker host> <broker port> <prefix> <key file> <offered cable> <laws.json>
#   sudo worker_host.sh stop | status
# The hub link meets the other instance at its UDP broker. The work cable has no key here: it is asked for over the hub.
set -euo pipefail
unit=nodus-worker
case "${1:-}" in
  start)
    [ $# -eq 10 ] || { sed -n '2,7p' "$0"; exit 2; }
    shell=$2 folder=$3 user=$4 broker=$5 port=$6 prefix=$7 key=$8 cable=$9 laws=${10}
    systemd-run --quiet --collect --unit="$unit" --uid="$user" --working-directory="$folder" \
      -p Nice=19 -p CPUWeight=10 -p MemoryMax=2G -p Restart=on-failure -p RestartSec=5 \
      "$shell" --canvas "$folder/worker.canvas" --new-canvas --offscreen --rate 200 \
      --keep-link "home:udp-dialer:$broker:$port:$prefix:$key" --hub-cable "home:jobs:$cable" --offer-worker "jobs:$laws"
    sleep 2; systemctl --no-pager --lines=5 status "$unit" ;;
  stop) systemctl stop "$unit" ;;
  status) systemctl --no-pager --lines=20 status "$unit" ;;
  *) sed -n '2,7p' "$0"; exit 2 ;;
esac
