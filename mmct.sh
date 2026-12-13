#!/data/data/com.termux/files/usr/bin/sh
# Start the MMC prompt on a USB CD/DVD drive (needs Termux:API app + 'pkg install termux-api').
DIR=$(cd "$(dirname "$0")" && pwd)
if [ -n "$1" ]; then
    DEV="$1"
else
    LIST=$(termux-usb -l | grep -o '/dev/bus/usb/[0-9]*/[0-9]*')
    N=$(printf '%s\n' "$LIST" | grep -c .)
    if [ "$N" -eq 0 ]; then echo "No USB devices found. Plug the drive in (USB OTG) and try again."; exit 1; fi
    if [ "$N" -eq 1 ]; then DEV="$LIST"; else
        echo "USB devices:"; printf '%s\n' "$LIST" | nl -w2 -s') '
        printf "Pick a number: "; read C
        DEV=$(printf '%s\n' "$LIST" | sed -n "${C}p")
    fi
fi
echo "Using $DEV  (tap OK on the Android permission dialog)"
exec termux-usb -r -e "$DIR/mmct" "$DEV"
