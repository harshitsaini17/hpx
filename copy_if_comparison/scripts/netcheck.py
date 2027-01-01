#!/usr/bin/env python3
# Copyright (c) 2027 Harshit Saini
# SPDX-License-Identifier: BSL-1.0
#
"""Measure the simulated network itself, without HPX (started by netsim.sh).

Locality 1 connects to locality 0: round trips of one byte, then one large
transfer. Prints the median round trip time and the throughput.
"""
import socket
import statistics
import sys
import time

SIZE = 200_000_000
ROUNDS = 200
PORT = 7911


def receive(conn: socket.socket, count: int) -> None:
    while count > 0:
        data = conn.recv(min(count, 1 << 20))
        if not data:
            raise ConnectionError("connection closed early")
        count -= len(data)


def main() -> None:
    node = next(a.split("=")[1] for a in sys.argv if a.startswith("--hpx:node="))
    if node == "0":
        with socket.create_server(("10.9.0.1", PORT)) as server:
            conn, _ = server.accept()
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            for _ in range(ROUNDS):
                receive(conn, 1)
                conn.sendall(b"x")
            receive(conn, SIZE)
            conn.sendall(b"x")
    elif node == "1":
        for _ in range(50):
            try:
                conn = socket.create_connection(("10.9.0.1", PORT))
                break
            except ConnectionRefusedError:
                time.sleep(0.05)
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        trips = []
        for _ in range(ROUNDS):
            start = time.perf_counter()
            conn.sendall(b"x")
            receive(conn, 1)
            trips.append(time.perf_counter() - start)
        start = time.perf_counter()
        conn.sendall(bytes(SIZE))
        receive(conn, 1)
        seconds = time.perf_counter() - start
        print(f"NET,{statistics.median(trips) * 1e6:.1f},{SIZE * 8 / seconds / 1e9:.3f}")


main()
