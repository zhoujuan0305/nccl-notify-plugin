#!/usr/bin/env python3
import argparse
import datetime as dt
import errno
import os
import socket
import stat
import struct
from typing import Tuple


MSG_STRUCT = struct.Struct("<QQ")
DEFAULT_AGENT_SOCK = "/tmp/nccl-agent.sock"
DEFAULT_SERVER_HOST = "127.0.0.1"
DEFAULT_SERVER_PORT = 19090


def format_timestamp_us(timestamp_us: int) -> str:
    try:
        ts = dt.datetime.fromtimestamp(timestamp_us / 1_000_000, tz=dt.timezone.utc)
        return ts.isoformat()
    except (OverflowError, OSError, ValueError):
        return "invalid"


def unlink_stale_socket(path: str) -> None:
    try:
        mode = os.stat(path).st_mode
    except FileNotFoundError:
        return

    if not stat.S_ISSOCK(mode):
        raise RuntimeError(f"{path} exists and is not a socket")

    probe = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    try:
        probe.connect(path)
        raise RuntimeError(f"{path} is already in use")
    except OSError as exc:
        if exc.errno not in (errno.ECONNREFUSED, errno.ENOENT):
            raise RuntimeError(f"failed to probe {path}: {exc}") from exc
    finally:
        probe.close()

    os.unlink(path)


def parse_payload(data: bytes) -> Tuple[int, int]:
    if len(data) != MSG_STRUCT.size:
        raise ValueError(f"unexpected payload size {len(data)}")
    return MSG_STRUCT.unpack(data)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Forward local NCCL collective notify datagrams to a UDP server."
    )
    parser.add_argument(
        "--sock",
        default=os.environ.get("NCCL_NOTIFY_AGENT_SOCK", DEFAULT_AGENT_SOCK),
        help=f"AF_UNIX datagram socket path, default: {DEFAULT_AGENT_SOCK}",
    )
    parser.add_argument(
        "--server-host",
        default=os.environ.get("NCCL_NOTIFY_SERVER_HOST", DEFAULT_SERVER_HOST),
        help=f"UDP server host, default: {DEFAULT_SERVER_HOST}",
    )
    parser.add_argument(
        "--server-port",
        type=int,
        default=int(os.environ.get("NCCL_NOTIFY_SERVER_PORT", DEFAULT_SERVER_PORT)),
        help=f"UDP server port, default: {DEFAULT_SERVER_PORT}",
    )
    parser.add_argument(
        "--keep-stale-sock",
        action="store_true",
        help="do not unlink a stale socket file before bind",
    )
    args = parser.parse_args()

    if not args.keep_stale_sock:
        unlink_stale_socket(args.sock)

    local = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    local.bind(args.sock)

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    server = (args.server_host, args.server_port)

    print(f"listening on unix://{args.sock}")
    print(f"forwarding to udp://{args.server_host}:{args.server_port}")
    print("payload format: struct NcclCollectiveNotify { uint64_t timestamp_us; uint64_t collective_id; }")

    try:
        while True:
            data = local.recv(4096)
            if len(data) != MSG_STRUCT.size:
                print("-" * 72)
                print(f"drop: unexpected payload_len={len(data)} payload_hex={data.hex()}")
                continue

            udp.sendto(data, server)
            timestamp_us, collective_id = parse_payload(data)
            print("-" * 72)
            print(f"forwarded_len: {len(data)}")
            print(f"payload_hex: {data.hex()}")
            print(f"timestamp_us: {timestamp_us}")
            print(f"timestamp_iso_utc: {format_timestamp_us(timestamp_us)}")
            print(f"collective_id: {collective_id}")
    finally:
        local.close()
        udp.close()
        try:
            os.unlink(args.sock)
        except FileNotFoundError:
            pass


if __name__ == "__main__":
    main()
