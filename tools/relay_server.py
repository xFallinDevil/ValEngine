#!/usr/bin/env python3
"""
Tiny zero-dependency UDP rendezvous (NAT hole-punching) & fallback relay server
for ValEngine private rooms (Protocol v3).

Run on any VPS/host with a public UDP port:
    python3 tools/relay_server.py 27778

Then set in ValEngine's .env:
    VAL_RELAY=<your-server-ip-or-host>:27778
"""
import socket
import struct
import sys
import time

MAGIC = 0x5645
PROTO_VER = 3
PKT_RELAY_CTRL = 13
PKT_RELAY_DATA = 14

OP_HOST_REG = 1
OP_HOST_ACK = 2
OP_CLIENT_JOIN = 3
OP_PEER_INFO = 4
OP_NOT_FOUND = 5
OP_KEEPALIVE = 6

ROOM_TTL = 45.0


def pack_ctrl(op: int, code: str, ip_net: int, port_net: int, token: int) -> bytes:
    cb = code.encode("ascii")[:16]
    return struct.pack("<HBBBB", MAGIC, PROTO_VER, PKT_RELAY_CTRL, op, len(cb)) + cb + struct.pack("<IHI", ip_net, port_net, token)


def pack_data(code: str, token: int, payload: bytes) -> bytes:
    cb = code.encode("ascii")[:16]
    return struct.pack("<HBBB", MAGIC, PROTO_VER, PKT_RELAY_DATA, len(cb)) + cb + struct.pack("<IH", token, len(payload)) + payload


def addr_to_net(addr):
    ip_net = struct.unpack("<I", socket.inet_aton(addr[0]))[0]
    port_net = socket.htons(addr[1])
    return ip_net, port_net


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 27778
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", port))
    sock.settimeout(1.0)
    print(f"ValEngine UDP relay listening on 0.0.0.0:{port}", flush=True)

    rooms = {}
    next_token = 1

    while True:
        now = time.monotonic()
        for code in list(rooms.keys()):
            r = rooms[code]
            if now - r["seen"] > ROOM_TTL:
                del rooms[code]
                continue
            for tok in list(r["clients"].keys()):
                caddr, cseen = r["clients"][tok]
                if now - cseen > ROOM_TTL:
                    del r["clients"][tok]
                    r["addr_token"].pop(caddr, None)

        try:
            data, addr = sock.recvfrom(1500)
        except socket.timeout:
            continue
        except OSError:
            continue

        if len(data) < 5:
            continue
        magic, ver, ptype = struct.unpack_from("<HBB", data, 0)
        if magic != MAGIC or ver != PROTO_VER:
            continue

        if ptype == PKT_RELAY_CTRL and len(data) >= 6:
            op, clen = struct.unpack_from("<BB", data, 4)
            if len(data) < 6 + clen + 10:
                continue
            code = data[6:6 + clen].decode("ascii", errors="ignore").upper()
            if op == OP_HOST_REG:
                r = rooms.setdefault(code, {"host": addr, "seen": now, "clients": {}, "addr_token": {}})
                r["host"] = addr
                r["seen"] = now
                ip_n, port_n = addr_to_net(addr)
                sock.sendto(pack_ctrl(OP_HOST_ACK, code, ip_n, port_n, 0), addr)
            elif op == OP_KEEPALIVE:
                if code in rooms:
                    r = rooms[code]
                    if addr == r["host"]:
                        r["seen"] = now
                    elif addr in r["addr_token"]:
                        tok = r["addr_token"][addr]
                        r["clients"][tok] = (addr, now)
            elif op == OP_CLIENT_JOIN:
                if code not in rooms:
                    sock.sendto(pack_ctrl(OP_NOT_FOUND, code, 0, 0, 0), addr)
                    continue
                r = rooms[code]
                tok = r["addr_token"].get(addr)
                if tok is None:
                    tok = next_token
                    next_token = (next_token + 1) & 0xFFFFFFFF or 1
                    r["addr_token"][addr] = tok
                r["clients"][tok] = (addr, now)
                hip, hport = addr_to_net(r["host"])
                cip, cport = addr_to_net(addr)
                sock.sendto(pack_ctrl(OP_PEER_INFO, code, hip, hport, tok), addr)
                sock.sendto(pack_ctrl(OP_PEER_INFO, code, cip, cport, tok), r["host"])

        elif ptype == PKT_RELAY_DATA and len(data) >= 11:
            clen = data[4]
            if len(data) < 5 + clen + 6:
                continue
            code = data[5:5 + clen].decode("ascii", errors="ignore").upper()
            target_tok, plen = struct.unpack_from("<IH", data, 5 + clen)
            payload = data[5 + clen + 6:5 + clen + 6 + plen]
            r = rooms.get(code)
            if not r or not payload:
                continue
            if addr == r["host"]:
                r["seen"] = now
                if target_tok in r["clients"]:
                    caddr, _ = r["clients"][target_tok]
                    sock.sendto(pack_data(code, 0, payload), caddr)
            else:
                tok = r["addr_token"].get(addr)
                if tok is None:
                    tok = next_token
                    next_token = (next_token + 1) & 0xFFFFFFFF or 1
                    r["addr_token"][addr] = tok
                r["clients"][tok] = (addr, now)
                sock.sendto(pack_data(code, tok, payload), r["host"])


if __name__ == "__main__":
    main()
