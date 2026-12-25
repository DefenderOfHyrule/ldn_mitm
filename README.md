# ldn_mitm-slp

A mitm kip modified from fs_mitm.

ldn_mitm implements LAN connectivity by replacing the system's ldn service.

The original ldn service is only responsible for calling the WiFi service to scan and connect to nearby Switch. ldn_mitm uses the LAN UDP to emulate this scanning process. Therefore ldn_mitm is usually used with [`switch-lan-play`](https://github.com/spacemeowx2/switch-lan-play). A configuration tutorial can be found on the [Nintendo Homebrew LAN-Play guide](https://lan-play.nintendohomebrew.com/setup.html).

## Compatibility with newer/future Atmosphère and firmware versions

ldn_mitm-slp (ldn_mitm-libnx and ldn_mitm compiled against Atmosphere-libs in this branch) does **not** need to be recompiled for every Atmosphère release.

This project has been a long-term project of mine that has completely removed the dependency on Atmosphère-libs, but it can technically always break if the structure of stratosphere is updated in the future, so this does not mean that ldn_mitm is *completely* "future proof". 

## Features

Besides the "future proofing" of ldn_mitm, this project also has additional functionality. The "slp" in this project's name stands for switch-lan-play, and this project includes the ability to connect to remote lan-play servers on-console by forwarding packets using a relay built into ldn_mitm, so there is theoretically no longer a need for an external device to run the lan-play client.

You can also change the MTU size of the packets sent via the relay using the ldn_mitm-config homebrew app or the accompanying tesla menu overlay. You can also set the Wi-Fi MTU from aforementioned homebrew app/tesla menu overlay, as some projects do have issues with the official ldn behavior of HOS (where the MTU size is raised when entering ldn sessions and lowered when closing them).

Most stuff has been tested pretty thoroughly, but there is still a possibility for bugs to show up during public testing. If you do encounter bugs, please submit an issue [here](https://github.com/DefenderOfHyrule/ldn_mitm/issues).

## Development

This branch contains two "variants" of ldn_mitm, the normal ldn_mitm and ldn_mitm-libnx. ldn_mitm-libnx is fully "decoupled" from Atmosphere-libs while ldn_mitm still requires you to compile against stratosphere, but both variants are technically firmware version- and Atmosphere-libs agnostic.

### Using devkitPro

1. Install [`devkitPro`](https://devkitpro.org/wiki/Getting_Started) and install `switch-dev`, `libnx` and `switch-libjpeg-turbo` using `dkp-pacman`.

2. Run `make` to build the regular ldn_mitm and `make libnx` to build ldn_mitm-libnx.

3. The versions of ldn_mitm, ldn_mitm-config and the overlay are set at the top of the root `Makefile`. They can also be overridden per build, for example `make OVERLAY_VERSION=1.2.0`.

Licensing
=====

This software is licensed under the terms of the GPLv2, with exemptions for specific projects noted below.

You can find a copy of the license in the [LICENSE file](LICENSE).

Exemptions:
* The [yuzu Nintendo Switch emulator](https://github.com/yuzu-emu/yuzu) and the [Ryujinx Team and Contributors](https://github.com/orgs/Ryujinx) are exempt from GPLv2 licensing. They are permitted, each at their individual discretion, to instead license any source code authored for the ldn_mitm project as either GPLv2 or later or the [MIT license](https://github.com/Atmosphere-NX/Atmosphere/blob/master/docs/licensing_exemptions/MIT_LICENSE). In doing so, they may alter, supplement, or entirely remove the copyright notice for each file they choose to relicense. Neither the ldn_mitm project nor its individual contributors shall assert their moral rights against any of the aforementioned projects.
* [Nintendo](https://github.com/Nintendo) is exempt from GPLv2 licensing and may (at its option) instead license any source code authored for the ldn_mitm project under the Zero-Clause BSD license.

