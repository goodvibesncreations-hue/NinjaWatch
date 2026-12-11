# NinjaWatch

> A pocket surveillance and drone detector for the ESP32 "Cheap Yellow Display" (ESP32-2432S028R) and other ESP32 boards, guarded by a clan of ninjas.

<p align="center">
  <img src="docs/ninja-clan.png" width="880" alt="The seven NinjaWatch ninjas: Shadow, Storm, Blaze, Jade, Ghost, Wind and Gold">
</p>

NinjaWatch listens to the Wi-Fi and Bluetooth around you and calls out what it recognises:

- License-plate cameras (Flock, Motorola, Genetec)
- Body cameras (Axon, WatchGuard)
- Camera glasses
- Hidden and doorbell cameras
- Card skimmers
- AirTags and other trackers
- Gunshot sensors
- Hacking gadgets
- Drones

A ninja stands guard on screen and reacts to every catch.

<p align="center">
  <img src="docs/ninja-screens.png" width="880" alt="Boot screen, the main screen with the Shadow ninja, and a drone alert card">
</p>

## The ninja clan

| Ninja | Colours | Weapon | Unlock |
|---|---|---|---|
| SHADOW | Charcoal and red | Throwing star | From the start |
| STORM | Navy and gold | Katana | From the start |
| BLAZE | Red and gold | Twin kunai | From the start |
| JADE | Green and white | Katana | From the start |
| GHOST | White and blue | Throwing star | From the start |
| WIND | Purple and cyan | War fan | From the start |
| GOLD | Gold and black | Katana | 100 catches |

Change ninja in **Settings → OUTFIT**.

## What flies

- **Remote ID drones:** decoded in full. You get the drone's position, altitude and serial number, and where the pilot is standing.
- **Drones by maker:** DJI, Skydio and Parrot, matched by their Wi-Fi hardware IDs.
- **Wi-Fi drones:** Ryze Tello, DJI Spark and Mavic, Parrot Bebop and Anafi, and the common toy and FPV drones, matched by the network name they put up.

## Sky radar: planes overhead

**Settings → SKY RADAR** opens a radar scope with the aircraft around you. It shows each plane's flight path, callsign, altitude, speed and distance, plus a list of the nearest. Tap a plane for its details. It flags:

- Military aircraft
- Government and police (special) aircraft
- Helicopters
- Emergencies (squawk 7500, 7600 or 7700)
- Anything under 2,500 ft within 3 nm

When one of these turns up, the ninja calls it out on the main screen.

The board's own radio can't hear planes, so there are two sources. Switch between them with the **SOURCE** button (OFF, WIFI, RX or BOTH):

- **WIFI: online feed.** While the radar is open, the board joins your saved Wi-Fi network (**Settings → System → WiFi Networks**) and pulls live traffic from [ADSB.lol](https://adsb.lol), whose data is open under the ODbL, every 30 seconds (it allows 500 requests a day without a key). Drone and camera detection pauses while the radar screen is open on this source. The board needs your location: open the web flasher and use **SET SKY RADAR LOCATION** (or type `SKY HOME lat lon` on the serial console). A board with GPS uses its fix.
- **RX: ADS-B receiver (add-on).** Wire a 1090 MHz ADS-B receiver module's serial output (TX) to the CYD's **P3 connector, GPIO35**, plus 3.3 V and ground. On a `cyd-gps` build, use **CN1, GPIO27** instead. It reads raw AVR frames (`*8D...;`) and SBS-1 (`MSG,...`) lines at 115200, 921600, 230400 or 57600 baud, found automatically. For example, the GNS 5892 sends AVR at 921600; check your module's datasheet for flow control (tie its RTS input so it always sends). This works with no internet at all, and detection keeps running.

The 2.8" CYD has no room in its firmware for HTTPS, so it asks the feed over plain HTTP; boards with more flash (the S3s) use HTTPS. If the screen says **FEED WANTS HTTPS**, use the receiver, or point the board at a plain-HTTP feed with `SKY FEED http://...`. That can be a local readsb/dump1090 (`SKY FEED http://192.168.1.20/tar1090/data/aircraft.json`) or a proxy. Console commands: `SKY`, `SKY HOME`, `SKY SOURCE`, `SKY RANGE`, `SKY FEED`, `SKY BAUD`, `SKY DEMO`, `SKY OPEN`.

<p align="center">
  <img src="docs/sky-radar.png" width="640" alt="SKY RADAR: a radar scope with five aircraft and their flight paths, a helicopter and a military transport flagged, and the nearest-aircraft list">
</p>

## Get it

Every push to `main` builds the firmware for every board on GitHub. The firmware files are attached to a new **Release** (right-hand side of the repo page), and the browser flasher is published to this repo's GitHub Pages site.

**Flash from your browser (easiest):**

1. Open the flasher page: `https://goodvibesncreations-hue.github.io/NinjaWatch/`. Use Chrome or Edge on a computer; phones can't flash over USB.
2. Pick your board, plug it in with a USB data cable, and tap **Connect & Install**.

**Or by hand:** download the `.bin` files from the latest Release and write them with esptool, or build it yourself with [PlatformIO](https://platformio.org/): `pio run -e cyd -t upload`.

Updates over Wi-Fi are switched off for now. NinjaWatch has its own signing key, so it never installs a SquachWatch update by mistake. To update, flash the new release from the browser; your settings stay.

## Credits and license

NinjaWatch is a fork of **[SquachWatch-CYD](https://github.com/skizzophrenic/SquachWatch-CYD)** by skizzophrenic and its contributors. The detection engine, the boards, the screens and most of everything else are theirs.

The original README, with full documentation of every feature and every board, is kept in [docs/SQUACHWATCH-README.md](docs/SQUACHWATCH-README.md). It credits everyone whose research and code went into it: flock-you, MaxIntel Scout, nyanBOX, AirGuard, ESP32Marauder and many more.

Changes in NinjaWatch, from December 2026 (forked from upstream commit `a30bde0`):

- The ninja clan replaces the original mascot and his costumes.
- New drone Wi-Fi signatures.
- New name and text.
- Its own update key; updates no longer come from squachwatch.com.
- SKY RADAR: aircraft from an online ADS-B feed or an add-on receiver, with its own Mode S decoder.
- A build that publishes a release on every push.

Licensed under the **GNU General Public License v3.0** (see [LICENSE](LICENSE)), as the original is. If you sell NinjaWatch boards or firmware, the GPL requires you to give buyers this source code (a link to this repo works) under the same license.
