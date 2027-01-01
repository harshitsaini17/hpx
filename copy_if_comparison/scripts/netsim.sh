#!/usr/bin/env bash
# Copyright (c) 2027 Harshit Saini
# SPDX-License-Identifier: BSL-1.0
#
# Run an HPX program on N localities over a simulated network (no root needed).
# usage: netsim.sh <N> <one-way delay|0> <rate|0> <program> [args...]
# Each locality gets its own network namespace and physical core; all are joined by a bridge.
# Prints the exit code and the bytes/packets each locality sent and received.
set -euo pipefail
if [ -z "${NETSIM_INNER:-}" ]; then
    avail=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)
    [ "$avail" -ge 5000 ] || { echo "STOP: only ${avail} MB available"; exit 3; }
    # a hard memory limit for all localities together, if systemd is available
    limit=()
    if command -v systemd-run > /dev/null; then
        limit=(systemd-run --user --scope --quiet
            -p "MemoryMax=${NETSIM_MEMORY:-4G}" -p MemorySwapMax=0)
    fi
    exec "${limit[@]}" unshare -Urnm --pid --fork --kill-child --mount-proc \
        env NETSIM_INNER=1 "$(command -v bash)" "$(readlink -f "$0")" "$@"
fi
n=$1; delay=$2; rate=$3; shift 3
mount -t tmpfs none /run; mkdir -p /run/netns
ip link add br0 type bridge; ip link set br0 up
for ((i = 0; i < n; i++)); do
    ip netns add "l$i"
    ip link add eth0 netns "l$i" type veth peer name "p$i"
    ip link set "p$i" master br0 up
    ip -n "l$i" addr add "10.9.0.$((i + 1))/24" dev eth0
    ip -n "l$i" link set lo up; ip -n "l$i" link set eth0 up
    # outgoing: delay + rate; incoming (switch side): rate only
    if [ "$delay" != 0 ] || [ "$rate" != 0 ]; then
        out=(limit 100000); [ "$delay" != 0 ] && out+=(delay "$delay")
        [ "$rate" != 0 ] && out+=(rate "$rate")
        tc -n "l$i" qdisc add dev eth0 root netem "${out[@]}"
    fi
    [ "$rate" = 0 ] || tc qdisc add dev "p$i" root netem limit 100000 rate "$rate"
done
stat() { ip netns exec "l$1" cat /proc/net/dev | awk '/eth0:/{sub(/.*:/,""); print $1,$2,$9,$10}'; }
if [ "$n" -gt 1 ]; then
    ip netns exec l0 ping -c 5 -i 0.2 -q 10.9.0.2 | tail -1
fi
declare -a before pids
mapfile -t cores < <(lscpu -p=CPU,CORE | grep -v '#' | sort -t, -k2n -k1n | awk -F, '{a[$2]=a[$2] (a[$2]?",":"") $1} END{for(i=0;i in a;i++)print a[i]}')
for ((i = 0; i < n; i++)); do before[i]=$(stat "$i"); done
for ((i = 0; i < n; i++)); do
    # NETSIM_CORES > 1: that many cores for each locality, one CPU of each
    mask=${cores[i % ${#cores[@]}]}
    if [ "${NETSIM_CORES:-1}" -gt 1 ]; then
        mask=
        for ((c = i * NETSIM_CORES; c < (i + 1) * NETSIM_CORES; c++)); do
            mask+=${mask:+,}${cores[c]%%,*}
        done
    fi
    ip netns exec "l$i" taskset -c "$mask" \
        timeout "${NETSIM_TIMEOUT:-120}" "$@" --hpx:localities="$n" --hpx:node="$i" \
        --hpx:hpx="10.9.0.$((i + 1)):7910" --hpx:ini=hpx.agas.address=10.9.0.1 --hpx:ini=hpx.agas.port=7910 \
        --hpx:threads="${NETSIM_THREADS:-1}" --hpx:use-process-mask \
        > >(sed -u "s/^/[$i] /") 2>&1 &
    pids[i]=$!
done
# after the first failure stop the others, they would only wait for it
rc=0
for ((k = 0; k < n; k++)); do
    r=0; wait -n -p done_pid "${pids[@]}" || r=$?
    for i in "${!pids[@]}"; do
        [ "${pids[i]}" = "$done_pid" ] || continue
        unset "pids[$i]"
        if [ $r != 0 ] && [ $rc = 0 ]; then
            rc=$r; echo "locality $i: exit $r"
            [ ${#pids[@]} = 0 ] || kill "${pids[@]}" 2>/dev/null || true
        fi
    done
done
for ((i = 0; i < n; i++)); do
    echo "$i ${before[i]} $(stat "$i")"
done | awk '{printf "net locality %d: received %d B / %d pkts, sent %d B / %d pkts\n",$1,$6-$2,$7-$3,$8-$4,$9-$5}'
echo "exit $rc"; exit $rc
