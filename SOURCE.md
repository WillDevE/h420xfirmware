# Source and provenance

The full source for the release image is in `firmware/`. It is clean-room C
written from public USB/HID material, the GD32F350 documentation, and measured
behavior. It contains no Huion application code and no Huion firmware dump.

## Release image

`rhythm1000.bin` is built by GitHub Actions from `firmware/`. The workflow is
`.github/workflows/build.yml`. The image is not stored in the repository. The
workflow packages it in `H420X-Flasher.zip` together with the flasher and the
quick-start README.

```text
SHA-256 320f0f3731529f23df74298bba1e9fc3d4d703115420f409ead03fe76f951928  rhythm1000.bin
```

The workflow pins Arm GNU Toolchain 12.2.MPACBTI-Rel1, runs the 96-check
verifier on the image, and fails unless the finished image has that exact hash.
The same build can be reproduced locally with the commands in
`firmware/README.md`.

## What is in the image

- Clean-room v3 three-coil log-domain fit (`firmware/v3/`), same-frame only, no
  output filter or temporal averaging on aim/position.
- Fixed estimator constants only (v3.0.1): odd cubic weights X 18000 / Y 12000,
  field width 3/4 measured + 1/4 predicted from the same reads, fixed X and Y
  coil-edge corrections computed from the same report, coil
  ownership hysteresis 1/64, curvature floor guard, no run-time aim learner.
- Frames locked to the USB IN transfer at 1000.0 Hz with pre-dwell cycle-exact
  grid alignment and unused clocks/peripherals disabled (`IRC8M`, `IRC28M`,
  `IRC48M`, `TIMER1`, `USART0`).
- Seven symmetric 25-pulse reads per frame (Y prep, Y1..Y3, X1..X3) with 4x
  14-bit hardware ADC oversampling (`13.5` cyc sample time), plus a constant
  `505.3 kHz` tail pressure probe (`12p`, `15.0 us` aperture) with automatic
  boot opposite-corner floor calibration.
- Full 1000 Hz pen features: raw 1000 Hz aim, 1000 Hz tip click and 0..8191
  pressure (`x^1.35` curve), and 1000 Hz event-driven Upper/Lower pen side
  buttons with reciprocity/collapse/curvature tear guards.
- 32,000-byte application image at `0x08004000`; the stock 16 KB bootloader at
  `0x08000000` and the settings page at `0x0800FC00` are never written by the
  flasher.

## Legacy images

The older `00d11f9e` (v1.0.x stable), `12cdd468` (WIP), `08bbedc4` (v2.0.0),
`7543ef7d` (v2.0.1 / v2.0.2), and `4fed55d9` (v3.0.0) images were built from the source at their
release tags (`firmware/` and `firmware-wip/`).

## License

Clean-room firmware: GPL-3.0-or-later (`LICENSE`). TinyUSB: MIT
(`firmware/third_party/tinyusb/LICENSE`). Huion and H420X are trademarks of
their respective owner; this is not a Huion product.
