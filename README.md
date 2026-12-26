# linsat

Rates a Linux machine from 1.0 to 9.9, in the spirit of WinSAT.
One C file, no required dependency beyond the C library.

## Install

    make
    make check
    sudo make install

To install without root, use `make clean install PREFIX=$HOME/.local`.
It needs a C compiler and make; `msgfmt` (gettext) adds the translations.
On Alpine, also install `musl-libintl`.

## Use

    linsat                 # every test, about 45 s
    linsat cpu             # one test: cpu, mem, gpu, disk
    linsat disk /mnt/usb   # another disk
    linsat show            # last full report

The graphics test needs `glmark2`; without it, that test is skipped.
The report names your hardware models, but contains no serial number.
`make static` builds a single binary to copy to other distributions.

## Scale

Microsoft does not publish the WinSAT formula.

- Disk: fitted to WinSAT results published by users, within 0.1 point, from a
  hard disk to a fast NVMe drive. WinSAT may queue its random reads
  differently, so the disk score is close to WinSAT, not identical.
  Data: [Dell forum](https://www.dell.com/community/Alienware-General-Read-Only/Aurora-R3-internal-HDD-performance/td-p/5608334),
  [woshub](https://woshub.com/how-to-measure-disk-iops-using-powershell/),
  [MDL](https://forums.mydigitallife.net/threads/winsat-io-performance-after-upgrade.86688/),
  [brisray](https://brisray.com/computers/dell5590.htm),
  [Proxmox](https://forum.proxmox.com/threads/issues-on-windows-server-guest-disk-speed.152388/).
- CPU, memory, graphics: provisional, not comparable with WinSAT.

Only compare results that show the same scale number.

## Author

Created and maintained by Celmax, with Claude (Anthropic's AI assistant) as
co-author: most of the code was written with its help. See
[CONTRIBUTING.md](CONTRIBUTING.md) for the rules on AI-assisted changes.

## License

[MIT](LICENSE)
