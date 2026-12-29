# Chart Grabber

Chart Grabber is an OpenCPN plugin that saves charts for offline use. It replaces the manual work: find a tile server, download its tiles by hand, and convert them into a chart for OpenCPN. Pick an area on the chart: the current view, a rectangle you draw, or a corridor along your route. Choose a chart source and how much detail you want. Chart Grabber downloads it and adds it to OpenCPN's chart list. The chart then works with no internet, far from shore.

[![Latest release](https://img.shields.io/github/v/release/Sea-For-Friends/chartgrabber_pi?label=release)](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/latest)
[![OpenCPN 5.10.2 or newer](https://img.shields.io/badge/OpenCPN-5.10.2%20or%20newer-blue)](#what-you-need)
[![Licence GPL-3.0-or-later](https://img.shields.io/badge/licence-GPL--3.0--or--later-green)](LICENSE)

**[Install](#install)** · **[User guide](docs/user-guide.md)** · **[Chart source navigator](https://sea-for-friends.github.io/chartgrabber_pi/)** · **[Source gallery](docs/sources-gallery.md)** · **[Changelog](CHANGELOG.md)** · **[Report a problem](https://github.com/Sea-For-Friends/chartgrabber_pi/issues)**

> [!WARNING]
> **Not for navigation.** The charts are copies of online sources. They are not official charts. Always carry official charts.

![Chart Grabber in OpenCPN. The New chart page is open next to the area on the chart.](docs/images/readme-new-chart-depth.png)

## Features

![A downloaded chart in OpenCPN, with OpenSeaMap buoys and lights on top.](docs/images/readme-chart-seamarks.png)

- **141 chart sources** in seven groups: nautical charts, seamarks and traffic, depth, satellite, coast and land, weather now, and ocean.
- **Coverage on the chart.** While you pick an area, the plugin hatches the part where the source has no data.
- **Estimate first.** Before the download, you see the number of tiles, the download size, the disk space and the free space.
- **Detail for sailors.** Pick the bands Passage, Coastal, Approach and Harbour. Each band shows its chart scale.
- **Seamarks on top.** Add OpenSeaMap buoys and lights over a chart.
- **Weather on top.** Get rain radar, clouds or precipitation as a separate chart. **Update all weather charts** gets the latest pictures for all of them.
- **Download queue.** Add up to 20 charts. They download one after another.
- **My charts.** Stop a download and resume it later. Top up a chart, update old parts of it, or build it again from saved tiles.
- **Slow or paid connections.** Use one connection and a data limit for each download (100 MB by default).
- **Your own sources.** Add a source file (`.source.json`) of your own, also a source that needs your own key. SAS.Planet sources (`.zmp` folders) also work.
- **Nothing else to install.** The plugin file contains the Chart Grabber CLI, the program that downloads the charts.

![Rain radar over Brittany and the Bay of Biscay, on top of a downloaded chart with depth shading.](docs/images/readme-weather-radar.png)

Base chart: EMODnet Bathymetry (CC BY 4.0). Rain radar: RainViewer.

![One area in three views: a satellite image, depth shading from lidar data, and the two together.](docs/images/readme-three-layers.png)

![The download queue. The strip shows the running chart and the Next line, and Details shows the waiting charts.](docs/images/readme-download-queue.png)

## Chart sources

The plugin has 141 chart sources in seven groups. The groups are the menus on the New chart page. We tested each source with a real small download.

| Group | What it gives a sailor |
|---|---|
| Nautical charts | Official sea charts as pictures: Norway (Kartverket), Finland (Traficom), the US coast (NOAA), Canada (CHS), Portugal (IH). |
| Seamarks and traffic | OpenSeaMap seamarks (buoys, lights). French buoyage, wrecks and zones (SHOM). Ship traffic density in European seas (EMODnet). Submarine cables, fish and shellfish farms, wind farms and military areas (EMODnet). These show on top of a chart. |
| Depth | Depth shading: EMODnet (Europe, world), GEBCO (world), NOAA BlueTopo (US coast), CHS NONNA-10 (Canada), SHOM lidar (French coasts and islands). Seabed type for anchoring. |
| Satellite | Sentinel-2 (10 m, worldwide), USGS (USA), aerial photos of many coasts. The plugin greys out Esri World Imagery because its terms may forbid offline use. |
| Coast and land | OpenTopoMap land relief (greyed out because its server asks for no mass downloads). Seagrass, marine protected areas and marine parks. |
| Weather now | One picture of the weather now: rain radar, clouds, precipitation, tropical cyclones, US weather warnings, water level. |
| Ocean | Sea surface temperature and sea ice (one picture a day), surface currents, French tides, wave height. |

**See the sources before you download.** The [Chart source navigator](https://sea-for-friends.github.io/chartgrabber_pi/) shows every bundled source on a world chart, with a sample picture of each. The [source gallery](docs/sources-gallery.md) shows a picture, the use, the area and the credit of each source.

![The Chart source navigator: the areas of the sources on a world chart, with a sample picture.](docs/images/readme-source-navigator.png)

**No Google, Bing or Esri high-resolution imagery.** Sailors ask for these most, for reefs. These providers forbid saving their tiles, so the plugin cannot ship them. Sentinel-2 at 10 m and USGS show reef edges, banks and passes. They do not show single coral heads.

**Your own sources.** A chart source is one small `.source.json` file. The bundled sources use the same format. Put your source files into your own sources folder. The default folder is `Charts/Chart sources` in your home folder. To use another folder, choose it in Settings, row **Chart sources**. The plugin reads your folder after the bundled sources.

The plugin also reads SAS.Planet sources (`.zmp` folders). [SAS.Planet sources](docs/zmp-sources.md) tells how to install and use them.

**Sources that need a key** are not in this repository. Put the source file into your sources folder. Write your key where the file says `KEY`.

To write a source file, read the [sources guide of the Chart Grabber CLI](https://github.com/Sea-For-Friends/chart-grabber-cli/blob/main/docs/user/sources-guide.md).

Terms and credits of each source: [data/sources/README.md](data/sources/README.md).

## What you need

OpenCPN 5.10.2 or newer, on one of these systems:

- Windows 10/11: 64-bit PC
- macOS 12 or newer: Apple and Intel Macs
- Debian 12 and 13: 64-bit PC and ARM 64-bit
- Ubuntu 24.04 and 26.04: 64-bit PC and ARM 64-bit
- Raspberry Pi OS 64-bit (bookworm and trixie, which are Debian 12 and 13): ARM 64-bit
- Raspberry Pi OS 32-bit (trixie) and Debian 12 / 13 armhf: 32-bit ARM, Pi 2 and newer (not the Pi Zero, Zero W or Pi 1)
- CachyOS: 64-bit PC
- Flatpak OpenCPN from Flathub, version 5.12 (runtime 24.08) or 5.14 (runtime 25.08): 64-bit PC and ARM 64-bit

Notes:

- Ubuntu 24.04 needs OpenCPN from the OpenCPN PPA. Debian 12 gets OpenCPN from bookworm-backports.
- Flatpak: there is no plugin for OpenCPN 5.10.2, because Flathub no longer has that version. Keep your chart folder in your home folder.
- OpenCPN shows the downloaded charts (MBTiles) only with OpenGL on (Options > Display > Advanced).
- Chart Grabber does not run on OpenCPN for Android. The [user guide](docs/user-guide.md#opencpn-for-android) tells how to copy charts to a tablet.

## Install

### From the OpenCPN catalog (recommended)

Chart Grabber is in the master catalog of OpenCPN, the default catalog. The catalog has it for every system above.

1. In OpenCPN, open Options > Plugins.
2. Click **Update Plugin Catalog: master**.
3. Find **ChartGrabber** in the list. Click **Install**, then enable it.

When a new version comes out, the Plugin Manager shows **Update** for it. The [user guide](docs/user-guide.md#install-from-the-opencpn-catalog) shows these steps with a screenshot.

On OpenCPN 5.10.2, the Chart Grabber toolbar button can stay hidden until you press **OK** in Options or restart OpenCPN. Until then, right-click the chart and choose **Chart Grabber: new chart of this view...**.

### From a file (Import)

Use this if you want a file that you downloaded yourself.

1. Download the plugin file for your system from the table below.
2. In OpenCPN, open Options > Plugins and click **Import plugin...**. Pick the plugin file.
3. **Enable** the plugin, then press **OK** (or restart OpenCPN).

To update, import the new file over the old one.

**OpenCPN from Debian trixie-backports:** OpenCPN refuses the Import of the Debian 13 file. A refused Import also removes an installed Chart Grabber. Install from the catalog.

<details>
<summary><b>Plugin files of release 2026.12.9</b></summary>

Each file contains the [Chart Grabber CLI](https://github.com/Sea-For-Friends/chart-grabber-cli) 2026.12.2.

| System | Plugin file |
|---|---|
| Debian 12, 64-bit PC | [chartgrabber_pi-2026.12.9-debian-x86_64-12-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-x86_64-12-x86_64.tar.gz) |
| Debian 13, 64-bit PC | [chartgrabber_pi-2026.12.9-debian-x86_64-13-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-x86_64-13-x86_64.tar.gz) |
| Debian 12 and Raspberry Pi OS bookworm, ARM 64-bit | [chartgrabber_pi-2026.12.9-debian-arm64-12-arm64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-arm64-12-arm64.tar.gz) |
| Debian 13 and Raspberry Pi OS trixie, ARM 64-bit | [chartgrabber_pi-2026.12.9-debian-arm64-13-arm64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-arm64-13-arm64.tar.gz) |
| Ubuntu 24.04, 64-bit PC | [chartgrabber_pi-2026.12.9-debian-x86_64-12-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-x86_64-12-x86_64.tar.gz) |
| Ubuntu 24.04, ARM 64-bit | [chartgrabber_pi-2026.12.9-debian-arm64-12-arm64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-arm64-12-arm64.tar.gz) |
| Ubuntu 26.04, 64-bit PC | [chartgrabber_pi-2026.12.9-ubuntu-x86_64-26.04-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-ubuntu-x86_64-26.04-x86_64.tar.gz) |
| Ubuntu 26.04, ARM 64-bit | [chartgrabber_pi-2026.12.9-ubuntu-arm64-26.04-arm64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-ubuntu-arm64-26.04-arm64.tar.gz) |
| CachyOS, 64-bit PC | [chartgrabber_pi-2026.12.9-cachyos-x86_64-rolling-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-cachyos-x86_64-rolling-x86_64.tar.gz) |
| Windows 10/11, 64-bit PC | [chartgrabber_pi-2026.12.9-windows-x86.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-windows-x86.tar.gz) |
| Debian 12, 32-bit ARM (armhf) | [chartgrabber_pi-2026.12.9-debian-armhf-12-armhf.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-armhf-12-armhf.tar.gz) |
| Debian 13, 32-bit ARM (armhf) | [chartgrabber_pi-2026.12.9-debian-armhf-13-armhf.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-debian-armhf-13-armhf.tar.gz) |
| Raspberry Pi OS 32-bit (trixie) | [chartgrabber_pi-2026.12.9-raspbian-armhf-13-armhf.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-raspbian-armhf-13-armhf.tar.gz) |
| macOS 12 or newer, Apple and Intel | [chartgrabber_pi-2026.12.9-macos-universal.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-macos-universal.tar.gz) |
| Flatpak OpenCPN 5.12, 64-bit PC | [chartgrabber_pi-2026.12.9-flatpak-x86_64-24.08-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-flatpak-x86_64-24.08-x86_64.tar.gz) |
| Flatpak OpenCPN 5.12, ARM 64-bit | [chartgrabber_pi-2026.12.9-flatpak-aarch64-24.08-aarch64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-flatpak-aarch64-24.08-aarch64.tar.gz) |
| Flatpak OpenCPN 5.14, 64-bit PC | [chartgrabber_pi-2026.12.9-flatpak-x86_64-25.08-x86_64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-flatpak-x86_64-25.08-x86_64.tar.gz) |
| Flatpak OpenCPN 5.14, ARM 64-bit | [chartgrabber_pi-2026.12.9-flatpak-aarch64-25.08-aarch64.tar.gz](https://github.com/Sea-For-Friends/chartgrabber_pi/releases/download/v2026.12.9/chartgrabber_pi-2026.12.9-flatpak-aarch64-25.08-aarch64.tar.gz) |

The release page has the checksums. All releases: [plugin](https://github.com/Sea-For-Friends/chartgrabber_pi/releases), [Chart Grabber CLI](https://github.com/Sea-For-Friends/chart-grabber-cli/releases).

</details>

<details>
<summary><b>Updating from 2026.10.4 or older</b></summary>

Import the new plugin file over the old one. The plugin then uses the Chart Grabber CLI in its own folder. You do not need the Chart Grabber CLI that you installed separately. Keep it if your scripts use it.

Exception: maybe you chose a CLI yourself in Settings > Advanced > **Chart Grabber CLI**. Then the plugin continues to use that CLI. Click **Use default** in that row to use the CLI in the plugin.

</details>

The plugin keeps the Chart Grabber CLI in the OpenCPN plugin folder. If you choose a CLI yourself in the plugin's Settings, the plugin uses that CLI.

## Help

- **First steps:** [First chart in 2 minutes](docs/user-guide.md#first-chart-in-2-minutes).
- **Problems:** [Troubleshooting](docs/user-guide.md#troubleshooting).
- **Report a problem:** [open an issue](https://github.com/Sea-For-Friends/chartgrabber_pi/issues). Attach the log file (Settings > Advanced > **Log file** > **Open**) and the **Details** text of the strip.
- **Chart sources:** the [Chart source navigator](https://sea-for-friends.github.io/chartgrabber_pi/) shows every bundled source on a world chart.
- **What is new:** [Changelog](CHANGELOG.md).

## Credits

A separate program downloads the charts: the [Chart Grabber CLI](https://github.com/Sea-For-Friends/chart-grabber-cli). The Chart Grabber CLI is an independent port of SAS.Planet ([sasgis/sas.planet.src](https://github.com/sasgis/sas.planet.src)) to C++ and Qt. It is not an official SAS.Planet project. Thanks to the SAS.Planet authors.

[![OSS hosting by cloudsmith](https://img.shields.io/badge/OSS%20hosting%20by-cloudsmith-blue)](https://cloudsmith.com)

Package repository hosting is graciously provided by [Cloudsmith](https://cloudsmith.com).

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). `api/ocpn_plugin.h` is the header of OpenCPN (GPL-2.0-or-later). The chart source definitions in `data/sources` are CC0-1.0. See [data/sources/LICENSE](data/sources/LICENSE), [NOTICE](data/sources/NOTICE) and [PROVENANCE.md](data/sources/PROVENANCE.md).

## For developers

- How to build the plugin: [docs/build.md](docs/build.md).
- The bundled chart sources are `*.source.json` files in [data/sources](data/sources). The [sources reference of the Chart Grabber CLI](https://github.com/Sea-For-Friends/chart-grabber-cli/blob/main/docs/user/sources-reference.md) defines the format.
