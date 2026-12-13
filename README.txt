MMC command prompt for CD/DVD drives - Termux (Android)
=======================================================
Needs: Android phone with USB OTG, an EXTERNAL USB CD/DVD drive (powered hub / Y-cable if it
does not spin up), Termux and the Termux:API app (both from F-Droid, same source).

One-time setup, inside Termux:
    pkg install clang libusb termux-api
    sh build.sh                 (builds ./mmct)

Run:
    ./mmct.sh
  It finds the USB drive, Android shows a permission dialog (tap OK), and the prompt opens:
    mmc:usb5> inquiry / toc / capacity / profile / config / discinfo / read / eject / load ...
    mmc:usb5> fmtcap / format / blank     (drive is LOCKED during these; Ctrl+C disabled)
  Same commands as the DOS / Windows / OS/2 versions (type 'help').

Notes
  - Works with USB drives that use the standard Bulk-Only mass-storage protocol (nearly all).
  - Android emulators / virtual machines are detected and refused, like the other versions.
  - If ./mmct.sh says no USB devices, check the OTG adapter and try 'termux-usb -l'.

Status: the command logic and USB protocol code were tested against a simulated libusb drive.
Not yet run on a real phone.
