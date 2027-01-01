# Reading the car (OBD-II)

EGO One can talk to a car over OBD-II through an ELM327-compatible adapter on a
UART. This file says how it is wired, what the firmware will and will not send,
and what has actually been tested.

**Nothing here has been run against a car or an adapter.** The module, the
parsers and the state machine are tested against a fake adapter in
`tests/test_obd.cpp`; the firmware compiles for the board. That is the whole
evidence. Treat the first real car as the first test.

## Wiring

| Adapter | ESP32 | Note |
| --- | --- | --- |
| TX (adapter) | GPIO 16 (`EGO_OBD_RX_PIN`) | adapter TX into the ESP32 RX |
| RX (adapter) | GPIO 17 (`EGO_OBD_TX_PIN`) | ESP32 TX into the adapter RX |
| GND | GND | common ground, always |
| VCC | 3V3 or 5V per your adapter | a 5 V-logic adapter needs a level shifter on its TX |

Baud is 38400 (`EGO_OBD_BAUD`), the ELM327 default. Pins and baud can be changed
in `secrets.h` or on the command line: `OBD START 16 17` overrides the pins for
this session without a recompile.

Bluetooth SPP adapters are **not supported**. The ESP32 can do classic SPP, but
it shares the radio with Wi-Fi and would need its own coexistence work; the UART
path is the one this firmware implements.

## Commands

```
OBD START [rxPin txPin]     open the UART and run the AT setup
OBD STOP                    close it
OBD POLL ON|OFF             read the live PIDs round robin, four per second
OBD STATUS                  one line of JSON: state, counters, MIL, codes, values
OBD DTC [STORED|PENDING|PERMANENT]
OBD MONITOR                 read the MIL lamp and the stored-code count
OBD CLEAR                   arm a clear (prints what it erases)
OBD CLEAR CONFIRM           clear the codes, within 60 s of arming
```

`OBD STATUS` looks like this (`v` is the value times ten, `age_s` is how old the
reading is):

```json
{"state":"ready","started":true,"streaming":true,"answers":42,"timeouts":0,
 "mil":false,"dtcs":0,
 "pids":[{"p":"rpm","v":17260,"u":"rpm","age_s":0},
         {"p":"coolant_temp","v":830,"u":"C","age_s":1}]}
```

## The rule about writing to the car

OBD sits on the bus every other module in the car talks on. This firmware sends
only:

* the AT setup lines it needs, from an explicit list. `ATWM`, `ATSW`, `ATMA`,
  `ATSH` and `ATPP` are refused by name in `isAllowedCommand()` and tested as
  refused, because they write to the bus or move where the next frame goes;
* mode 01/02/09 reads (live data, freeze frame, vehicle information);
* mode 03/07/0A reads (stored, pending and permanent codes);
* mode 04 (clear codes) only after `OBD CLEAR` and then `OBD CLEAR CONFIRM`
  within 60 s. Clearing erases the freeze frame a mechanic would read, so it
  takes two deliberate steps, it is written to the security event log as
  `obd_clear`, and the permission is dropped again as soon as the one request is
  queued.

Nothing else reaches the wire: `isAllowedCommand()` is the single gate, and
`tests/test_obd.cpp` checks both directions of it.

## Live values

| PID | Name | Unit | Range the bridge flags outside of |
| --- | --- | --- | --- |
| 0x04 | engine_load | % | 0-95 |
| 0x05 | coolant_temp | C | 60-110 |
| 0x06 | short_fuel_trim_b1 | % | -20 to 20 |
| 0x07 | long_fuel_trim_b1 | % | -20 to 20 |
| 0x0B | intake_map | kPa | 10-120 |
| 0x0C | rpm | rpm | 600-4000 |
| 0x0D | speed | km/h | 0-160 |
| 0x0E | timing_advance | deg | -20 to 45 |
| 0x0F | intake_temp | C | -20 to 70 |
| 0x10 | maf | g/s | 1-90 |
| 0x11 | throttle | % | 0-95 |
| 0x1F | run_time | s | - |
| 0x21 | distance_with_mil | km | - |
| 0x2F | fuel_level | % | 0-100 |
| 0x33 | baro | kPa | 60-110 |
| 0x42 | battery | V | 11.8-14.8 |
| 0x46 | ambient_temp | C | -20 to 60 |
| 0x5C | oil_temp | C | 40-130 |

The ranges are wide on purpose: a cold engine, a diesel and a hybrid all sit
differently. They are for "look at this", not for a diagnosis.

## What is not implemented yet

* Bluetooth SPP adapters.
* Multi-frame (ISO-TP) reads that need a flow-control frame, such as the VIN in
  mode 09. The parser already skips the `0:`/`1:` continuation labels without
  choking, but the firmware does not ask for a VIN.
* A real car. See the note at the top.

## The face reacts to the car

With `OBD POLL ON` running, the robot decides for itself what the car is doing and
shows it:

| What it sees | Face | When |
| --- | --- | --- |
| every fresh value inside its range, lamp off | `car_ok` | at least one value less than 10 s old, nothing out of range |
| a fresh value outside its range | `car_alert` | the first offending PID is printed as `[CAR] alert on coolant_temp=118.0C` |
| the fault lamp is on | `car_mil` | outranks a range alert: the car has already decided |
| nothing fresh for 10 s | `car_stale` | the adapter stopped answering |

The decision lives in `ego::obd::evaluate()` (`ego_obd.h`), a pure function over
the samples the firmware holds, so `tests/test_obd.cpp` covers it without a car,
an adapter or a display. A new state has to hold for 1.2 s before the face moves,
so a single noisy reading cannot make it flicker, and the check runs at most
twice a second from `loop()`. When OBD stops, or the device is asleep, the face
goes back to whatever the device state says.

Nothing here writes to the car: it is the same read path as `OBD POLL`, and the
face is the only thing that changes.
