H420X clean-room firmware - flasher package
==========================================

This folder contains:
  flash.bat / flash.ps1       the installer
  firmware\rhythm1000.bin     the 1000 Hz firmware image
  gigadevice\README.txt       where to get GigaDevice's USB DLLs
  SHA256SUMS.txt              hashes of the files above
  SOURCE.txt                  source code location for this build

What you get
------------
rhythm1000.bin (v3.0.1) is the 1000 Hz full-feature clean-room build: raw
same-frame unfiltered aim, 1000 Hz pressure/tapping (0..8191), and 1000 Hz
Upper/Lower pen side buttons.
Bench: 1000 Hz, 0 dropped reports, 0 hover false clicks. New in v3.0.1: smaller
steps at coil crossings and slightly lower still-pen jitter.
Known note: while a pen side button is held down, pre-button tip/pressure state
is held steady and resumes live 1000 Hz updates immediately on release.

Quick start
-----------
1. Put GD_DFU_DLL.dll and vcruntime140.dll in gigadevice\.
   Download GigaDevice's free GD32 All-In-One Programmer:
   https://www.gd32mcu.com/en/download?kw=GD32+All-In-One+Programmer

   If Windows asks for a driver while the tablet is in update mode, install
   GigaDevice's GD32 Dfu Drivers once:
   https://www.gd32mcu.com/en/download?kw=GD32+Dfu+Drivers

2. Run flash.bat and choose S first. That reads the firmware currently on the
   tablet (most likely the stock Huion firmware) and saves it in backups\.
   Nothing is written. Keep that file - it is your way back to stock.

3. Run flash.bat again and choose 1.
4. Unplug the USB cable and plug it back in when told.
5. Wait for DONE, then unplug and plug once more.
6. To undo, run flash.bat, choose R, and pick a backup.

The flasher checks the image against SHA256SUMS.txt, checks the tablet is a
real H420X/T223 by its bootloader hash, backs up the current app twice, erases
and writes only the 32,000-byte application area at 0x08004000, and reads it
back byte for byte. It never writes the bootloader (0x08000000) or the settings
page (0x0800FC00).

The exact image SHA-256 is in SHA256SUMS.txt. The package was built by GitHub
Actions from the source in this project; SOURCE.txt has the exact source tag.

Project and source:
https://github.com/WillDevE/h420xfirmware
