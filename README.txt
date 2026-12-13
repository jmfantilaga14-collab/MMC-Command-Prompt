MMCDOS.COM - MMC command prompt for CD/DVD drives (DOS)
=======================================================
Needs: DOS (real mode) on a 386 or newer, or an emulator (Bochs, DOSBox-X, 86Box, ...).
Copy MMCDOS.COM to the DOS disk and run:  MMCDOS

Drive types:
  ATAPI / IDE                     found automatically (ports 1F0/170/1E8/168 + PCI native IDE)
  SATA                            works when the BIOS SATA mode is IDE / Compatible (not AHCI)
  SCSI / USB                      needs an ASPI manager loaded first, e.g.
                                    DEVICE=ASPI8DOS.SYS      (Adaptec SCSI)
                                    DEVICE=USBASPI.SYS       (USB drives)
Native AHCI-mode SATA is NOT supported (type 'pci' to see what the PC has).

Rebuild (Linux/WSL, gcc + binutils):  sh build.sh
