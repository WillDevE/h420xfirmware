# H420X (T223) clean-room firmware

AI DISCLOSURE: yeah I used AI vro (Reverse engineering of stock firmware dump with ghidra, cleanroom rewrite of usb handling, creating test harnesses and parsing test data, generating firmware candidates, this whole thing is thoroughly human tested though).

A from-scratch replacement firmware for the Huion H420X pen tablet, built for
low-latency rhythm-game (ozu) aim. It's not a patched Huion image and doesn't contain
any Huion application code. The stock 16 KB bootloader and its DFU recovery path
are left alone, so you can always recover the tablet (pls dont flash over it manually or its joever).

This is the **v3.0.1 1000 Hz build**: raw unfiltered 1000 Hz aim, 1000 Hz pressure & tapping, and 1000 Hz pen side buttons in one download. Older
images are kept as [legacy](#legacy-images).

[Flash it](#flash-it) · [What it is](#what-is-all-of-this) · [How it is made](#how-it-is-made) ·
[How it was tested](#how-it-was-tested-the-boring-part) · [Legacy images](#legacy-images) ·
[Limits and TODO](#limits-and-todo) · [Source and license](#source-and-license)

## Flash it

### 1. Get the flasher package

The download is a single zip with the flasher and the firmware image already
inside. It's built by GitHub Actions from the source in `firmware/` and attached
to the [latest release](https://github.com/WillDevE/h420xfirmware/releases/latest).

(why did I do it this way? tl;dr so you dont download a file you can't easily read/verify the source of, basically I can't hide evil stuff in it)

- **Download:** [`H420X-Flasher.zip`](https://github.com/WillDevE/h420xfirmware/releases/latest/download/H420X-Flasher.zip)
  — extract it anywhere.

The zip contains `flash.bat`, `flash.ps1`, `firmware\rhythm1000.bin`, the
GigaDevice instructions, and a `SHA256SUMS.txt`. The image hash is:

```
320f0f3731529f23df74298bba1e9fc3d4d703115420f409ead03fe76f951928  rhythm1000.bin
```

The flasher checks it again before writing.

### What you get

| | `rhythm1000.bin` (v3.0.1) |
|---|---|
| Bench report rate | 1000.0 Hz |
| Dropped reports | none (v3.0.0: 0 drops across 165,882 verified packets, same USB code) |
| Report gaps over 1.5 ms | none in steady/circles/pressure |
| Steady jitter | about 0.009 mm average on tabletfirmware.com (varies with pen placement) |
| Pressure / tip | 1000 Hz, 0..8191, 0 hover false clicks, zero plug-in calibration ritual |
| Pen side buttons | 1000 Hz Upper & Lower (`4-6 ms` switch, 0 transition spikes) |

Aim/position is 100% raw and same-frame, with no smoothing or added delay.

### New in v3.0.1

- **Smaller steps at coil crossings.** Typical steps in circles went from about
  0.10 mm (X) and 0.12-0.18 mm (Y) in v3.0.0 to 0.03-0.08 mm (X) and
  0.02-0.04 mm (Y).
- **Slightly lower still-pen jitter.** New read timing cancels an interference tone, and the
  position formula measures the pen field with less noise between coils.
- Every position still comes from a single report: no smoothing, no learning, no
  added delay.

### New in v3.0.0

- **Lower jitter than v2.0.1.** Clean v3
  sensing engine (`firmware/v3/`) with 4x 14-bit hardware ADC oversampling,
  pre-dwell cycle-exact grid alignment (eliminating the 67.5 Hz Y beat), and
  unused clocks/peripherals disabled (`IRC8M`, `IRC28M`, `IRC48M`, `TIMER1`,
  `USART0`).
- **1000 Hz tapping & pressure (0..8191).** Constant `505.3 kHz` tail probe with
  automatic boot opposite-corner floor calibration, clean hysteresis (`0` hover
  false clicks across all 5 zones, hover circles, and buttons), and a smooth
  `x^1.35` pressure curve reaching full `8191` (light `7/8` IIR on pressure
  only; aim stays completely raw).
- **1000 Hz pen side buttons.** Event-driven 3-band switching (`4-6 ms`) with
  reciprocity, collapse, and `1.6x` curvature tear guards (`0/0` transition
  spikes) plus symmetric quadrature timing for smooth button-held circles.

### 2. Add GigaDevice's USB library (one time)

The flasher talks to the tablet through GigaDevice's 32-bit USB library, which
isn't included. Download GigaDevice's free **GD32 All-In-One Programmer**:

https://www.gd32mcu.com/en/download?kw=GD32+All-In-One+Programmer

Inside the extracted `H420X-Flasher` folder, copy these two files next to each
other into `gigadevice\`:

- `GD_DFU_DLL.dll` (tested v5.4.0.42035)
- `vcruntime140.dll`

If Windows asks for a driver while the tablet is in update mode, install
GigaDevice's **GD32 Dfu Drivers** once:

https://www.gd32mcu.com/en/download?kw=GD32+Dfu+Drivers

`flash.bat` checks `GD_DFU_DLL.dll` against the tested hash before using it.

### 3. Back up first, then flash

From the extracted `H420X-Flasher` folder, run `flash.bat` and choose `S`. It
reads the firmware that's on the tablet now (most likely the stock Huion
firmware) twice and saves it in `backups\`. It doesn't write anything. Keep that
file — it's your way back to stock.

Then:

1. Run `flash.bat` again and choose `1` for `rhythm1000.bin`.
2. Unplug the USB cable and plug it back in when told.
3. Wait for `DONE`, then unplug and plug once more.
4. To undo, run `flash.bat`, choose `R`, and pick a backup.

Every install also saves a backup first, so you get a fresh restore point each
time. The flasher then erases and writes **only** the 32,000-byte application
area at `0x08004000`, and reads it back byte for byte. It never writes the
bootloader (`0x08000000`) or the settings page (`0x0800FC00`).

Some tablets ship with Huion's older stock firmware `HUION_T210_210611`, which is
32,052 bytes (52 bytes past the usual 32,000). The flasher recognises it by its
exact SHA-256, backs it up whole and can restore it whole. Any other data past
the application area still stops the flasher with "Unexpected data after the
application area", and nothing is changed.

## What is all of this

This is firmware for the h420x focused on rhythm games. The short version:

- **Raw, same-frame position.** Every report is the fit from that frame's own
  coil readings. No output filter, no smoothing, no averaging across frames, no
  prediction, no added delay. What the tablet saw is what you get.
- **True 1000 Hz, locked to USB.** Each frame starts when the host picks up the
  previous report, so the tablet stays in step with the 1 ms poll instead of
  drifting against it. The next report goes straight to the USB hardware, which
  is what got rid of the dropped reports.
- **Seven reads per frame**: one Y prep read that's thrown away but keeps the
  pen charged up, then three Y and three X, each with 25 excitation pulses and
  a long ADC sample window. Every read lands on an exact CPU cycle.
- **Stock USB identity.** VID/PID `256C:0064`, manufacturer `HUION`, product
  `Huion Tablet_H420X`, report ID 8. OpenTabletDriver and WebHID just see a
  normal H420X.
- **Late connect and quiet idle.** USB comes up after sensing/ADC init, and the
  old 10 ms heartbeat is gone, so there's no ~78 Hz idle stream.
- **Application only.** The stock bootloader and recovery path are untouched.
- **Full pen features at 1000 Hz.** Tip click, 0..8191 pressure, and both barrel buttons alongside raw 1000 Hz aim.

## How it is made

The firmware is clean-room C — about 7,000 lines in `firmware/src/` — plus the
vendored TinyUSB device stack (MIT) in `firmware/third_party/tinyusb/`. It builds
with `arm-none-eabi-gcc` and a linker script that puts everything in the
32,000-byte application slot at `0x08004000`. No make/cmake needed:
`firmware/build.ps1` compiles and links the tree directly.

Here's the exact build:

```powershell
powershell -ExecutionPolicy Bypass -File firmware/build.ps1 `
  -Clean -Profile v3 -V3Mode 3 -V3Pressure
```

The compiler is pinned to **Arm GNU Toolchain 12.2.MPACBTI-Rel1**. Different
compiler versions can generate different code, so that pin is part of the
reproducibility promise.

### Built by GitHub Actions, not uploaded from a desktop
(this is the part that prevents me from hiding evil stuff in here)

There's no firmware binary in the repo. The workflow in
`.github/workflows/build.yml` runs on every push:

1. downloads the pinned Arm toolchain from Arm and checks its SHA-256,
2. builds the image from `firmware/`,
3. runs the 96-check verifier (ELF, USB descriptors, HID report descriptor,
   vector table and DFU padding),
4. asserts the image's SHA-256 is exactly
   `320f0f3731529f23df74298bba1e9fc3d4d703115420f409ead03fe76f951928`,
   the one tested on hardware,
5. assembles the user-facing `H420X-Flasher.zip` (flasher + image +
   README/hashes),
6. uploads it as a workflow artifact and, on a version tag, attaches the zip to
   the GitHub release.

If any step fails, there's no release. The binary you download is the build the
public workflow produced from the public source, and you can reproduce it
yourself with the command above. That's the whole shabang.

### Verify it yourself

If you want to check the file yourself:

```powershell
certutil -hashfile firmware\rhythm1000.bin SHA256
```

The hash must match `SHA256SUMS.txt` and the release page. The flasher checks it
again before writing.

## How it was tested (the boring part)

It took **63 firmware rounds** and about **185 candidate build folders** over
about **six weeks** (not really it was on and off). Along the way the bench
recorded **179 sessions**, **672 trials**, and **13.8 million pen reports**. The
clean-room app is about 7,000 lines of C.

I had a personal test bench thing help me with trying to get it stable and collecting data then fed it back into the token burning AI loop and repeated

The last rounds were about getting a true 1000 Hz with no dropped reports, then
shaving the jitter down at the source: frames locked to the USB poll,
cycle-exact read timing, keeping the Y prep read steady, and a sweep of the
excitation pulse count that landed on 28 (v3.0.1 uses 25, with new read timing).

The final check ran the image on a 9-point steady test and circles: 999.9 Hz, no
dropped reports and no report gaps over 1.5 ms in about 214,000 reports.

v2.0.1 came out of rounds 60-63, which looked at circles dot by dot. The Y
bands were the Y correction constant (fixed). The handoff now happens where the
two coils read equal. The v2.0.1 image ran two circles: 999.9 Hz, no dropped
reports and no report gaps over 1.5 ms in about 50,000 reports.

## Legacy images

These are older builds. They're kept for reference and aren't recommended. Each
one is still on its [release page](https://github.com/WillDevE/h420xfirmware/releases),
marked Legacy, and its source is in that release's tag.

| | Hash | Bench report rate | 2 ms report gaps |
|---|---|---|---|
| `rhythm1000.bin` (v1.0.x stable) | `00d11f9e…` | ~979 Hz | ~2.1 %, in short runs |
| `rhythm1015-wip.bin` (v1.0.2/v1.0.3 WIP) | `12cdd468…` | ~994 Hz | ~0.56 %, scattered |
| `rhythm1000.bin` (v3.0.0) | `4fed55d9…` | 1000.0 Hz | none (larger steps at coil crossings) |
| `rhythm1000.bin` (v2.0.1 / v2.0.2) | `7543ef7d…` | 999.9 Hz | none (cursor-only, 0.014 mm jitter) |
| `rhythm1000.bin` (v2.0.0) | `08bbedc4…` | 999.9 Hz | none |

v2.0.0 has the same reads and rate as v2.0.1 but draws bands at every Y coil
boundary in circles.

## Limits and TODO

What's not done yet:

- **Pressure held while side buttons are pressed.** While either pen side button
  is held down, the pre-button tip and pressure state is held steady (preventing
  hover-button false clicks and mid-stroke drops to 0). Live 1000 Hz pressure
  resumes immediately on button release.
- **Small steps at coil crossings.** Mostly in X, typically 0.03-0.08 mm. The
  correction is off while a side button is held.
- **Light pressure bump.** A very light touch can read a bit higher than a slightly
  firmer one.
- **Slight stationary press drift.** Pressing hard in place can shift the cursor
  ~0.4–0.65 mm over the full pressure sweep (still smaller than v2.0.1); this is
  a fundamental 1000 µs 7-read trade-off to keep low jitter and continuous
  pressure without aim smoothing.
- **Jitter varies slightly across the tablet.** The top edge (closer to the USB
  and MCU circuitry) measures slightly higher Y jitter than the center/bottom.
- **Bootloader.** Only the stock H420X/T223 bootloader is supported. The flasher
  refuses anything else.
- **Not a Huion product.** Huion and H420X are trademarks of their respective
  owner. The VID/PID is retained only so existing host configurations recognize
  the tablet.

## Source and license

- Clean-room firmware: **GPL-3.0-or-later**, see `LICENSE`.
- Source: `firmware/`.
- TinyUSB: **MIT**, see `firmware/third_party/tinyusb/LICENSE`.
- No Huion application code or firmware dump is included.
- Detailed build notes: `firmware/README.md`. Provenance: `SOURCE.md`.
