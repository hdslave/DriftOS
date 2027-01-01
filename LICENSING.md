# Licensing

The application source, documentation, and project-owned artwork and design files are licensed under the
GNU Affero General Public License, version 3 only (AGPL-3.0-only). See [LICENSE](LICENSE) for the license text.

The [app icon](resources/icons/app-icon.png), the [start picture](resources/boot/splash.png) made from it, and the
[DRIFTOS backdrop](resources/theme/driftos-flare.png) are available under AGPL-3.0-only. The backdrop is
copyright © 2026 hdslave. The [CLOUD POP backdrop](resources/theme/cloud-pop.png) was generated with OpenAI
ImageGen for DriftOS. The backdrop and [Bubble Pop beat frames](resources/theme/cloud-pop-beats.png) are
included under AGPL-3.0-only. The build uses the PNGs in this repository. The [start-up film](resources/film/README.md) is copyright © 2026 hdslave, under the same license.

The project started from the v2 line of [freesp16](https://github.com/freesp16/freesp16) under its AGPL option.
Earlier upstream releases keep the licenses under which they were published. See the license in the matching
source revision for an older release.

- The plug-in SDK under [`sdk/sp16-clap`](sdk/sp16-clap) is [MIT](sdk/sp16-clap/LICENSE).
- The [launcher](https://github.com/PimpMySP16/sp16-bootloader) in `boot/`, a separate program that the stick has as `autoexec.bin`, combines EMBER16's
  boot launcher (Copyright (C) 2026 the EMBER16 authors, AGPL-3.0), parts of the
  [freesp16 boot menu](https://github.com/freesp16/bootmenu/blob/v1.3.0/LICENSE) (GPL-3.0-or-later,
  [text](licenses/BOOTMENU-LICENSE.txt)) and DriftOS's additions (AGPL-3.0-only). Section 13 of both licenses allows the
  combination, and each file names its origin. Its source ships in every release's source archive.
- Third-party components keep the licenses listed in [THIRD_PARTY.md](THIRD_PARTY.md). The stick includes
  both ISC notices for LV2 and Serd. Development packages also hold the standalone executable, alongside
  `driftos-<version>-lv2-notices.txt`.
- 2000 MODE's amp envelope (`src/model/Mode2000Envelope.{h,cpp}`, `src/engine/mod/Mode2000AmpEnvelope.{h,cpp}` and
  their test) is ported from
  [VMPC2000XL](https://github.com/izzyreal/mpc/tree/e1cb01f1b61730514da4286c516e71211e5ca313) and stays
  GPL-3.0-only ([license](licenses/VMPC2000XL-LICENSE.txt); VMPC ships the GPLv3 text and names no version, and the
  port takes version 3), combined with the application under section 13 of both
  licenses.
- The bundled CLAP plug-ins are separate programs. [THIRD_PARTY.md](THIRD_PARTY.md#bundled-sp-16-plug-ins)
  lists the modules distributed under the
  [hdslave Plug-in License](LICENSE-hdslave-plugins.txt). Kerf's code is MIT licensed. Its
  [license file](https://github.com/hdslave/kerf/blob/v0.7.0/release-docs/LICENSES.txt) also covers the Inter font.
  Fonic and Zilla carry their own notices. All of them are in `apps/driftos/LICENSES.txt` on the stick.

Each sampler release includes the corresponding DriftOS source archive, with the build scripts, editable
resources, and license notices. See [LICENSE](LICENSE) for source obligations when distributing
modified builds or offering network access to a modified version.
