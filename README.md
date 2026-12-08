# ESP32-radio-controller

Wi-Fi control of a Yaesu FT-7900 from an ESP32 in the cable between the
radio's head and body. The controller passes everything through, reads the
display, and presses keys or turns the DIAL for you, so you can put the radio
in a given mode, menu setting or frequency from a script.

![Head, controller, body and a computer on Wi-Fi](docs/controller.svg)

Grown out of [stm32-FT7900-interloper](../stm32-FT7900-interloper), which
taps the same link over two USB serial ports. This one runs the frame logic
itself and is driven by high-level commands over TCP.

## What it does

- **Passes the link through.** Display frames (body → head, 42 bytes) go
  straight on, byte by byte, and are decoded on the side. Keypad frames
  (head → body, 13 bytes, ~100/s) go on whole.
- **Presses keys** by merging a key's bytes into the head's own frames, so
  the head's PTT and VOL/SQL pots are never disturbed.
- **Stands in for the head** when no head is connected: after 50 ms of
  silence it sends its own keypad frames every 10 ms.
- **Learns the keys from the real head**: `learn BAND_SET`, then press
  BAND(SET). The keys and the DIAL are stored in NVS.
- **Higher-level commands:** `menu ITEM [VALUE]` walks Set mode by reading
  the display, and `tune 146.52` dials the VFO to a frequency.
- **Never transmits.** Byte 2 (PTT) can't be set, and no key name may
  contain `PTT`. The head's own PTT still works.

## Hardware

### Board

Heltec WiFi Kit 32 V3: ESP32-S3FN8 with 8 MB flash, a CP2102 USB-serial chip
on UART0 for the console and flashing, and a 0.96" 128x64 OLED.

### OLED status screen

![OLED screens: VFO, memory channel with full S-meter, Set mode, long text](docs/oled.png)

- **Top:** the IP address, or `Wi-Fi: not set` / `Wi-Fi: joining`. An `H`
  appears at the right while the head is connected.
- **Middle:** the radio's frequency display, large. Menu text shows here
  too, and wide text falls back to a smaller font.
- **Bottom:** `CH n nn` in memory mode, or `SET` in Set mode, plus the
  S-meter as nine bars.
- **No radio:** if no display frames arrive from the body, the screen shows
  `no radio`.
- **Orientation:** `oled flip` on the console turns the picture upside down
  and remembers it.

The fonts are DejaVu Sans, rendered to bitmaps by `tools/gen_fonts.py`, which
needs Pillow. `tools/preview_oled.py` redraws the picture above.

| Signal                          | GPIO | Notes |
|---------------------------------|------|-------|
| head TX → controller (keypad)   | 4    | UART1 RX, pull-up on |
| controller → head RX (display)  | 5    | UART1 TX |
| body TX → controller (display)  | 6    | UART2 RX, pull-up on |
| controller → body RX (keypad)   | 7    | UART2 TX |
| bypass switch control           | 47   | high = through the ESP32 (`-1` in menuconfig: none) |

Pins are set in `idf.py menuconfig` → *FT7900 radio controller*. Avoid:
- GPIO 17, 18, 21: the OLED (I2C SDA, SCL, reset).
- GPIO 35, 36: the LED and Vext.
- GPIO 0, 3, 45, 46: strapping pins.
- GPIO 43, 44: the console.

Check GPIO 47 against your board's pinout before wiring the bypass.

### Wiring notes

- **Logic levels:** the ESP32 is not 5 V tolerant. If the link idles at 5 V,
  put a divider or level shifter on GPIO 4 and 6.
- **Bypass (recommended):** fit an analog switch per line (e.g. 74LVC1G3157)
  that joins head and body directly unless GPIO 47 is high. The firmware
  raises it only once forwarding is running. While the ESP32 is booting,
  resetting or unpowered, the pin is low, so the radio still works.
- **Power:** take the 9 V in the head cable through a small buck converter
  to the board's 5 V pin. A linear regulator would dissipate 1–2 W at
  Wi-Fi peaks. Check how much current the 9 V line can spare first.
- **Receiver noise:** a buck converter and the ESP32's 40 MHz clock can
  leave birdies in the receiver; 40 MHz × 11 = 440 MHz. Use a shielded
  inductor and a ferrite, keep the antenna away from the radio's, and
  listen across the bands.

## Setting it up

1. **Flash** it (see below). Then open the console with
   `idf.py -p /dev/ttyUSB0 monitor`, or any terminal at 115200 baud.
2. **Join Wi-Fi:** run `wifi MySSID MyPassword`. It is saved in NVS and
   reconnects by itself. The IP is logged, and the controller answers as
   `ft7900.local`.
3. **Set the TCP password:** run `password something-long`. This can only
   be done on the USB console. Until a password is set, TCP clients are
   turned away.
4. **Learn the keys** with the head connected. The names are your choice,
   but `menu` and `tune` expect `BAND_SET` and `MHZ_PRI`.
   ```
   learn BAND_SET        press BAND(SET) on the head within 10 s
   learn MHZ_PRI
   learn VM_MW
   learn dial cw         one click clockwise
   learn dial ccw        one click anticlockwise
   keys                  what has been learnt
   ```
   If `learn dial` warns that the DIAL did not come back to its starting
   value, the DIAL byte is a counter rather than a quadrature state. Turns
   would then be undone when the head takes the byte back. Tell me and the
   firmware can track an offset instead.

## Commands

The USB console and TCP port 7900 take the same commands, one per line.
Every command ends with `ok` or `error: ...`. A TCP session starts with
`auth PASSWORD`.

```
show [raw]            current display: [146.520] ch[   ] BUSY_CHANNEL S3 bl5
watch on|off          print display changes as they happen
press KEY [ms]        press a learnt key (default 150 ms)
hold KEY [ms]         hold a learnt key (default 800 ms)
dial N                turn the DIAL N clicks (+ cw, - ccw)
frame B=V... [ms=N]   hold raw keypad bytes, for experiments: frame 3=0x01
menu ITEM [VALUE]     Set mode: show or set an item, e.g. menu DIMMER DIM2
tune MHZ              VFO: dial to the frequency, e.g. tune 146.52
keys                  list learnt keys
key NAME B=V...       define a key by hand; key NAME del forgets it
learn NAME [s]        learn a key from the head
learn dial cw|ccw [s] learn the DIAL
pots VOL SQL          pot bytes for the controller's own frames (no head)
stats                 link counters, head present, Wi-Fi
oled flip             turn the OLED picture upside down (saved)
wifi SSID [PASS]      USB console only
password PASS         USB console only
reboot
```

After a key, the DIAL or a frame, the command waits for the display to
settle (unchanged for 0.6 s, at most 4 s) and prints every change. Only one
session can drive the radio at a time. The others get `busy`.

### From a computer

```
export FT7900_PASSWORD=something-long   # or put it in ~/.config/ft7900-password
tools/ft7900.py show
tools/ft7900.py "press VM_MW" "tune 146.52" "menu SQL.TYP"
tools/ft7900.py --watch
nc ft7900.local 7900                  # by hand
```

### How `menu` and `tune` work

- **`menu ITEM [VALUE]`:**
  1. Holds BAND(SET) and checks that the SET annunciator is lit.
  2. Dials one click at a time until the frequency digits read ITEM.
     Spaces and dots are ignored, so `DCSCOD` and `DCS.COD` both match;
     write values without spaces (`DIM2` for "DIM 2").
  3. Presses BAND(SET), then dials to VALUE.
  4. Presses BAND(SET) to store, then holds it to leave Set mode.

  It refuses to edit the write-action items (CW WRT, DT WRT, NM WRT). If
  VALUE never appears, it leaves the radio in Set mode for you to look at.
- **`tune`:**
  1. Refuses unless the radio shows a VFO frequency.
  2. Uses MHz(PRI) for whole-MHz jumps.
  3. Dials one click to measure the step.
  4. Dials the rest, repeating until the display matches.

Neither has been tried on the radio yet: they depend on the learnt keys and
on the display decoding being right for menu text.

## Build and flash

Requires ESP-IDF v5.5:

```
. ~/esp/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

The display tables in `main/display_map.h` are generated from
[radio-display](../radio-display)'s `DisplayState.h` and `FontMap.h`, so the
firmware, the Python tools and the C++ library agree. Regenerate the tables
after changing those files:

```
tools/gen_display_map.py ~/radio-display
```

## Source layout

```
main/main.c           start-up, USB console
main/link.c           head and body UARTs, frame forwarding, key merging
main/display.c        display frame decoding, change history
main/display_map.h    generated bit map and fonts
main/keys.c           learnt keys and DIAL in NVS
main/control.c        press, dial, learn, menu, tune
main/cmd.c            command parser (console and TCP)
main/net.c            Wi-Fi, mDNS, TCP server
main/oled.c           status screen
main/fonts.h          generated OLED fonts
tools/ft7900.py       command-line client
tools/gen_display_map.py
tools/gen_fonts.py    OLED fonts (Pillow)
tools/preview_oled.py docs/oled.png
```
