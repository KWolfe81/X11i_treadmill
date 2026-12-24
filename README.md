# NordicTrack X11i: UART protocol and ESP32 controller

The X11i's tablet and its motor control board talk over a plain 3.3 V serial line. This project documents that
protocol, and includes firmware for an ESP32 that sits between the two. With it you can:

- see speed, incline, distance and time on a web page
- control speed and incline from that page, or from a Bluetooth fitness app that supports FTMS, such as
  [QZ](https://github.com/cagnulein/qdomyos-zwift)
- record the serial traffic over Wi-Fi

While the tablet is in control, the ESP32 passes everything through and the treadmill works as it did before.
Unplugging the ESP32 and reconnecting the original plugs returns it to stock.

## Safety

**This controls a machine that can injure people. You build and use it at your own risk.**

- **The belt keeps running if commands stop.** No timeout was seen in the control board. If the ESP32 loses power
  while the belt is moving, the belt runs on at its last speed and the console's Stop button does nothing.
- **The safety key still works.** It is wired to the control board and stops the belt without the tablet or ESP32.
  Clip it to yourself every time.
- **There is no password.** Anyone on your Wi-Fi can start the belt, move the deck or install firmware.
- **Mains voltage is inside the treadmill.** Unplug it before opening it. Some motor boards have a ground that is not
  isolated from mains, and this was not measured here. Check yours before connecting a computer or other
  grounded equipment.
- Stand off the belt for the first tests, with the key within reach.

## Status

Developed and tested on one X11i with an ESP32-WROOM-32. Other NordicTrack or iFIT models may differ, so record
and compare your own traffic before sending anything.

| Part | State |
|---|---|
| Speed, incline, fan and button codes | Decoded |
| Web page and Bluetooth control on ESP32-WROOM-32 | Working |
| ESP32-C5 | Builds, not tested on a treadmill |
| Actual belt speed | Not found in the protocol; the speed shown is the commanded speed |

The tablet went through two spells of repeated reboots during development. The cause was not found. See
[Unexplained tablet reboots](PROTOCOL.md#unexplained-tablet-reboots).

## What is here

| Path | Contents |
|---|---|
| [PROTOCOL.md](PROTOCOL.md) | Wiring, message formats, button codes and control board behavior |
| [firmware/](firmware/README.md) | ESP32 firmware: wiring, building, first use and how control works |
| [sniff.py](sniff.py) | Records serial traffic from a USB adapter or from the ESP32 over Wi-Fi (Windows only) |
| [analyze.py](analyze.py) | Finds message framing and checksums, and shows what changed over time |
| [captures/](captures) | The recordings the protocol notes are based on |

## Getting started

**To build the controller,** follow [firmware/README.md](firmware/README.md). You need an ESP32 board, four 1k
resistors, a USB power supply, and connectors that match the 4-wire harness between the tablet and the control board.

**To look at a recording:**

```powershell
python analyze.py captures/20261223-194745-buttons.jsonl --len-at 1 --check sum8 --timeline
```

**To make your own:**

```powershell
pip install pyserial
python sniff.py capture COM5 -b 115200 -l white     # USB serial adapter, one wire
python sniff.py capture tcp:treadmill.local         # both wires, from the ESP32
```

With a USB adapter, connect only its RX and ground, and check that the wire is at 3.3 V first.

This is an independent project, not affiliated with or endorsed by NordicTrack or iFIT.
