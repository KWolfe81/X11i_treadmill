# Treadmill firmware

ESP32 firmware that sits between the X11i's tablet and its motor control board (see [PROTOCOL.md](../PROTOCOL.md)).
Read the [safety notes](../README.md#safety) first.

It builds for ESP32 (WROOM-32) and ESP32-C5 with ESP-IDF 5.5.6. Only the WROOM-32 has been tested on a treadmill. The
build script is for Windows PowerShell and expects ESP-IDF at `C:\esp\v5.5.6\esp-idf`. To use another location, set
`TM_IDF_PATH`. Replace `COM8` and `COM9` with your board's port.

## Build and flash

```powershell
.\build.ps1 esp32 build
.\build.ps1 esp32 -p COM8 flash monitor      # Ctrl+] leaves the monitor
.\build.ps1 esp32c5 -p COM9 flash monitor
```

If PowerShell blocks the script: `powershell -ExecutionPolicy Bypass -File build.ps1 esp32 build`.

Each board keeps its own folder, `build/<board>`. The file for web updates is `build/<board>/treadmill.bin`.
On the C5, use the board's native USB port for logs.

## Wiring

The board sits between the tablet and the controller and forwards both directions. It must be running this
firmware and powered, or the tablet cannot talk to the treadmill. Unplugging the box and reconnecting the
original plugs restores the stock treadmill.

| From | To | WROOM-32 | ESP32-C5 |
|---|---|---|---|
| Tablet white | board (receive) | GPIO16 (RX2) | GPIO23 |
| board (transmit) | Controller white | GPIO26 (D26) | GPIO9 |
| Controller green | board (receive) | GPIO25 (D25) | GPIO8 |
| board (transmit) | Tablet green | GPIO17 (TX2) | GPIO24 |
| Black, both sides | GND | GND | GND |
| Red | straight through, not connected to the board | | |

Put 1k in series with each of the four data connections. Make or change connections only with the treadmill
off. Use a supply for the board that cannot be knocked out: if it loses power while the belt is on, the belt
keeps running, the console's Stop button does nothing, and only the safety key stops it.

For a listen-only tap, turn off `TM_INLINE` in menuconfig and connect only the two receive pins and GND.

## First use

1. Join the `Treadmill-XXXX` Wi-Fi network, password `treadmill`. The setup page should open; if not, go to
   http://192.168.4.1.
2. Enter your Wi-Fi network.
3. Go back to your own network and open http://treadmill.local.

If that address does not open, use the board's IP address from your router. The setup network returns if your Wi-Fi is
unreachable for a minute.

## Interfaces

| Interface | Address | Notes |
|---|---|---|
| Web page | http://treadmill.local | Live values, takeover, Wi-Fi, firmware update |
| Status | `GET /api/status` | JSON |
| Raw UART | TCP 2323 | Read only. `python sniff.py capture tcp:treadmill.local` records both wires at once |
| Bluetooth | FTMS, named `Treadmill` | Speed, incline, distance, climb, time |

The Debug box on the web page shows the device's log: every Bluetooth request and why it was refused, page
commands, console buttons, changes of control, and restarts. It keeps the latest 6 KB. Restart device
works only with the belt stopped.

A bad update that crashes at startup is rolled back automatically. Updates are
accepted whatever the treadmill is doing. If the board is in control, it stops the belt first; a workout
running from the tablet carries on, but the console's Stop does nothing for a second or two while the board restarts.

Install updates with the treadmill switched off and the board powered. The tablet twice went into a reboot loop within
minutes of the board restarting; see [PROTOCOL.md](../PROTOCOL.md#unexplained-tablet-reboots).

There is no password: anyone on your network can move the belt or install firmware, so use this only on a
network you trust. Requests from other websites open in a browser are refused.

Speed is the *set* speed: the treadmill does not report actual belt speed.

## Taking control

While the tablet is in control, the chip joins each input pin straight to its output pin in hardware. Bytes pass
at once and unchanged, without waiting for the software, which only listens. The Signals text under Settings, and
`direct` in `/api/status`, show whether the wires are joined. For the first moments after a restart, and while the
board is in control, messages pass through the software, one complete message at a time.

Pressing any speed or incline on the web page takes control and applies it, also in the middle of a tablet workout. A speed button starts the belt. The switch at the top shows
who is in control, Webpage or Treadmill. Moving it to Webpage takes control without changing speed or incline.

While the board is in control, it acts on the console's Start, speed and incline buttons itself and hides them
from the tablet. Start starts a stopped belt at 1 mph straight away; the speed buttons only adjust a moving
belt. Stop always reaches both. Fan, volume, Back, Menu and Home still go to the tablet.

If the tablet asks for a new speed or incline (touchscreen or programmed workout) while the belt is moving, or starts
a workout, it gets control back at once and its request applies.

Moving the switch to Treadmill, closing the page, or losing contact with it for 3 seconds also hands back,
but stops the belt first. It stays at 0 until the tablet asks for a speed different from the one it was
already asking for; that is then respected. The tablet's incline applies straight away. A setting lets a
connected Bluetooth app keep control when the page closes.

The belt stops for: Stop on the page or console, the safety key, or losing either wire. After that a new press
on the page starts it. If a tablet workout is still running, its program moving on does not start the belt,
even if the page closes: the workout has to end first, or control has to be returned with the switch.

Bluetooth apps such as QZ can do the same as the page: take control, start the belt and change speed and incline.
Whichever gave the latest command keeps control, so the page may then be closed. If the app disconnects, the
belt stops. After someone stops the belt or returns control, automatic changes from an app are refused until its
Start button is pressed, Start is pressed on the console, a speed is pressed on the page, or the tablet starts the belt.

If the tablet restarts, the board stops the belt and hands back, even with the page open, so that the
tablet's startup messages reach the controller.

Outside of that, if the tablet goes silent for a second while the belt is on, the board sends speed 0. If the
board hangs, its watchdog restarts it within a few seconds and forwarding resumes. If the board loses power,
the belt runs on until the safety key is pulled or power returns.

## Tests

With Python and `pip install ziglang` (used as the C compiler), `python tests\run.py` runs the protocol and takeover logic on the PC, including a replay of
the real captures.
