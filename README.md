# Kindle Disk Filler

Fill a Kindle's free storage with dummy files so it can't download over-the-air
(OTA) software updates. Useful when preparing a jailbreak, or keeping an
unregistered Kindle on its current firmware.

Works with USB mass storage Kindles and newer MTP Kindles (Paperwhite 12th gen,
Basic 2024, Scribe, Colorsoft) on **Windows, Linux and macOS**.

- [Quick start](#quick-start)
- [Supported devices](#supported-devices)
- [Using the script](#using-the-script)
- [How it works](#how-it-works)
- [Platform setup](#platform-setup)
- [Pre-built ZIP fallback](#pre-built-zip-fallback)
- [Troubleshooting](#troubleshooting)
- [Alternatives](#alternatives)
- [Credits](#credits)

> **Not the same as "SpringBreak filler folders."** Some jailbreak guides ask you
> to create specific folders as part of their steps. Those folders don't block
> OTA updates. If you want to block updates, use this tool; if you're following a
> jailbreak guide, follow that guide's own folder steps. Don't mix the two.

## Quick start

Connect the Kindle by USB and unlock it, then run the command for your system.

**Windows (PowerShell)**
```powershell
irm https://github.com/iiroak/Kindle-Filler-Disk/raw/main/Scripts/Filler.ps1 | iex
```

**Windows (Command Prompt)**
```cmd
powershell -Command "irm https://github.com/iiroak/Kindle-Filler-Disk/raw/main/Scripts/Filler.ps1 | iex"
```

**Linux / macOS**
```bash
curl -fsSL https://github.com/iiroak/Kindle-Filler-Disk/raw/main/Scripts/Filler.sh | bash
```

Newer Kindles use MTP and need one extra package:

| System | Install once |
|---|---|
| Linux | `gvfs` with its MTP backend ([details](#linux)) |
| macOS | `brew install libmtp` and a C compiler ([details](#macos)) |
| Windows | Nothing extra |

## Supported devices

| Kindle | Connection | Windows | Linux | macOS |
|---|---|:-:|:-:|:-:|
| Basic (older) | Mass storage | ✅ | ✅ | ✅ |
| Paperwhite (up to 11th gen) | Mass storage | ✅ | ✅ | ✅ |
| Paperwhite 12th gen | MTP | ✅ | ✅ | expected¹ |
| Basic 2024 | MTP | ✅ | ✅ | expected¹ |
| Scribe | MTP | ✅ | ✅ | expected¹ |
| Colorsoft | MTP | untested | untested | ✅ tested |

¹ macOS MTP support was tested end to end on a Kindle Colorsoft Signature
Edition (fill, freeing single files, and full removal). The helper picks any
Amazon device and isn't model-specific, so other MTP Kindles should work, but
they haven't been tested on a Mac yet.

Not sure which connection your Kindle uses? If it shows up as a USB drive, it's
mass storage. If it doesn't (it appears as a "portable device", or not at all on
a Mac), it's MTP.

## Using the script

The script first asks what you want to do.

### Fill: block OTA updates

The script finds your Kindle, shows its free space, and asks how much to leave:

| Option | Free space left | Use when |
|---|---|---|
| 1 (default) | 20 MB | Most reliable update block; may show "storage almost full" notices |
| 2 | 50 MB | Balanced |
| 3 | 100 MB | Everyday reading; fewer notices, still blocks most updates |
| 4 | Custom | Your own value |

It then shows the destination, connection type and amount it will write, and
waits for you to confirm before writing anything.

### Remove: get the space back

Deletes the `fill_disk/` folder and shows free space before and after, so you
can see it was reclaimed. Deleting `fill_disk/` by hand also works.

### Making room for a book while staying blocked

Filler is written as **100 MB files** (`file_0`, `file_1`, … in `fill_disk/`),
with smaller 50/10/1 MB pieces only at the end. To add a book, delete **one**
100 MB file and copy the book in. The Kindle stays full enough to keep updates
blocked. On macOS, the helper can do this for you over MTP
(`kindle_mtp_fill free 1`, see [macOS](#macos)).

### Good to know

- **Runs are resumable.** If a fill is interrupted, run it again and it picks up
  where it stopped.
- **It never fills your computer.** It only writes to a detected Kindle or a
  device you explicitly pick, and refuses system and home folders (`/`, `/home`,
  Desktop, Downloads, the Windows system drive, …).
- **On Windows**, if the script was started by double-clicking and hits an error,
  it shows the error and waits instead of closing the window.

## How it works

The script detects how the Kindle is connected:

| System | Mass storage | MTP |
|---|---|---|
| Windows | Drive with the volume name "Kindle" | `Shell.Application` COM (portable devices) |
| Linux | `findmnt` by the volume label "Kindle" | `gio mount -l` (gvfs) |
| macOS | `/Volumes/Kindle` | Compiled libmtp helper, `Scripts/kindle_mtp_fill.c` |

- **Mass storage:** files are created directly on the Kindle.
- **MTP:** files are created on the computer and sent to the Kindle one at a
  time, so no large scratch space is needed. The macOS helper streams zeros
  straight to the device and uses no scratch space at all.

### MTP storage folders

On MTP devices, the top level isn't writable. Files go inside a storage folder:

```
Kindle                     <- device (not writable)
└── Internal Storage       <- storage folder (written here)
    └── fill_disk/         <- filler files
```

The storage folder's name is localized (`Internal Storage`,
`Almacenamiento interno compartido`, `Espace de stockage interne`, `SD card`, …).
The scripts use the only storage folder if there's one, otherwise they match a
multilingual list of known names, and fall back to the first folder.

## Platform setup

### Windows

Nothing to install. The `irm | iex` commands above run in the current session
and need no changes.

If you download `Filler.ps1` and run it as a file, PowerShell may block it with
an execution policy error (for example *"El archivo no está firmado
digitalmente"*). Either run it once with a bypass:

```powershell
powershell -ExecutionPolicy Bypass -File .\Filler.ps1
```

or allow local scripts for your account (recommended):

```powershell
Set-ExecutionPolicy -Scope CurrentUser -ExecutionPolicy RemoteSigned
```

### Linux

MTP Kindles need `gvfs` with its MTP backend:

```bash
sudo apt install gvfs gvfs-backends   # Ubuntu / Debian
sudo dnf install gvfs gvfs-mtp        # Fedora
sudo pacman -S gvfs gvfs-mtp          # Arch
```

### macOS

macOS has no built-in MTP support, and apps like OpenMTP don't give scripts a
folder they can write to. When no Kindle drive is mounted, `Filler.sh` compiles
and runs a small libmtp helper, `Scripts/kindle_mtp_fill.c`, which fills or
empties `fill_disk/` directly over MTP. It needs:

```bash
brew install libmtp      # MTP library (https://brew.sh)
xcode-select --install   # C compiler, if you don't have one
```

Before running:

- **Quit OpenMTP, Calibre and Android File Transfer**, and turn off OpenMTP's
  auto-connect. Only one program can use an MTP device at a time.
- **Replug the Kindle if you've used OpenMTP or libmtp's own tools on it** since
  plugging it in. Those tools USB-reset some Kindles when they close, which
  disconnects the Kindle until it's replugged. The helper avoids this reset.

The helper can also be built and used on its own:

```bash
cc -O2 -o kindle_mtp_fill Scripts/kindle_mtp_fill.c \
   -I"$(brew --prefix libmtp)/include" -L"$(brew --prefix libmtp)/lib" -lmtp

./kindle_mtp_fill info              # model, capacity, free space
./kindle_mtp_fill fill 20           # fill, leaving 20 MB free
./kindle_mtp_fill free 1            # delete one ~100 MB filler file
./kindle_mtp_fill remove            # delete fill_disk/ entirely
```

## Pre-built ZIP fallback

If the normal fill writes nothing (for example, an MTP device that refuses
scripted writes), the scripts offer a last-resort fallback. They download a
pre-built archive of zero-filled files from this repo's
[`Zips/`](https://github.com/iiroak/Kindle-Filler-Disk/tree/main/Zips) folder and
copy its contents into `fill_disk/`.

- Archives are small to download (about 8–66 MB) but expand to about
  8 / 16 / 32 / 64 GB, because zeros compress roughly 1000:1.
- The script picks the largest archive that fits the free space (`fill_8gb.zip`,
  `fill_16gb.zip`, `fill_32gb.zip`, `fill_64gb.zip`). If it can't read the free
  space, it asks for your Kindle's size.
- On MTP the archive is copied one file at a time, so it doesn't need gigabytes
  of scratch space.
- You're always asked before anything is downloaded. Needs `unzip` and `curl`
  (or `wget`), which most systems have.

## Troubleshooting

**"No Kindle device detected"**
- Check the USB cable carries data (not charge-only) and the Kindle is unlocked
  on its home screen.
- Unplug and reconnect the cable.
- Linux with an MTP Kindle: install `gvfs` (see [Linux](#linux)).
- macOS with an MTP Kindle: install `libmtp` (see [macOS](#macos)), quit other MTP
  apps, and replug the Kindle.

**Every write fails with `PTP General Error` (macOS), but the Kindle is detected**
- Restart the Kindle (hold the power button for about 40 seconds) and try again.
  A Kindle can get into a state where it refuses all MTP writes, from any app,
  until it's restarted.

**The Kindle still says storage is full after removing the filler**
- On macOS with a mass storage Kindle, empty the Trash: a hidden `.Trashes`
  folder on the Kindle can keep the space in use.
- Disconnect and reconnect the cable, then restart the Kindle.

**MTP is slow**
- MTP is slower than mass storage. The script writes 100 MB files and sends them
  one at a time, which balances speed and reliability.

**Older versions filled the computer instead of the Kindle**
- Fixed in v2.1: the script now finds the Kindle before creating any files.

## Alternatives

- **GUI:** [`jannikac/mtp-filler`](https://github.com/jannikac/mtp-filler) is a
  mature cross-platform tool (Rust with libmtp / Windows WPD) with a GUI and a
  CLI in one pre-built binary for Windows, macOS and Linux.
- **Run a local copy:** download `Filler.ps1` (Windows) or `Filler.sh`
  (Linux/macOS) and run it from your computer instead of using the one-line
  commands.

## Credits

- [iiroak](https://github.com/iiroak) — original author
- [vinaooo](https://github.com/vinaooo) — MTP detection and auto-detection for Linux ([#8](https://github.com/iiroak/Kindle-Filler-Disk/issues/8))
- [simoneeti](https://github.com/simoneeti) — gio-based MTP approach for Linux ([#34](https://github.com/iiroak/Kindle-Filler-Disk/issues/34))
- [johnabs](https://github.com/johnabs) — dd single-file suggestion ([#18](https://github.com/iiroak/Kindle-Filler-Disk/issues/18))
- [zhangyoufu](https://github.com/zhangyoufu) — mkfile performance issue on macOS ([#19](https://github.com/iiroak/Kindle-Filler-Disk/issues/19))
- [SkylarPlayz348](https://github.com/SkylarPlayz348) — pre-built MTP filler archives used by the ZIP fallback
- [jannikac](https://github.com/jannikac) — [`mtp-filler`](https://github.com/jannikac/mtp-filler), the cross-platform GUI/CLI alternative
- [djstout](https://github.com/djstout) — macOS MTP support (libmtp helper)
