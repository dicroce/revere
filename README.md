# Revere

[![License: BSD 3-Clause](https://img.shields.io/badge/License-BSD_3--Clause-blue.svg)](LICENSE)
[![Get it from the Snap Store](https://snapcraft.io/revere/badge.svg)](https://snapcraft.io/revere)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%7C%20Windows%20%7C%20macOS%20%7C%20Raspberry%20Pi-lightgrey)

Revere is an open source video surveillance system with ONVIF camera support, motion detection, recording, playback and object detection.

![Revere desktop application recording multiple cameras](/assets/screenshots/revere.jpg "Revere")

## Contents

- [Key Features](#key-features)
- [Screenshots](#screenshots)
- [Quick Start](#quick-start)
  - [Installation](#installation)
  - [Run Headless Service](#run-headless-service)
  - [Adding Your First Camera](#adding-your-first-camera)
  - [Keeping the Computer Awake](#keeping-the-computer-awake)
- [Documentation](#documentation)
- [Building from Source](#building-from-source-quick-reference)
- [Platform Support](#platform-support)
- [System Requirements](#system-requirements)
- [Camera Compatibility](#camera-compatibility)
- [Technology Stack & Acknowledgements](#technology-stack--acknowledgements)
- [License](#license)

## Key Features

- ONVIF camera discovery and management
- Video codecs supported: H.264, H.265
- Audio codecs supported: AAC, MuLaw, ALaw
- Motion detection with AI plugin support
- Continuous recording with optional pruning of non-motion video
- RTSP restreaming of live and recorded video
- Cross-platform (Linux/Windows/Mac, plus arm64 Linux builds for Raspberry Pi)
- Full featured API
- YOLOX object detection (people, cars, bikes, animals and other common objects), run only on frames containing motion
- Multi-camera viewer (Vision) with motion timeline, playback, export and a floating single-camera overlay mode
- Storage management: move recording files to a new drive or reset storage in-place via the camera Properties dialog
- Headless mode & WebUI

## Screenshots

### Revere
- The recording server. Runs quietly in the system tray (or headless) and handles discovery, recording, motion detection and restreaming.

![Revere system tray icon](/assets/screenshots/tray.jpg "Tray icon")
- Pre-allocated storage means it won't surprise you by using up more hard drive than you have allocated to it.

![Revere main window](/assets/screenshots/revere.jpg "Revere")

### Vision
- Connects to Revere and streams live or recorded video.
- Single, 2x2 and 4x4 layouts with drag-and-drop camera assignment.
- Timeline bar shows motion events (people, cars, bikes) and lets you jump to any point in the recording. Export clips straight from the timeline.

![Vision multi-camera viewer](/assets/screenshots/vision.jpg "Vision")

- Overlay mode: pop any camera out into a small borderless window that floats on your desktop — with an auto-hiding control bar (pin on top, volume, close) and its own motion timeline. Launch it from Vision or directly with `vision --camera <id>`.

![Vision overlay mode](/assets/screenshots/vision_overlay.jpg "Vision overlay mode")

### Web UI

Revere serves a web UI on http://localhost:8088/ (protected by a local web password) — manage cameras, watch live views and play back recordings from a browser. It's the primary interface when running headless.

![Web UI config tab](/assets/screenshots/webui_cameras.jpg "Web UI Config")

![Web UI live view](/assets/screenshots/webui_live.jpg "Live")

![Web UI single camera view with motion timeline](/assets/screenshots/webui_single.jpg "Single Camera View")

## Quick Start

On Windows the quickest way to try Revere is to download a release and run the installer (and optionally the revere_cloud installer if you want cloud access).

On Linux the simplest way is to install the revere snap:

[![Get it from the Snap Store](https://snapcraft.io/en/dark/install.svg)](https://snapcraft.io/revere)

On a Raspberry Pi (or any other arm64 Debian-based board), download the `.deb` from the releases page and install it with `apt` — see [Raspberry Pi / arm64 Linux](#raspberry-pi--arm64-linux) below.

### Prerequisites

1) One or more IP cameras - Revere supports a wide variety of ONVIF-compatible cameras (Axis cameras are the most compatible, with Reolink a close second), and non-ONVIF cameras can be added by RTSP URL.
2) A Windows, Linux or macOS computer, or a Raspberry Pi 4/5 running 64-bit Raspberry Pi OS (bookworm or later).

### Installation

**Windows**
- Download and run the installer from the [GitHub releases page](https://github.com/dicroce/revere/releases), then choose Revere from the Start menu.

**macOS**
- Download and run the `.dmg` from the [GitHub releases page](https://github.com/dicroce/revere/releases), then drag Revere into your Applications folder.

**Linux**
- **AppImage** — download the `.AppImage` from the [GitHub releases page](https://github.com/dicroce/revere/releases), make it executable and run it:
  ```bash
  chmod +x Revere-*.AppImage
  ./Revere-*.AppImage
  ```
- **Snap** — install from the [Snap Store](https://snapcraft.io/revere), then launch it from the system menu or the command line:
  ```bash
  sudo snap install revere
  snap run revere
  ```
- **Build from source** — build and install to `/usr/local/revere` (see [Building from Source](docs/BUILDING.md) for the build prerequisites):
  ```bash
  mkdir -p build && cd build
  cmake .. -DCMAKE_BUILD_TYPE=Release
  cmake --build .
  sudo cmake --install .            # installs to /usr/local/revere
  ```
  Run it with `/usr/local/revere/revere`. To run it headless as a service instead, see [Run Headless Service](#run-headless-service) below.

**Raspberry Pi / arm64 Linux**

Every release also ships a native `aarch64` build for Raspberry Pi 4/5 and other arm64 Debian-based boards. It's packaged as a `.deb` built against Debian bookworm, so its dependencies resolve on 64-bit Raspberry Pi OS bookworm (or later) and on Debian/Ubuntu arm64 releases of the same age or newer. The 32-bit Pi OS is not supported.

- Download `revere-vX.Y.Z-linux-arm64.deb` from the [GitHub releases page](https://github.com/dicroce/revere/releases) and install it with `apt`, which pulls in the runtime dependencies:
  ```bash
  sudo apt install ./revere-v*-linux-arm64.deb
  ```
  The package installs to `/opt/revere` and adds Revere and Vision to the desktop menu, but it does not start anything on its own.
- Most people will want to run a Pi headless and manage it from the web UI. Install the `systemd` service (see [Run Headless Service](#run-headless-service) for details — note the binary lives at `/opt/revere/revere` rather than `/usr/local/revere/revere` on a `.deb` install):
  ```bash
  sudo /opt/revere/revere --install-service
  ```
  The web UI listens on the Pi itself only, so reach it from another machine through an SSH tunnel (see [Reaching the web UI from another computer](#reaching-the-web-ui-from-another-computer)).
- Upgrading is just installing the newer `.deb` the same way; a running service is restarted automatically. `sudo apt remove revere` uninstalls the service but leaves your recordings in `/var/lib/revere`.
- For cloud access, releases include a matching arm64 plugin installer, `revere-vX.Y.Z-linux-arm64-cloud.run`. Point it at the service's data directory when installing into a headless setup:
  ```bash
  chmod +x revere-v*-linux-arm64-cloud.run
  sudo ./revere-v*-linux-arm64-cloud.run /var/lib/revere
  ```

### Run Headless Service

On Linux, Revere can run as a headless `systemd` service — recording, ONVIF discovery and the web UI (on http://localhost:8088/) with no desktop session. This is the recommended way to run Revere on a server, NAS or always-on mini-PC.

First build from source and install to `/usr/local/revere` using the same steps as the Linux [Installation](#installation) section above (`cmake …` then `sudo cmake --install .`). See [Building from Source](docs/BUILDING.md) for the full list of build prerequisites. On a Raspberry Pi or other arm64 board you can skip the build and install the release `.deb` instead (see [Raspberry Pi / arm64 Linux](#raspberry-pi--arm64-linux)); in that case substitute `/opt/revere` for `/usr/local/revere` in the commands below.

Then install and start the service. Run it as root — it creates a dedicated `revere` system user and the `/var/lib/revere` data directory, writes `/etc/systemd/system/revere.service`, and enables it to start on boot:

```bash
sudo /usr/local/revere/revere --install-service
```

Check on it with:

```bash
systemctl status revere
journalctl -u revere -f
```

Then open http://localhost:8088/ in a browser on that machine, or from another computer as below. On first run you'll be asked to set a local web password, after which you can add and manage cameras from the web UI.

By default recordings, the database and the encryption key live under `/var/lib/revere`. To put them somewhere else (e.g. a dedicated storage volume), pass the path through at install time:

```bash
sudo /usr/local/revere/revere --install-service --data-dir /mnt/storage/revere
```

The service runs with systemd's sandbox options: it can't gain privileges, the operating system's own directories (`/usr`, `/etc`, `/boot`) are read-only to it, and the shared `/tmp` is hidden from it. If Revere or its data directory is in `/tmp`, that one option is left out, and the installer says so.

Recordings can go on any disk: one mounted under `/mnt` or `/media`, a network share (NFS or SMB) mounted there, `/srv`, or a folder in a home directory. The service runs as the `revere` user, so that user has to be allowed to write there. A home directory is usually closed to other users. To keep recordings in `/home/you/Videos/revere`, let `revere` through your home directory and into the folder:

```bash
sudo setfacl -m u:revere:x /home/you /home/you/Videos
sudo setfacl -R -m u:revere:rwx,d:u:revere:rwx /home/you/Videos/revere
```

A disk the desktop mounted for you, under `/media/you` (or `/run/media/you`, on some systems), is closed to other users the same way: that folder lets only you through. Let `revere` through it too (and give `revere` the folder on the disk, as above):

```bash
sudo setfacl -m u:revere:x /media/you
```

The desktop can make `/media/you` again, which drops that permission, so for a disk that stays attached, mounting it under `/mnt` through `/etc/fstab` is the steadier choice.

A disk formatted FAT32, exFAT or NTFS, as most USB drives come, keeps no owners or ACLs of its own, so `setfacl` on a folder there fails. Mount it under `/mnt` through `/etc/fstab` with `revere` as its owner instead (`sudo blkid` shows the disk's UUID):

```
UUID=1234-ABCD  /mnt/recordings  exfat  uid=revere,gid=revere,umask=007,nofail  0  0
```

For FAT32 the type is `vfat`, with the same options. For NTFS it's `ntfs3`, with `uid=revere,gid=revere`.

To change an option, add a drop-in with `sudo systemctl edit revere`. A service installed by an older Revere keeps its unit as it was until you run `--install-service` again.

The AppImage and the Snap can't install the service: build from source (or use the arm64 `.deb`) and run `--install-service` from there.

#### Who can open the recordings

Revere keeps recordings to the account it runs as, on Linux, macOS and Windows, in the desktop app and as a service: other accounts on the computer can't open the files, and a folder with nothing but recordings in it is closed to them too. This goes for folders you were already recording to as well. Other files in the folder are left as they are. When the service records in a folder in your home folder, you can still open the files, as long as other accounts can't get into your home folder. If they can (its mode is 755, as on older Ubuntu and Debian systems), join Revere's group to open them: `sudo usermod -aG revere $USER`, then sign in again.

To let someone else open them (a backup program under another account, say), share the folder on purpose, and Revere leaves it that way:

- **Linux:** add the person to Revere's group, or name them: `sudo setfacl -R -m u:them:rX,d:u:them:rX /mnt/recordings`.
- **Windows:** add them under the folder's *Properties → Security*. If there are other files in the folder too, recordings that are already there need it as well: `icacls "D:\Recordings\*" /grant "them:RX"`. This also covers the other files there.

A camera's **Properties** page says when others can open its recordings: because the folder is shared, or because the disk can't keep files to one account (FAT32, exFAT and some network shares).

If you move the disk to another computer, or reinstall Windows, the recordings are still kept to the old account, and Revere can't open them until an administrator gives the new account access. On Windows, in a Command Prompt opened with *Run as administrator*: `icacls "D:\Recordings" /grant "YourAccount:(OI)(CI)F"`, then `icacls "D:\Recordings\*" /grant "YourAccount:F"`. On Linux, for a folder with nothing but recordings in it: `sudo chown -R youraccount: /mnt/recordings` (`revere` instead of your account for the service).

To undo it on Windows, for example before you go back to an older version of Revere, run `icacls "D:\Recordings" /reset /t` in the same kind of Command Prompt while Revere is closed. The files then get the drive's permissions again, and anything you shared yourself is taken off too. This version closes them again when it starts.

#### Reaching the web UI from another computer

The web UI (http://localhost:8088/) listens on the machine Revere runs on and nowhere else. On a server with no screen, open an SSH tunnel from the computer you're using:

```bash
ssh -L 8088:localhost:8088 you@your-server
```

and, while it's open, browse to http://localhost:8088/ on that computer. Set the local web password this way on first run.

To let browsers and Vision on other computers connect without a tunnel, turn on local network access (called "Remote access" up to Revere 1.0.0). Revere then listens for encrypted connections on port 8443 on every network interface, and signing in needs the local web password. The video Vision plays from another computer comes over port 8554 and isn't encrypted. If the computer Revere runs on has a public IPv4 address of its own, this opens the port to the internet too, unless a firewall blocks it. The desktop app does this at once under **File > Settings > Local network access**; on a headless install, write the setting into the data directory and restart (if `web_settings.json` is already there, set `"remote_access": true` in it instead):

```bash
echo '{"remote_access": true}' | sudo -u revere tee /var/lib/revere/web_settings.json
sudo systemctl restart revere
```

Then browse to `https://your-server:8443/`. The certificate is Revere's own: check that the fingerprint your browser shows matches the one Revere logs at start-up (`journalctl -u revere | grep fingerprint`).

To remove the service (this leaves your recordings and the `revere` user intact):

```bash
sudo /usr/local/revere/revere --uninstall-service
```

You can also run headless manually, without installing a service, by pointing `--data-dir` at a directory you can write to:

```bash
/usr/local/revere/revere --headless --data-dir ~/revere-data
```

Run `revere --help` to see all command line options.

#### Behind a reverse proxy

A reverse proxy (nginx, Caddy and the like) can serve the web UI under a name of its own, such as `https://cameras.example.com/`.

- **Set the local web password before you put the proxy in place.** Revere takes the first password only from someone at its own machine, and a proxy on that machine passes everyone's requests on from there.
- **Have the proxy say it's one.** Revere tells a request a proxy passed on by a header the proxy adds, such as `X-Forwarded-For`. Most proxies add one; nginx adds none unless told to, so put `proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;` in its `location`. Through a proxy that adds none, the first password still needs the setup code from Revere's machine.
- **On the same machine as Revere** (the simpler setup): point the proxy at `http://localhost:8088/`.
- **On another machine:** turn on local network access (above) and point the proxy at `https://your-server:8443/`. The proxy has to trust Revere's own certificate.

Revere answers only to names it knows as its own, and takes changes made from a page only from its own address. So tell it the proxy's:

- If the proxy passes the browser's host name on (nginx: `proxy_set_header Host $host;`), list that name in `REVERE_ALLOWED_HOSTS`.
- If the proxy changes the host name or port, list the address browsers use in `REVERE_ALLOWED_ORIGINS`, such as `https://cameras.example.com`.

Both take several values, separated by commas or spaces. For the service, add them with `sudo systemctl edit revere`, then restart:

```ini
[Service]
Environment=REVERE_ALLOWED_HOSTS=cameras.example.com
Environment=REVERE_ALLOWED_ORIGINS=https://cameras.example.com
```

Revere sees every user of a proxy as the proxy's one address.

- **Failed sign-ins** are counted per address. Too many wrong passwords through the proxy pause sign-in for all its users for a while.
- **Requests from a proxy on another machine** share that address's limits: 8 worked on at once (more wait their turn) and 32 connections open, past which Revere answers "503 busy" until one closes. A household won't notice. Several people watching many cameras at once through one proxy may see live views load more slowly.
- **A proxy on the same machine** isn't held to these limits.

### Adding Your First Camera

ONVIF-discoverable cameras on your LAN appear in the Discovered list. Click Record next to a camera and follow the instructions: Revere streams briefly from the camera to measure its bitrate, then lets you pick a storage file size (with retention estimates) for that stream. During setup you'll be asked whether to enable motion detection for the camera — say yes if you want motion events in the timeline bar (in Vision and the web UI). YOLOX object detection only runs on frames containing motion, so it requires motion detection too.

Cameras that don't support ONVIF discovery can still be added manually by entering their RTSP URL (File menu in the desktop app, or "Add RTSP Camera" in the web UI Config tab).

### Keeping the Computer Awake

A computer that goes to sleep stops recording. While it's plugged in, Revere keeps the computer from going to sleep on its own; a laptop on battery sleeps as usual. The display still turns off. Change this with **Keep this computer awake** and **Also on battery** in the desktop app's settings (**File > Settings**) or the web UI's Config tab (or in `config/keep_awake.json` in the data directory: `{"enabled": true, "on_battery": false}`).

Revere holds the request under the name "Revere is recording cameras". You can see it with `pmset -g assertions` on macOS, `powercfg /requests` (as administrator) on Windows, and on Linux your desktop's own tools or, for the headless service, `systemd-inhibit --list`. On a Linux desktop (the Snap included) Revere asks the desktop itself (GNOME, or KDE and Xfce through freedesktop PowerManagement), which stops automatic suspend but still lets you choose Suspend; the Snap does this through the `screen-inhibit-control` interface. The headless service has no desktop, so it takes a logind sleep inhibitor instead, allowed by a polkit rule that `--install-service` writes; while it's held, a suspend asked for through logind needs an administrator. A desktop with no suspend inhibitor to ask (sway or i3, for example) shows Keep this computer awake as not available; its own power settings decide when it sleeps.

If the computer sleeps anyway, Revere logs it when it wakes, and the web UI lists recent sleeps under Keep this computer awake.

**Recording with the lid closed.** Closing a laptop's lid puts it to sleep whatever this setting says. To keep recording with it closed:
- **macOS:** connect power, an external display and a keyboard or mouse. A Mac then stays awake with its lid closed.
- **Windows:** Control Panel → Power Options → *Choose what closing the lid does* → *When plugged in*: **Do nothing**.
- **Linux:** set `HandleLidSwitchExternalPower=ignore` in `/etc/systemd/logind.conf` and restart. Some desktops (GNOME, KDE) have their own lid setting too.

## Documentation

- [Building from Source](docs/BUILDING.md) - Detailed build instructions for all platforms
- [Architecture](docs/ARCHITECTURE.md) - System design and component overview

## Building from Source (quick reference)

```bash
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build .
```

To include the optional `revere_cloud` plugin:

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DEXTERNAL_PLUGIN_REPOS=/path/to/revere_cloud
```

Multiple plugin repos can be separated by semicolons.

## Platform Support

| Platform | Status |
|----------|--------|
| Ubuntu 22.04+ (x86_64) | ✅ Tested |
| Windows 10/11 | ✅ Tested |
| macOS 10.15+ | ✅ Tested |
| Snap | ✅ Tested |
| Raspberry Pi OS 64-bit, bookworm+ (arm64 `.deb`) | ✅ Tested on Raspberry Pi 5 |
| Other arm64 Debian/Ubuntu (bookworm-era or newer) | ⚠️ Should work (same `.deb`), untested |

## System Requirements

### Minimum
For the desktop apps (Revere + Vision) with several cameras, plan on a modern desktop or laptop CPU — smooth multi-camera decoding and playback is the expensive part.

### Raspberry Pi
The arm64 `.deb` is aimed at running Revere headless on a Raspberry Pi 4 or 5 as a small always-on recorder, managed through the web UI. Recording and RTSP restreaming are light, but motion detection and especially YOLOX object detection are CPU-bound, so keep the camera count and the number of cameras with analytics enabled modest, and expect a Pi 4 to handle less than a Pi 5. The desktop apps install too, but the Pi is not a good fit for viewing many cameras at once — use Vision or the web UI from another machine instead. Record to a USB SSD rather than the SD card.

### Storage
Storage requirements vary based on number of cameras, resolution, bitrate, and retention period. Revere uses the camera's bitrate to estimate retention when configuring recording. Generally:
- 1080p camera at 2-4 Mbps: ~1-2 GB per hour per camera
- 4K camera at 8-15 Mbps: ~4-7 GB per hour per camera
- Consider SSD for better performance with multiple concurrent recordings

**Moving recordings.** To put a camera's recordings in another folder, use *Move* in its Properties. Each recording (`Garage.nts`) has an index beside it (`Garage.db`), and neither works without the other. Up to version 0.0.58, a move could leave the index in the old folder, and the camera or its smaller stream (`Garage_sub.nts`) then stopped recording. Revere brings such an index back when it starts, if it is in Revere's own video folder or in one that another camera uses. If the log says that an index is missing, close Revere, copy that file from the old folder to the new one, and start Revere again.

## Camera Compatibility

Revere supports ONVIF-compliant cameras with the following features:
- Automatic camera discovery via ONVIF WS-Discovery
- RTSP video streaming (H.264/H.265)
- Axis cameras are known to be highly compatible
- Most modern IP cameras with ONVIF Profile S/T should work

If you have a camera that doesn't work with Revere send me a message, maybe we can get it going.

## Technology Stack & Acknowledgements

**Core Media Processing:**
- [OpenCV](https://opencv.org/) (4.x) - Computer vision, motion detection, and background subtraction
- [GStreamer](https://gstreamer.freedesktop.org/) (1.0) - Media pipeline framework for RTSP streaming and video processing
- [FFmpeg](https://ffmpeg.org/) - Video decoding, encoding, and format handling

**AI/ML (Optional):**
- [NCNN](https://github.com/Tencent/ncnn) - High-performance neural network inference (YOLOX object detection)

**User Interface:**
- [Dear ImGui](https://github.com/ocornut/imgui) (v1.88) - Immediate-mode GUI framework
- [ImGuiFileDialog](https://github.com/aiekick/ImGuiFileDialog) - File dialog extension for ImGui
- [GLFW](https://www.glfw.org/) (3.4) - Cross-platform window and input management
- SDL - Graphics rendering

**Storage & Data:**
- [nanots](https://github.com/dicroce/nanots) - Time-series storage for video recording
- [SQLite](https://sqlite.org/) - Metadata and configuration storage (bundled with nanots)
- [nlohmann/json](https://github.com/nlohmann/json) - JSON parsing

**Networking & Security:**
- [pugixml](https://pugixml.org/) - XML parsing for ONVIF communication
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (3.6.8) - TLS/SSL and cryptography

**Utilities:**
- [date](https://github.com/HowardHinnant/date) - Howard Hinnant's date/time library
- [stb libraries](https://github.com/nothings/stb) - Single-file image processing utilities

## License

This project is licensed under the BSD 3-Clause License - see the [LICENSE](LICENSE) file for details.
