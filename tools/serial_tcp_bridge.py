"""A board's serial port on a local TCP socket - so the phone app's Kotlin flasher / board scan (tools/mobile_app/esp32)
can run on the PC against a real board in a JVM unit test (RealScanTest, REAL_SCAN_BRIDGE=127.0.0.1:<port>).

    python tools/serial_tcp_bridge.py COM9 [port=5599]

Frames both ways: 1 byte type + 4 bytes length (little endian) + payload.
  to the board:   W <bytes>  write · L <dtr><rts>  set the lines (1 = asserted, like pyserial)
  from the board: D <bytes>  what arrived · G  the port went away (the board re-enumerates on reset) · B  it is back
DTR / RTS: RTS first, then DTR again - Windows' usbser.sys sends SET_CONTROL_LINE_STATE only when DTR is written
(the same work-around as esptool and the Windows Flasher, T197). The port is (re)opened with both lines off, so a
reopen never resets the board. One client at a time; the bridge ends when it disconnects.
"""
import socket
import struct
import sys
import threading
import time

import serial

PORT_NAME = sys.argv[1]
TCP_PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 5599

state = {"ser": None, "dtr": False, "rts": False, "run": True}
lock = threading.Lock()


def open_port():
    s = serial.Serial()
    s.port, s.baudrate, s.timeout, s.write_timeout = PORT_NAME, 115200, 0.01, 3
    s.dtr, s.rts = False, False
    s.open()
    return s


def send(conn, kind, payload=b""):
    with lock:
        conn.sendall(kind + struct.pack("<I", len(payload)) + payload)


def reader(conn):
    while state["run"]:
        s = state["ser"]
        if s is None:
            try:
                state["ser"] = open_port()
                send(conn, b"B")
            except Exception:
                time.sleep(0.1)
            continue
        try:
            # the first byte (up to the 10 ms timeout), then what is waiting: a reply goes on at once, not after
            # 4096 bytes or the timeout - one command at a time (a phone's way, T240) needs the short round trip
            data = s.read(1)
            if data and s.in_waiting:
                data += s.read(s.in_waiting)
        except Exception:
            try:
                s.close()
            except Exception:
                pass
            state["ser"] = None
            send(conn, b"G")
            continue
        if data:
            send(conn, b"D", data)


def recv_exact(conn, n):
    b = b""
    while len(b) < n:
        c = conn.recv(n - len(b))
        if not c:
            raise ConnectionError("client left")
        b += c
    return b


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", TCP_PORT))
    srv.listen(1)
    print(f"bridge {PORT_NAME} on 127.0.0.1:{TCP_PORT}", flush=True)
    conn, _ = srv.accept()
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    state["ser"] = open_port()
    t = threading.Thread(target=reader, args=(conn,), daemon=True)
    t.start()
    try:
        while True:
            kind = recv_exact(conn, 1)
            n = struct.unpack("<I", recv_exact(conn, 4))[0]
            payload = recv_exact(conn, n) if n else b""
            s = state["ser"]
            try:
                if kind == b"W" and s is not None:
                    s.write(payload)
                elif kind == b"L":
                    state["dtr"], state["rts"] = bool(payload[0]), bool(payload[1])
                    if s is not None:
                        s.rts = state["rts"]
                        s.dtr = state["dtr"]
            except Exception as e:  # the port went away mid-write: the reader reports it
                print("write:", e, flush=True)
    except ConnectionError:
        pass
    finally:
        state["run"] = False
        time.sleep(0.05)
        if state["ser"] is not None:
            state["ser"].close()
        print("bridge done", flush=True)


if __name__ == "__main__":
    main()
