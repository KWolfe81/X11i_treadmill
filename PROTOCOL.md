# NordicTrack X11i UART protocol

The serial link between the tablet and the motor control board (called the controller below), worked out by recording
one X11i. Other models may differ. Byte values are hexadecimal unless noted, and bytes are counted from 0.

In short: the controller reports button presses, the tablet decides what to do, and the tablet repeats the full
set of targets (speed, incline, fan) about 10 times a second. The controller answers each one with its status.

**Before sending anything, read [Controller behavior](#controller-behavior).** The belt keeps running if commands stop.

## Harness

The harness has four wires. Voltages are relative to black, with the harness disconnected and each side measured
separately:

| Wire | Control board side | Tablet side | Conclusion |
|---|---|---|---|
| Black | 0 | 0 | Ground |
| White | 3.3 V | 3.3 V | Tablet TX to controller RX (3.3 V on the controller side is likely a pull-up) |
| Green | 3.3 V | 0 V | Controller TX to tablet RX (tablet side has no strong pull-up) |
| Red | 3.3 V | 0.8 V | Driven by the control board; supply/reference or a signal, not known which |

3.3 V logic, so an ESP32 needs no level shifting. Do not power anything from red: its purpose and
current limit are unknown. Whether black is isolated from mains earth was not measured; check before connecting
grounded equipment.

## White wire: commands (tablet to controller)

115200 8N1, one 19-byte frame about every 100 ms, sent continuously. Each frame carries the
complete set of targets; there are no separate "set speed" messages.

    71 13 0a 0c 00 00 00 01 02 00 00 00 00 00 00 00 00 00 9d     1.0 mph, 0% incline, fan off

| Byte | Meaning | Encoding | Status |
|---|---|---|---|
| 0 | Start byte / message type | always `71` | constant in all captures |
| 1 | Total frame length | `13` = 19 | confirmed |
| 2 | Target speed | mph x 10; 0 = stop | recorded at 0, 1, 2, 3, 4 and 5 mph |
| 3 | Target incline | (percent + 6) x 2 | recorded at -2, 0, 5, 10 and 20 |
| 4 | Fan | `00`, `14`, `28` seen (0, 20, 40; probably percent) | confirmed as fan |
| 5 | Volume related | `00` or `01`. Volume Down took it from 1 to 0, Volume Up from 0 to 1 | a level, or just sound on/off: not known |
| 6 | Unknown | always `00` | |
| 7-8 | Unknown | always `01 02` | |
| 9-17 | Unknown | always `00` | |
| 18 | Checksum | sum of bytes 0-17, mod 256 | confirmed |

The firmware in this project also sends 0.1 mph and 0.5% steps with the same encoding.

Source: `captures/20261221-212156-wireA.jsonl`

## Green wire: status and buttons (controller to tablet)

115200 8N1, one 26-byte frame about every 100 ms, same framing and checksum as above.

    61 1a 00 0c 00 00 00 ff ff ff ff 00 00 01 00 00 00 00 00 00 00 00 00 00 00 84     idle, 0%

| Byte | Meaning | Encoding | Status |
|---|---|---|---|
| 0 | Start byte / message type | always `61` | constant |
| 1 | Total frame length | `1a` = 26 | confirmed |
| 2 | Unknown | always `00`, even with the belt running | not actual speed |
| 3 | Actual incline | (percent + 6) x 2 | confirmed, steps while moving |
| 4 | Probably heart rate | beats per minute; 0 = none. Seen at 79-92, drifting by 1-3 a second | inferred from the values |
| 5 | Unknown | always `00` | |
| 6 | Follows white byte 5 (volume related) | `00` or `01`, changes 0-0.2 s later | confirmed |
| 7-10 | Raw button matrix | active low; `ff ff ff ff` = nothing pressed | confirmed |
| 11-12 | Button code | 16-bit little endian, 0 = none | confirmed, table below |
| 13 | Status bits | bit 0 (`01`) = safety key in; bit 2 (`04`) = incline moving | confirmed |
| 14-24 | Unknown | always `00` | |
| 25 | Checksum | sum of bytes 0-24, mod 256 | confirmed |

### Button codes

Codes are decimal integers, sent in bytes 11-12 with the low byte first. Names and codes are from the tablet's
diagnostic menu. The controller reports buttons whether or not an activity is in progress.

The matrix bytes for Speed 6-12 and Incline -6, -4, -2, 15, 25, 30, 35 and 40 are inferred, not recorded: the speed and incline
buttons use the same twelve patterns in the same order, which fits all nine that were recorded.

| Code | Button | Matrix bytes 7-10 |
|---|---|---|
| 1 | Stop | `ff 9f ff ff` |
| 2 | Start | `ff ff 5f ff` |
| 3 | Speed + | `ff af ff ff` |
| 4 | Speed - | `ff 6f ff ff` |
| 5 | Incline + | `ff ff 9f ff` |
| 6 | Incline - | `ff ff 6f ff` |
| 50 | Fan Up | `fc ff ff ff` |
| 51 | Fan Down | `fa ff ff ff` |
| 100 | Back | `ff eb ff ff` |
| 101 | Menu | `ff ff db ff` |
| 102 | Home | `ff ff eb ff` |
| 200 | Volume Up | `ff ff 3f ff` |
| 201 | Volume Down | `ff 5f ff ff` |
| 1000 | Speed 1 | `ff bd ff ff` |
| 1001 | Speed 2 | `ff dd ff ff` |
| 1002 | Speed 3 | `ff ed ff ff` |
| 1003 | Speed 4 | `ff f5 ff ff` |
| 1004 | Speed 5 | `ff f9 ff ff` |
| 1005 | Speed 6 | `ff 7e ff ff` |
| 1006 | Speed 7 | `ff be ff ff` |
| 1007 | Speed 8 | `ff de ff ff` |
| 1008 | Speed 9 | `ff ee ff ff` |
| 1009 | Speed 10 | `ff f6 ff ff` |
| 1010 | Speed 11 | `ff fa ff ff` |
| 1011 | Speed 12 | `ff fc ff ff` |
| 1224 | Incline -6 | `ff ff bd ff` |
| 1226 | Incline -4 | `ff ff dd ff` |
| 1228 | Incline -2 | `ff ff ed ff` |
| 1230 | Incline 0 | `ff ff f5 ff` |
| 1235 | Incline 5 | `ff ff f9 ff` |
| 1240 | Incline 10 | `ff ff 7e ff` |
| 1245 | Incline 15 | `ff ff be ff` |
| 1250 | Incline 20 | `ff ff de ff` |
| 1255 | Incline 25 | `ff ff ee ff` |
| 1260 | Incline 30 | `ff ff f6 ff` |
| 1265 | Incline 35 | `ff ff fa ff` |
| 1270 | Incline 40 | `ff ff fc ff` |

Speed buttons are 999 + mph; incline buttons are 1230 + percent. The matrix bytes can change one frame (0.1 s)
before the code does.

With no activity in progress, the tablet ignored Speed +/- and Incline +/-, but acted on Incline 0, 10 and 20,
fan and volume (one Fan Up press had no effect). It also reacted to Back, Menu, Home and Start.

Start then Stop, `captures/20261223-195927-buttons3.jsonl`: Start held for about 1 s; the tablet opened a Manual
Workout and commanded 1.0 mph about 3.3 s after the press began. Stop was pressed 0.4 s later, and the tablet
commanded speed 0 within 0.1 s.

### Speed and incline

- Actual belt speed was not found in any byte.
- One press of an incline arrow during a workout changes the incline by 0.5% (one count).
- The deck takes about 1.1 s per 0.5%, so a 10% change takes roughly 22 s.

Sources: `captures/20261221-213141-green.jsonl`, `captures/20261223-194535-buttons.jsonl`,
`captures/20261223-194745-buttons.jsonl`, `captures/20261223-195927-buttons3.jsonl`

## Controller behavior

Tested with the belt running:

| Action | Result |
|---|---|
| Disconnect the UART between tablet and controller | The belt **keeps running**. No timeout was seen, but the time was not recorded |
| Remove the safety key, UART still disconnected | The belt stops. The key is wired directly to the control board |
| Reinsert the key, UART still disconnected | The belt stays stopped |
| Reconnect the UART, tablet still in its workout | The belt **starts again by itself** |

With the UART connected (`captures/20261222-075947-green-key.jsonl`, `captures/20261222-080049-white-key.jsonl`):

- Key out: green byte 13 goes from `01` to `00`, and the tablet changes its speed target to 0.
- Key in: green byte 13 returns to `01`. The tablet keeps sending speed 0 until the workout is resumed.
- Resume: the tablet goes straight back to the earlier speed (1.0 mph in the test).

What this means for any device that sends commands:

- Losing the signal does not stop the belt. Rely only on a speed 0 command, the safety key or loss of power.
- Any command with a nonzero speed starts the belt. There is no separate start or arming step.
- An incline target moves the deck even with the belt stopped (`captures/20261223-194745-buttons.jsonl`).
- Start up sending speed 0. After a reset, reconnect or key removal, require a deliberate start rather than resuming
  the earlier speed.
- The console's Stop button only sends a code. If you replace the tablet's commands, you must act on it.

## Startup and timing

- The controller answers each command with one status frame, about 9 ms later, and otherwise stays quiet.
- Tablet startup, recorded in `captures/20261223-214320-rebootloop3.jsonl`:
  1. `01 06 01 02 80 8a` every 100 ms for about 1 s. The controller did **not** answer these.
  2. `70 23 00 05 78 10 aa 00 00 5c 5c 0c 90 46 07 00 00 78 00 01 01 0a 23 00 00 00 02 0c 00 ... 20`, sent twice. The controller
     answered once: `60 18 aa 00 0c ff ff ff ff 00 00 01 05 00 a5 7c 00 ... 51`.
  3. One longer exchange (a normal frame with byte 17 = `07`, plus extra bytes), then normal commands.
- The longer exchange also happens later in a session. It has not been decoded.

### Unexplained tablet reboots

With the ESP32 installed, the tablet twice went into a loop, rebooting within about a minute of each start. The loops
ended without a clear reason, and the cause was not found. Both began within a few minutes of the ESP32 itself
restarting, so update the ESP32 with the treadmill switched off. One reboot, recorded in
`captures/20261223-214320-rebootloop3.jsonl` with the tablet in control and the belt stopped:

| Time | Event |
|---|---|
| 20.8 s | The tablet stops sending, after a complete, normal exchange |
| 31.1 s | The controller's green line drops low briefly, 10.3 s later |
| 40.3 s | The tablet's white line drops low briefly |
| 75.2 s | The tablet's first startup message |

## Signal quality

The first recordings, made with a USB serial adapter, had 6-19% bad frames with the belt running, nearly all
single-bit errors, and none on green with it stopped. An ESP32 on the same wires through 1k resistors had none in
5 minutes, including 37 seconds at 5 mph (`captures/20261222-103022-start-button.jsonl`). The checksum is weak: one bad
frame with two errors passed it, so also reject values that are out of range.

## Open questions

- Is actual belt speed reported anywhere, and how are faults reported?
- What do red and the remaining unknown bytes do?
- What do the startup messages mean?
- Does the controller ignore frames with a bad checksum?
- Does the controller ever time out when commands stop?
- Why is Start (code 2) missing from two older recordings in which the belt was started,
  `captures/20261222-103022-start-button.jsonl` and `captures/20261221-213141-green.jsonl`?
- Is green byte 4 the heart rate from the hand grips?
