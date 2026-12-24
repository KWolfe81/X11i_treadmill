# NordicTrack X11i console-to-controller UART

## Harness

Voltages to black, harness disconnected, each side measured separately:

| Wire | Control board side | Tablet side | Conclusion |
|---|---|---|---|
| Black | 0 | 0 | Ground |
| White | 3.3 V | 3.3 V | Tablet TX to controller RX (3.3 V on the controller side is likely a pull-up) |
| Green | 3.3 V | 0 V | Controller TX to tablet RX (tablet side has no strong pull-up) |
| Red | 3.3 V | 0.8 V | Driven by the control board; supply/reference or a signal, not known which |

3.3 V logic, so an ESP32 needs no level shifting. Do not power anything from red: its purpose and
current limit are unknown. Not yet measured: black to mains earth.

## White wire: commands (tablet to controller)

115200 8N1, one 19-byte frame about every 100 ms, sent continuously. Each frame carries the
complete set of targets; there are no separate "set speed" messages.

    71 13 0a 0c 00 00 00 01 02 00 00 00 00 00 00 00 00 00 9d     1.0 mph, 0% incline, fan off

| Byte | Meaning | Encoding | Status |
|---|---|---|---|
| 0 | Start byte / message type | always `71` | constant in all captures |
| 1 | Total frame length | `13` = 19 | confirmed |
| 2 | Target speed | mph x 10; 0 = stop | confirmed at 0, 1, 2, 3, 4 mph |
| 3 | Target incline | (percent + 6) x 2 | confirmed at -2, 0, 5, 10, 20 |
| 4 | Fan | `00`, `14`, `28` seen (0, 20, 40; probably percent) | confirmed as fan |
| 5 | Volume related | `00` or `01`. Volume Down took it from 1 to 0, Volume Up from 0 to 1 | a level, or just sound on/off: not known |
| 6 | Unknown | always `00` | |
| 7-8 | Unknown | always `01 02` | |
| 9-17 | Unknown | always `00` | |
| 18 | Checksum | sum of bytes 0-17, mod 256 | confirmed |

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
diagnostic menu. The controller reports buttons whether or not an activity is in progress. The matrix bytes
for Speed 6-12 and Incline -6, -4, -2, 15, 25, 30, 35 and 40 are inferred, not recorded: the speed and incline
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

Actual belt speed was not found in any byte.
One press of an incline arrow moves the incline by 0.5% (one count); confirmed by the user.
Incline travel is about 1.1 s per 0.5% step (0 to 5% and back), so a 10% change takes roughly 22 s.

Sources: `captures/20261221-213141-green.jsonl`, `captures/20261223-194535-buttons.jsonl`,
`captures/20261223-194745-buttons.jsonl`, `captures/20261223-195927-buttons3.jsonl`

## Controller behavior (tested by the user, belt running)

| Action | Result |
|---|---|
| UART between tablet and controller disconnected | Belt **kept running**; no timeout seen (duration not recorded) |
| Safety key removed, UART still disconnected | Belt stopped. The key is wired directly to the control board |
| Key reinserted, UART still disconnected | Belt stayed stopped |
| UART reconnected, tablet still in its activity | Belt **started again by itself** |

With the UART connected (`captures/20261222-075947-green-key.jsonl`, `captures/20261222-080049-white-key.jsonl`):

- Key out: green byte 13 goes `01` to `00`, and the tablet changes its speed target to 0.
- Key in: green byte 13 returns to `01`. The tablet keeps sending speed 0 until the user resumes the workout.
- Resume: the tablet goes straight back to the earlier speed (1.0 mph in the test).
- The two wires were recorded in separate runs, so the tablet's reaction time to the key is not known.

Rules this sets for any device that sends commands:

- Losing the signal does not stop the belt. Only a speed 0 frame, the safety key, or loss of power can be relied on.
- An incline target moves the deck even with the belt stopped (`captures/20261223-194745-buttons.jsonl`).
- A frame with a nonzero speed starts the belt, with no separate start or arming step.
- Always start up sending speed 0. Never resume an earlier speed after a reset, reconnect or key removal; require a deliberate start.
- Enter takeover only with the belt stopped and the tablet sending speed 0, so falling back to the tablet means stop.

## Startup and timing

- The controller answers each command with one status frame and otherwise stays quiet. Reply time is about 9 ms
  (`20261222-103022-start-button`). The inline ESP32 forwards each message once complete, adding 2-3 ms each way.
- Tablet startup, recorded in full in `captures/20261223-214320-rebootloop3.jsonl` with the ESP32 forwarding normally:
  1. `01 06 01 02 80 8a` every 100 ms for about 1 s. The controller did **not** answer these.
  2. `70 23 00 05 78 10 aa 00 00 5c 5c 0c 90 46 07 00 00 78 00 01 01 0a 23 00 00 00 02 0c 00 ... 20`, sent twice. The controller
     answered once: `60 18 aa 00 0c ff ff ff ff 00 00 01 05 00 a5 7c 00 ... 51`.
  3. One longer exchange (a normal frame with byte 17 = `07`, plus extra bytes), then normal commands.
- The longer exchange also happens later in a session. Not decoded.

Tablet reboot loop, 2026-12-23, cause unknown (same recording). The tablet was in charge and the belt stopped:

| Time | Event |
|---|---|
| 20.8 s | The tablet stops sending, after a complete, normal exchange |
| 31.1 s | The controller's green line drops low briefly, 10.3 s later |
| 40.3 s | The tablet's white line drops low briefly |
| 75.2 s | The tablet's first startup message |

## Noise

Green wire: 0% bad frames with the belt stopped, 6-19% with it running. Nearly all are single-bit errors.

That noise came from the USB serial adapter setup, not the treadmill's own wiring. With the ESP32 tapped in
(1k resistors, belt at 1 mph for about 5 minutes) both wires were clean: about 2,900 frames each, 8 stray bytes
on white and none on green. A later 5-minute recording, including 37 seconds at 5 mph, had no bad bytes at all
(`captures/20261222-103022-start-button.jsonl`).

## Open questions

- Whether actual belt speed is reported at all; fault reporting.
- Why Start (code 2) is missing from two older recordings, `20261222-103022-start-button` and
  `20261221-213141-green`, although the belt was started in both. It came through normally in
  `20261223-195927-buttons3`. A nonzero speed is all the controller needs to start.
- What the remaining unknown bytes do, including anything sent at power-up.
- Whether the controller ignores frames with a bad checksum.
- 0.1 mph speed steps (expected to be +1 in byte 2), and values near the limits.
- Odd values in white byte 3 (half percents) have not been captured yet, but the incline arrows should produce them.

Out of scope: heart rate.
