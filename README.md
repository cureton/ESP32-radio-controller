# stm32-FT7900-interloper

Frame-aware firmware for an STM32F411CE "Black Pill" that sits in the serial
link between a Yaesu FT-7900 head unit and the radio body. With nothing
attached it passes everything straight through, so the radio works as normal.
A computer on USB gets two serial ports, one per direction, to **watch** the
traffic, **replace** frames as they pass, or **take a direction over**.

It was built to map what every key does and to walk the radio's Set menu from
a script, while the real head keeps showing what is happening.

![The interloper between the FT-7900 head unit and radio body, with USB to a computer](docs/interloper.svg)

Based on [stm32-dual-cdc](https://github.com/cureton/stm32-dual-cdc), with
[libopencm3](https://github.com/libopencm3/libopencm3) and no vendor HAL.

## What you get

- **USB:** `1209:0004` "FT7900 head-body interloper", two CDC-ACM serial ports, no drivers needed:

  | Port | Interface | Linux | Carries |
  |---|---|---|---|
  | 0 | "Head to body" | `/dev/serial/by-id/usb-cureton_FT7900_head-body_interloper_<serial>-if00` (usually `/dev/ttyACM0`) | keypad frames: keys, knobs, PTT (13 bytes, ~100/s) |
  | 1 | "Body to head" | `...-if02` (usually `/dev/ttyACM1`) | display frames (42 bytes, ~38/s) |

- **Link:** 19200 8N1 on both sides. The baud rate a program sets on the ports is ignored.
- The ports don't claim the AT-command protocol, so ModemManager leaves them alone.
- The LED (PC13) is on while a program has a port open.

## Wiring

Cut the head-to-body link and put the board in the middle:

| Board pin | Connects to | Purpose |
|---|---|---|
| PA3 | head TX | USART2 RX: keypad frames from the head (pull-up) |
| PA2 | head RX | USART2 TX: display frames to the head |
| PB6 | body RX | USART1 TX: keypad frames to the body |
| PB7 | body TX | USART1 RX: display frames from the body (pull-up) |
| GND | head and body ground | common ground |
| USB | computer | power and the two serial ports |

The board must be powered for the radio to work: unpowered, it breaks the link.
Check the link's voltage levels before connecting; the F411's pins are 3.3 V
(PA2, PA3, PB6, PB7 are 5 V tolerant as inputs).

## Modes

![Pass, monitor and takeover modes](docs/modes.svg)

Each direction has its own mode, set by its port's control lines:

| Port state | Mode | What happens |
|---|---|---|
| closed (DTR low) | **pass** | bytes go straight through, in firmware |
| open, RTS high (what any program gets by default) | **monitor** | still passes through, and a copy goes to the computer. Each frame the computer writes **replaces the next original frame whole**, so the link rate doesn't change |
| open, RTS dropped | **takeover** | a copy goes to the computer, nothing is forwarded; what the computer writes goes out as written |

The firmware is frame aware: a frame starts with a byte that has bit 7 set,
which is true in both directions. That keeps frames whole:

- A mode change takes effect at the next frame start from the source, so an original frame is never cut.
  If the source has been quiet for 50 ms (say the head is unplugged), it takes effect at once.
- Leaving takeover finishes the frame being sent before the original traffic resumes.
- In monitor mode, write each frame in one `write()` (up to 64 bytes); bytes before a frame start are dropped.
- RTS travels as a USB control request, separately from the data, so it can overtake bytes still queued on
  the computer: call `flush()` before changing RTS.
- For 50 ms after a port opens nothing is sent to the computer, so a terminal's start-up echo can't inject bytes.
  Programs should use raw mode (pyserial does; for `cat`, run `stty -F /dev/ttyACM0 raw -echo` first).
- Closing the port, or the program dying, puts that direction back to pass. USB reset and suspend do the same.

## Using it

Examples use Python with [pyserial](https://pyserial.readthedocs.io/).

**Watch the display frames** (body to head), while the radio works as normal:

```python
import serial

s = serial.Serial("/dev/ttyACM1")          # opened normally: monitor
buf = bytearray()
while True:
    buf += s.read(s.in_waiting or 1)
    while (start := next((i for i, b in enumerate(buf) if b & 0x80), None)) is not None \
            and len(buf) - start >= 42:
        frame, buf = bytes(buf[start:start + 42]), buf[start + 42:]
        print(frame.hex(" "))
```

**Press a key once:** write one keypad frame into the head-to-body stream;
it replaces one of the head's frames, and the head carries on afterwards:

```python
s = serial.Serial("/dev/ttyACM0")          # monitor
data = s.read(40)                           # a few of the head's own frames
start = data.index(0x80)
pressed = bytearray(data[start:start + 13]) # keeps VOL/SQL (bytes 6, 7) as they are
pressed[12] = 0x01                          # the key's code (byte and value depend on the key)
for _ in range(15):                         # ~150 ms at the head's 100 frames/s
    s.write(pressed)
```

**Take a direction over**, for example to drive the body with no head attached,
or to pass everything through and edit frames on the way:

```python
s = serial.Serial()
s.port = "/dev/ttyACM0"
s.rts = False                               # dropped before open: takeover from the start
s.open()
while True:
    data = s.read(s.in_waiting or 1)        # what the head sends
    s.write(data)                           # echo = pass through; change it to edit
```

**Explore the radio:** [radio-display](https://github.com/cureton/radio-display)'s
`body-tools/body.py` uses both ports. It takes over head to body to send key
presses, and monitors body to head to read the display, which still reaches the
real head:

```
body.py serve /dev/serial/by-id/...-if00 --display /dev/serial/by-id/...-if02
body.py press BAND_SET --hold 700
body.py dial 1
```

## Build and flash

```
git submodule update --init
make -C libopencm3 TARGETS=stm32/f4
make -C src
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg -c "program src/interloper.elf verify reset exit"
```

## Debugging

`link_stats[2]` (one per direction) counts received bytes and frames, receive
errors, bytes forwarded and copied to the computer, frames replaced, bytes
injected, and anything dropped. `usb_cdc_stats` counts USB bytes per port.
Read them while running, without halting:

```
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg -c init -c "mdw <link_stats address> 22" -c exit
```

(the address comes from `arm-none-eabi-nm src/interloper.elf | grep link_stats`).

## Source layout

| Path | Contents |
|---|---|
| `src/link.c` | the two UARTs, pass-through, modes and frame handling |
| `src/usb_cdc.c` | the two USB serial ports and their control lines |
| `src/usb_descriptors.c` | device, interface association and CDC descriptors |
| `docs/` | the diagrams above |
| `libopencm3/` | submodule |
