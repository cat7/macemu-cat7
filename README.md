## About this fork

This fork of [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu) adds the following, mostly to SheepShaver. Development happens on the `usb-passthrough` branch.

- **Mac OS 9.1 and 9.2.x**: both boot with the usual Mac OS ROM. The emulator provides the newer kernel services that 9.1's MPLibrary needs. It presents itself as a Power Mac G4 when the System no longer supports the PowerMac 9500 model it normally reports. 8.5 to 9.0.4 run as before.
- **USB pass-through**: host USB devices appear in Mac OS 9 through Apple's USB stack. This covers enumeration, bulk and interrupt transfers (USB sticks work), and hotplug. It uses libusb, with WinUSB on Windows. The settings window has a USB tab on both Windows and macOS.
- **Audio input**: a sound input driver (`.AppleSoundInput`) with an SDL3 recording back end and a gain setting. It also works in BasiliskII. In SheepShaver, it works on Mac OS 9.x and, with the old-world ROM, on Mac OS 8.6. Mac OS 8.6 with the new-world ROM finds no input device yet.
- **Audio CDs**: physical audio CDs are played digitally on Windows and macOS.
- **MIDI**: a serial port can be set to MIDI. Windows uses winmm and macOS uses CoreMIDI (built-in synth, virtual ports or any device). Both settings windows can choose the ports, and OMS works. Also in BasiliskII on macOS.
- **QuickDraw 3D / RAVE**: a host RAVE engine. It renders on the GPU through SDL3 (Metal, Direct3D 12) and falls back to a software rasterizer.
- **Clipboard**: copying Japanese and other non-Roman text no longer corrupts it on Windows.
- **ExtFS**: file creation and modification dates stay correct across time zones and daylight saving time. The creation date can now be set.
- **SDL3**: SheepShaver and BasiliskII build with SDL3 on Windows and macOS. Mouse grabbing, window placement and DPI handling are fixed.
- **SCSI**: SheepShaver has an emulated SCSI bus for the SCSI Manager 4.3, so Drive Setup can initialize disk images. Both emulators can use whole-disk SCSI images and SCSI CD-ROM drives (`scsidisk`, `scsicdrom`) and start up from them.
- **Settings app**: a new settings editor built on Dear ImGui and SDL3 for both emulators, on Windows, macOS and Linux. It replaces the GTK settings window on Windows.
- **vmnet** (macOS): shared, host-only and bridged networking through Apple's vmnet framework. It needs root.
- **Host Printer**: the Mac prints on the host's printers (CUPS on macOS and Linux, Windows printing) or saves PDFs, in both emulators. See [Printing](#printing).
- **Inserting disks while running**: floppy and CD images can be inserted while the Mac runs, from a menu, a key or by dropping the file on the window. See [Inserting disk images](#inserting-disk-images).
- **Lower idle CPU use**: the Dynamic screen refresh setting now works with SDL. When nothing on the screen changes, it compares fewer rows per frame, which roughly halves the CPU time an idle BasiliskII uses on an M1 Mac.

### Downloads

Builds of this fork, 22 December 2026. Each zip includes the emulator and its settings app. No Mac ROM or system software is included.

**SheepShaver** ([release page](https://github.com/cat7/macemu-cat7/releases/tag/sheepshaver-2026-12-22)):

| Platform | Download | Notes |
|---|---|---|
| macOS 10.13+ (Intel), 11+ (Apple Silicon) | [universal apps (zip)](https://github.com/cat7/macemu-cat7/releases/download/sheepshaver-2026-12-22/SheepShaver-macOS-universal_22-12-2026.zip) | Not notarized: see [Opening SheepShaver on macOS](#opening-sheepshaver-on-macos). JIT on Intel only. |
| Windows (32-bit build) | [exe with DLLs (zip)](https://github.com/cat7/macemu-cat7/releases/download/sheepshaver-2026-12-22/SheepShaver-Windows_22-12-2026.zip) | JIT. Includes `winusb-switch.exe` for USB pass-through. |
| Linux | build from source | See [Linux build test](#linux-build-test). |

Both SheepShaver zips include `SheepShaver-USB-RAVE-Utilities.iso`, a CD image with the SheepShaver RAVE extension and USB Adapter Card Support 1.4.6, which USB pass-through needs.

**BasiliskII** ([release page](https://github.com/cat7/macemu-cat7/releases/tag/basiliskii-2026-12-22)):

| Platform | Download | Notes |
|---|---|---|
| macOS 10.13+ (Intel), 11+ (Apple Silicon) | [universal apps (zip)](https://github.com/cat7/macemu-cat7/releases/download/basiliskii-2026-12-22/BasiliskII-macOS-universal_22-12-2026.zip) | Not notarized: open it as described in [Opening SheepShaver on macOS](#opening-sheepshaver-on-macos). JIT on Intel only. |
| Windows (32-bit build) | [exe with DLLs (zip)](https://github.com/cat7/macemu-cat7/releases/download/basiliskii-2026-12-22/BasiliskII-Windows_22-12-2026.zip) | JIT. |
| Linux | build from source | See [Linux build test](#linux-build-test). |

For System 7.x, choose the Mac IIci model in BasiliskII's settings: System 7.1 crashes at startup with the Quadra 900 model.

All four zips include `Host Printer.img`, a floppy image with the Host Printer driver (see [Printing](#printing)).

### Printing

Both emulators can print on the host's printers, or save each print job as a PDF. The Mac side is the "Host Printer" printer driver from [this fork of classicvirtio](https://github.com/cat7/classicvirtio) (`hostprinter/`), the same driver the qemu-system-m68k builds use. Each page is drawn into a 150 or 300 dpi image and sent to the emulator, which collects the pages into a PDF. That PDF goes to a host printer (CUPS on macOS and Linux, Windows printing on Windows) or into a folder.

1. In the settings app, open **Serial & Network** and set **Host Printer → Print on** to the host's default printer, a particular printer, or **Save as PDF** with a folder.
2. Add `Host Printer.img` to the volume list, not the floppy list (at startup the Mac ejects a floppy it cannot start from), start the Mac, and copy **Host Printer** into the System Folder's Extensions folder. (**Host Printer GX** is the same for Macs that use QuickDraw GX.)
3. Choose **Host Printer** in the Chooser. Page Setup offers the paper sizes of the host printer.

In a prefs file: `printer default`, `printer <host printer name>` or `printer pdf` with `printdir <folder>`; `printer none` turns it off. Tested with System 7.5.3 in BasiliskII and Mac OS 8.6 and 9.2 in SheepShaver.

### Inserting disk images

Floppy and CD images can be inserted while the Mac runs, in both emulators:

- **macOS**: choose **File → Insert Disk Image…** in the emulator's menu bar.
- **All platforms**: press the hotkey and O (Ctrl+O unless the hotkey is changed in the settings) for a file dialog.
- **All platforms**: drop the image file on the emulator window.

Images of 400K, 720K, 800K or 1.44 MB (also DiskCopy 4.2 images) go into a floppy drive; any other image goes into the CD-ROM drive. There is always a floppy drive, even when the settings list no floppy. If the drive already holds a disk, a message asks to eject it first. A floppy image that is read-only on the host shows up locked on the Mac.

This also makes it possible to use a floppy that isn't a startup disk: at startup the Mac ejects a floppy it cannot start from, but it can be inserted again once the Mac is running.

The Mac sees each floppy image as the disk it would be: 400K single-sided, 800K double-sided, 720K or 1.44 MB. Erasing a 400K or 720K disk in the Finder makes it an 800K disk, as on a real Mac with a SuperDrive, and the image file grows to 800K. For a 400K disk, start from a blank 400K image. System 7 can read and write 400K MFS disks (the file system of the first Macs); Mac OS 8 and later can't.

### Linux build test

On 5 December 2026, SheepShaver and BasiliskII were built on Fedora 43 (GCC 15.3, autoconf 2.72, SDL 3.4.20, libusb 1.0.30). Both emulators built on both architectures in two configurations each: this fork's configuration (`--with-sdl3 --with-libusb --with-bincue`) and the plain `./autogen.sh && make` from the instructions below, which uses SDL2 (Fedora's sdl2-compat). The GTK3 settings editor is included.

| Architecture | SheepShaver | BasiliskII |
|---|---|---|
| x86_64 | builds, JIT | builds, JIT |
| arm64 | builds, no JIT | builds, no JIT |

These were build tests only: the emulators weren't run on Linux.

### Opening SheepShaver on macOS

The macOS builds of SheepShaver and BasiliskII are universal apps that run on macOS 10.13 or later on Intel Macs and macOS 11 or later on Apple Silicon. SDL3 (and for SheepShaver, libusb) is included in the apps. `SheepShaver/src/MacOSX/build_universal_app.sh` and `BasiliskII/src/MacOSX/build_universal_app.sh` build them, each with its settings app.

The same steps apply to the settings apps and to BasiliskII.

The app isn't notarized by Apple, so the first time you open it, Gatekeeper blocks it. Use one of these methods.

**Option 1: System Settings (macOS 15 Sequoia and later)**
1. Double-click the app. When macOS says it can't verify it, click **Done**.
2. Open **System Settings → Privacy & Security** and scroll down to the message *"SheepShaver" was blocked…*.
3. Click **Open Anyway**, enter your password, then click **Open**.

After that, the app opens normally.

**Option 2: Right-click (macOS 14 and earlier)**
Control-click the app, choose **Open**, then click **Open** again in the dialog.

**Option 3: Terminal (any version)**
Remove the quarantine flag that the browser added when you downloaded the app (change the path if the app is somewhere else):
```
xattr -dr com.apple.quarantine /Applications/SheepShaver.app
```

**If macOS says the app "is damaged and can't be opened"**
Usually only the quarantine flag needs removing. Run the `xattr` command above. If the message still appears on an Apple Silicon Mac, ad-hoc sign the app:
```
codesign --force --deep -s - /Applications/SheepShaver.app
```

Only do this for apps from a source you trust.

#### BasiliskII
```
macOS     x86_64 JIT / arm64 non-JIT
Linux x86 x86_64 JIT / arm64 non-JIT
MinGW x86        JIT
```
#### SheepShaver
```
macOS     x86_64 JIT / arm64 non-JIT
Linux x86 x86_64 JIT / arm64 non-JIT
MinGW x86        JIT
```
### How To Build
These builds need to be installed SDL2.0.14+ framework/library.

https://www.libsdl.org
#### BasiliskII
##### macOS
preparation:

Download gmp-6.2.1.tar.xz from https://gmplib.org.
```
$ cd ~/Downloads
$ tar xf gmp-6.2.1.tar.xz
$ cd gmp-6.2.1
$ ./configure --disable-shared
$ make
$ make check
$ sudo make install
```
Download mpfr-4.2.0.tar.xz from https://www.mpfr.org.
```
$ cd ~/Downloads
$ tar xf mpfr-4.2.0.tar.xz
$ cd mpfr-4.2.0
$ ./configure --disable-shared
$ make
$ make check
$ sudo make install
```
On an Intel Mac, the libraries should be cross-built.  
Change the `configure` command for both GMP and MPFR as follows, and ignore the `make check` command:
```
$ CFLAGS="-arch arm64" CXXFLAGS="$CFLAGS" ./configure -host=aarch64-apple-darwin --disable-shared 
```
(from https://github.com/kanjitalk755/macemu/pull/96)

about changing Deployment Target:  
If you build with an older version of Xcode, you can change Deployment Target to the minimum it supports or 10.7, whichever is greater.

build:
```
$ cd macemu/BasiliskII/src/MacOSX
$ xcodebuild build -project BasiliskII.xcodeproj -configuration Release
```

##### Linux
preparation (arm64 only): Install GMP and MPFR.
```
$ cd macemu/BasiliskII/src/Unix
$ ./autogen.sh
$ make
```
##### MinGW32/MSYS2
preparation:
```
$ pacman -S base-devel mingw-w64-i686-toolchain autoconf automake mingw-w64-i686-SDL2
```
note: MinGW32 dropped GTK2 package.
See msys2/MINGW-packages#24490

build (from a mingw32.exe prompt):
```
$ cd macemu/BasiliskII/src/Windows
$ ../Unix/autogen.sh
$ make
```
#### SheepShaver
##### macOS
about changing Deployment Target: see BasiliskII
```
$ cd macemu/SheepShaver/src/MacOSX
$ xcodebuild build -project SheepShaver_Xcode8.xcodeproj -configuration Release
```

##### Linux
```
$ cd macemu/SheepShaver/src/Unix
$ ./autogen.sh
$ make
```
For Raspberry Pi:
https://github.com/vaccinemedia/macemu

##### MinGW32/MSYS2
preparation: same as BasiliskII  
  
build (from a mingw32.exe prompt):
```
$ cd macemu/SheepShaver
$ make links
$ cd src/Windows
$ ../Unix/autogen.sh
$ make
```
### Recommended key bindings for gnome
https://github.com/kanjitalk755/macemu/blob/master/SheepShaver/doc/Linux/gnome_keybindings.txt

(from https://github.com/kanjitalk755/macemu/issues/59)
