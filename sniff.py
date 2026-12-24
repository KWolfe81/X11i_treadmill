"""Listen-only UART sniffer. Never writes to the port.

  python sniff.py scan COM5                        find baud rate / parity
  python sniff.py capture COM5 -b 9600 -l tablet   record; type a note + Enter to mark an event
  python sniff.py capture COM5=tablet COM8=board -b 9600     both directions at once
  python sniff.py capture tcp:treadmill.local      both wires from the ESP32's debug port

Captures are JSON lines in captures/: {"t","src","hex"} for data, {"t","mark"} for notes.
"""
import argparse, collections, ctypes, json, math, pathlib, socket, sys, threading, time
import serial
from serial import win32

BAUDS = [1200, 2400, 4800, 9600, 14400, 19200, 28800, 38400, 57600, 76800,
         100000, 115200, 230400, 250000, 460800, 500000, 921600, 1000000]
CE_PARITY, CE_FRAME, CE_BREAK = 4, 8, 16


def line_errors(ser):
    """Read and clear the driver's error flags. pyserial's in_waiting discards them."""
    flags, stat = win32.DWORD(), win32.COMSTAT()
    if not win32.ClearCommError(ser._port_handle, ctypes.byref(flags), ctypes.byref(stat)):
        raise ctypes.WinError()
    return flags.value, stat.cbInQue


def open_port(port, baud, parity="N"):
    return serial.Serial(port, baud, parity=parity, timeout=0.1)


def listen(port, baud, parity, seconds):
    data, polls, bad = bytearray(), 0, 0
    with open_port(port, baud, parity) as ser:
        time.sleep(0.05)
        ser.reset_input_buffer()
        line_errors(ser)
        end = time.perf_counter() + seconds
        while time.perf_counter() < end:
            flags, waiting = line_errors(ser)
            if waiting or flags:
                polls += 1
                bad += bool(flags & (CE_PARITY | CE_FRAME | CE_BREAK))
                data += ser.read(waiting)
            time.sleep(0.002)
    return bytes(data), polls, bad


def entropy(data):
    n = len(data)
    return -sum(c / n * math.log2(c / n) for c in collections.Counter(data).values()) if n else 0


def scan(a):
    results = []

    def trial(baud, parity):
        data, polls, bad = listen(a.port, baud, parity, a.seconds)
        rate = bad / polls if polls else 1
        results.append((rate, baud, parity, data))
        print(f"{baud:>8} 8{parity}1  bytes={len(data):<6} reads with errors={rate:>4.0%}  "
              f"entropy={entropy(data):.1f}  {data[:20].hex(' ')}", flush=True)

    print(f"Listening on {a.port}, {a.seconds}s per setting. Keep the treadmill console awake.")
    for baud in a.bauds or BAUDS:
        trial(baud, "N")
    if not any(r[3] for r in results):
        sys.exit("\nNo bytes at any baud: check wire, common ground, and that the console is on.")
    print("\nParity check on the cleanest bauds:")
    for baud in [r[1] for r in sorted((r for r in results if r[3]), key=lambda r: r[0])[:3]]:
        trial(baud, "E")
        trial(baud, "O")
    print("\nCleanest first (the right one has ~0% errors AND visibly repeating bytes):")
    for rate, baud, parity, data in sorted((r for r in results if len(r[3]) >= 8), key=lambda r: r[0])[:4]:
        print(f"\n{baud} 8{parity}1  errors={rate:.0%}")
        for i in range(0, min(len(data), 128), 32):
            print("   ", data[i:i + 32].hex(" "))


def capture(a):
    if a.baud is None and not all(p.startswith("tcp:") for p in a.ports):
        sys.exit("Serial ports need a baud rate, e.g. -b 115200")
    sources = [p.split("=", 1) if "=" in p else [p, a.label or p.replace("tcp:", "").replace(":", "-")]
               for p in a.ports]
    path = pathlib.Path(__file__).parent / "captures" / (
        time.strftime("%Y%m%d-%H%M%S-") + "+".join(s[1] for s in sources) + ".jsonl")
    path.parent.mkdir(exist_ok=True)
    t0, stop, lock = time.perf_counter(), threading.Event(), threading.Lock()
    counts, failed = collections.Counter(), []

    with path.open("w", encoding="utf-8") as f:
        def write(**row):
            with lock:
                f.write(json.dumps({"t": round(time.perf_counter() - t0, 5), **row}) + "\n")
                f.flush()

        def reader(ser, label):
            try:
                while not stop.is_set():
                    flags, waiting = line_errors(ser)
                    if flags:
                        counts[label + " line errors"] += 1
                    if waiting:
                        chunk = ser.read(waiting)
                        write(src=label, hex=chunk.hex(), **({"err": flags} if flags else {}))
                        counts[label] += len(chunk)
                        if a.live:
                            print(f"{label}: {chunk.hex(' ')}", flush=True)
                    else:
                        time.sleep(0.0005)
            except (OSError, serial.SerialException) as e:
                failed.append(f"{label}: {e}")
                print(f"\nPORT FAILED {label}: {e}", flush=True)

        def tcp_reader(sock, label):
            """The device names the wire and timestamps the data; shift its clock onto ours."""
            offset, buf = None, b""
            try:
                while not stop.is_set():
                    try:
                        data = sock.recv(4096)
                    except TimeoutError:
                        continue
                    if not data:
                        raise OSError("the device closed the connection")
                    *lines, buf = (buf + data).split(b"\n")
                    for row in map(json.loads, lines):
                        if "lost_chunks" in row:
                            counts["chunks lost"] += row["lost_chunks"]
                            continue
                        if offset is None:
                            offset = time.perf_counter() - t0 - row["t"]
                        row["t"] = round(row["t"] + offset, 5)
                        write(**row)
                        counts[row["src"]] += len(row["hex"]) // 2
                        if a.live:
                            print(f"{row['src']}: {row['hex']}", flush=True)
            except (OSError, ValueError) as e:
                failed.append(f"{label}: {e}")
                print(f"\nCONNECTION FAILED {label}: {e}", flush=True)

        def connect(address):
            host, _, port = address[4:].partition(":")
            sock = socket.create_connection((host, int(port or 2323)), timeout=10)
            sock.settimeout(0.5)
            return sock

        write(meta={"baud": a.baud, "parity": a.parity, "sources": sources})
        ports = [(connect(p) if p.startswith("tcp:") else open_port(p, a.baud, a.parity), label)
                 for p, label in sources]
        threads = [threading.Thread(target=tcp_reader if isinstance(x[0], socket.socket) else reader,
                                    args=x, daemon=True) for x in ports]
        for t in threads:
            t.start()
        print(f"Recording to {path}")
        try:
            if a.seconds:
                time.sleep(a.seconds)
            else:
                print("Type a note and press Enter to mark an event (e.g. 'speed 2.0'). Ctrl+C to stop.")
                while True:
                    note = input("> ").strip()
                    if note:
                        write(mark=note)
        except (KeyboardInterrupt, EOFError):
            pass
        stop.set()
        for t in threads:
            t.join(1)
        for ser, _ in ports:
            ser.close()
    print(f"\nSaved {path}\nBytes: {dict(counts) or 'NONE'}")
    if failed:
        sys.exit("Capture ended early: " + "; ".join(failed))


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("scan")
    s.add_argument("port")
    s.add_argument("--seconds", type=float, default=3)
    s.add_argument("--bauds", type=int, nargs="+")
    c = sub.add_parser("capture")
    c.add_argument("ports", nargs="+", help="COM5, COM5=label or tcp:host")
    c.add_argument("-b", "--baud", type=int)
    c.add_argument("-p", "--parity", choices="NEO", default="N")
    c.add_argument("-l", "--label")
    c.add_argument("--seconds", type=float, help="stop automatically (no notes)")
    c.add_argument("--live", action="store_true", help="also print hex")
    a = p.parse_args()
    scan(a) if a.cmd == "scan" else capture(a)
