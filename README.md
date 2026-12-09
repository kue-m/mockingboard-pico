<p align="center">
  <img width="480" alt="Mockingboard Pico" src="board/mockingboard-pico-logo.png" />
</p>

A Mockingboard C-compatible stereo sound card for the Apple II built on a Raspberry Pi
Pico 2 (RP2350), with both AY music and SSI-263 speech. The Pico 2 snoops the
Apple II peripheral slot bus, emulates the card's two 6522 VIAs and two
AY-3-8913 PSGs, decodes SSI-263 speech, and outputs stereo PWM audio.

The audio is line-out and most compatible with powered, television, or headphone
speakers. Unpowered speakers will be quiet.

<p align="center">
  <img width="480" height="389" alt="Mockingboard Pico (SMD board)" src="board/mockingboard-pico-1.0-smd.jpg" />
</p>

## Tested Software

The card has been tested to work with a variety of detection and play methods.
The Apple II, Apple II+, and Apple IIe are fully supported. Apple IIGS support
is experimental and finicky.

|Example Programs|Tests|
|-|-|
|Total Replay|Auto-detection via interrupt timer polling|
|Berzap!|SSI-263 speech + AY music in the same program|
|Ultima III / IV|Manual card setup that stresses interrupt handling|
|Ultima V|Dual-card AY music support|
|Sweet Micro Systems Speech Development System|The SSI-263 speech synthesizer|
|Willy Byte In The Digital Dimension|Interrupt-driven SSI-263 speech + AY music|
|[Independence](https://github.com/WhitneyDesignLabs/independence)|Polled SSI-263 speech + AY music|
|[SSI-263 Speech Test (dos33fsprogs)](https://github.com/deater/dos33fsprogs)|SSI-263 speech|
|[Apple // Bejeweled](https://github.com/jeremysrand/a2bejwld)|SSI-263 speech|
|Nox Archaist|Digitized speech + AY music|
|Apple Cider Spider|AY music|
|Popeye|AY music|
|Broadsides|AY music|
|Bank Street Music Writer|AY music|
|Skyfox|AY music|
|[Plasmagoria](http://fr3nch.t0uch.free.fr/)|AY music|
|[Raster Bars](http://fr3nch.t0uch.free.fr/)|AY music|
|[(Not So) Cheap Tunes](http://fr3nch.t0uch.free.fr/)|AY music|

These cover both ways a title finds the card (automatic detection and manual
selection), both audio paths (AY music and SSI-263 speech), and
interrupt-detection behaviors.

## Voice Packs

Voice packs play the same music with different instruments, allowing you to listen
to your Apple II play music in different styles. The AY's pitch, volume and envelope
are re-voiced, while speech is unaffected.

|Pack|Sound|
|-|-|
|`MB`|The original Mockingboard C style, and the default|
|`YM2612`|Sega Genesis-inspired: 4-operator FM brass and bass|
|`2A03`|NES-inspired: narrow pulses and a triangle wave|
|`SID`|Commodore 64-inspired: pulses with width sweeps|
|`SID_SAW`|Commodore 64 + Ultima-inspired: sawtooth on every channel|
|`brass`, `strings`, `woodwind`, `organ`|One recorded instrument on all six channels|

<img width="560" height="384" alt="Mockingboard Pico Settings" src="board/mockingboard-pico-settings.png" />

`mbpico-settings.po` is used to switch the active voice pack from your Apple II.

|Command|Action|
|-|-|
|SELECT|Sets the active voice until the Apple II is turned off|
|PLAY|Plays a demo track with the selected voice|
|SAVE TO CARD|Makes the selected voice the new default|

## Flashing

The latest firmware can be found on the [releases](https://github.com/kue-m/mockingboard-pico/releases) page.

Remove the Mockingboard Pico from the Apple II before connecting it to USB (this
step is optional if your board is version 1.1 or later).

1. Connect the Mockingboard Pico to a computer with a Micro USB cable while holding
   the BOOTSEL button.
2. Release BOOTSEL. A new drive for the RP2350 will appear.
3. Copy `mockingboard-pico.uf2` onto that drive.
4. The Mockingboard Pico will reboot into the new firmware automatically.

## Version

There are two methods of printing the firmware version:

1. Run `mbpico-settings.po` on your Apple II and type the Mockingboard Pico's
slot number when prompted.
2. Connect the Mockingboard Pico to your computer while holding BOOTSEL
and run [`picotool info`](https://github.com/raspberrypi/picotool) to read the firmware info.

Modified or untagged releases report the commit hash after the version number.

## Building Firmware

### Docker

To build without installing a toolchain (via pinned pico-sdk 2.2.0, picotool
2.2.0, and Debian's Arm GCC):

```
docker build -o dist .
```

This runs the host tests, builds the firmware, and writes
`dist/mockingboard-pico.uf2`.

### Local Toolchain

Requires the Pico SDK, `arm-none-eabi-gcc`, CMake, and Python 3.11 or newer.
`make prod` only needs Python's standard library, while standalone `make` also
needs numpy to run host tests. Point `PICO_SDK_PATH` at your SDK checkout, then:

```
make prod        # builds release image
make clean       # remove all build directories and host artifacts
```

The build tree lands in `dist/build/prod/` and the flashable image is copied to
`dist/mockingboard-pico.uf2` (the same path the Docker route produces). `make` with
no target runs the host tests.

### Building Voice Packs

Packs are stored in `firmware/packs/` and are chosen when the firmware is built.
The release image carries all eight, and other sets are built with:
```
make prod PACK=YM2612              # one pack
make prod PACK="YM2612 2A03"       # multiple packs
make prod PACK=MB                  # only Mockingboard C
```

## Board

The gerbers and schematic are provided in `board/` for custom printing and assembly.

|Reference|Part|Notes|
|-|-|-|
|U1|Raspberry Pi Pico 2|-|
|J1|PJ-320F audio jack|Use the [3-pin variant](https://a.co/d/068c63gA)|
|C1-C4|10nF ceramic capacitor|Labeled `103`|
|C5|100nF ceramic capacitor|Labeled `104`|
|C6-C8|10µF 25V electrolytic capacitor|-|
|R1-R4|1kΩ 1/4W resistor|-|
|R5-R6|100kΩ 1/4W resistor|-|
|D1-D4|1N4148W diode|-|
|D5|1N5819 diode|Version 1.1 and later|

## Theory of Operation

The card occupies one Apple II peripheral slot and answers accesses to that slot's
`$Cn00` I/O page (`n` is the slot number). All bus lines are wired to contiguous
GPIOs so a PIO state machine can latch the whole bus in one instruction.

### GPIO mapping

|GPIO|Signal|Direction / role|
|-|-|-|
|GP0-GP7|D0-D7|Bidirectional data bus|
|GP8-GP15|A0-A7|Address, input from the Apple II|
|GP16|/IOSEL|Input; low selects the card's `$Cn00` page|
|GP17|R/W|Input; high = read, low = write|
|GP18|PHI0|Input; phase-0 bus clock|
|GP19|/RES|Input; low = Apple II reset|
|GP20|/IRQ|Open-drain output; interrupt request|
|GP26|PWM L|Audio output, left (not 5 V tolerant)|
|GP27|PWM R|Audio output, right (not 5 V tolerant)|

### Firmware

The two cores are split by role: core0 applies slot accesses in a tight loop while
core1 renders audio, both running from RAM. A lock-free queue links them, so neither
core stalls the other.

The slot bus runs on four PIO state machines, all on one PIO. On the falling edge of
`/IOSEL` the *addr* machine latches the address, `/IOSEL` and R/W. On a write the
*write* machine captures D0-D7 after a fixed settle delay (about 320 ns at 200 MHz).
On a read the *raddr* machine points DMA at that address's byte in a 256-byte response
table, and the *read* machine drives it on D0-D7 for as long as `/IOSEL` is asserted,
with no core involved. A second PIO runs the two 6522 Timer1 counters and a
free-running bus-cycle counter, and a third runs the two Timer2 counters.

Each access is applied to a behaviorally faithful W65C22 VIA model
(`firmware/src/mb_via.c`), which keeps the response table current. The two modeled
VIAs feed two AY-3-8913 PSGs (the `emu2149` core) across a lock-free queue, and core1
mixes them to stereo PWM audio.
SSI-263 speech is decoded separately (`firmware/src/mb_speech_bus.c`) and
synthesized in real time (`firmware/vendor/ssi263/`); a periodic core0 poll turns
its A/R request into a 6522 CA1 interrupt.

Reading the Timer1 counter (`$Cn04`/`$Cn05`) is the most timing-critical access.
Programs that auto-detect the card read it back-to-back and expect a fixed response
time. It is answered from the 256-byte response table, which DMA keeps current, so a
read returns the live count without needing to access a core first.

## License

MIT (see `LICENSE`). This project also incorporates third-party components (in
`firmware/vendor/` and a few `firmware/src/` files), each under its own MIT
license, stated in those files.