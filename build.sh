#!/data/data/com.termux/files/usr/bin/sh
# Run inside Termux:   pkg install clang libusb termux-api
clang -O2 -Wall -o mmct mmct.c -lusb-1.0 && chmod +x mmct mmct.sh && echo "Built ./mmct - now run ./mmct.sh"
