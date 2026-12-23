# Licensing

The application source, documentation, and project-owned artwork and design files are licensed under the
GNU Affero General Public License, version 3 only (AGPL-3.0-only). See [LICENSE](LICENSE) for the license text.

The [app icon](resources/icons/app-icon.png) and [DRIFTOS backdrop](resources/theme/driftos-flare.png) are
available under AGPL-3.0-only. The backdrop is copyright © 2026 hdslave. The PNGs in this repository are the
artwork used by the build. The [start-up film](resources/film/README.md) is copyright © 2026 hdslave, under the same
license.

The project started from the v2 line of [freesp16](https://github.com/freesp16/freesp16) under its AGPL option.
Earlier upstream releases keep the licenses under which they were published. See the license in the matching
source revision for an older release.

- The plug-in SDK under [`sdk/sp16-clap`](sdk/sp16-clap) is [MIT](sdk/sp16-clap/LICENSE).
- The [VHS boot-menu patch](tools/launch-transition/bootmenu-v1.3.0.patch) contains AGPL-3.0-only additions
  and context from the [GPL-3.0-or-later boot menu](https://github.com/freesp16/bootmenu/blob/v1.3.0/LICENSE).
  The stick package installs that patched menu as `autoexec.bin`, with the [GPL text](licenses/BOOTMENU-LICENSE.txt)
  and a `BOOTMENU.txt` that links its corresponding source archive. The boot menu's own release,
  named in [the pin](tools/bundled-bootmenu.tsv), carries that archive.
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
  [license file](https://github.com/hdslave/kerf/blob/v0.6.8/release-docs/LICENSES.txt) also covers the Inter font.
  Fonic and Zilla carry their own notices in `PluginDocs/`.

Each sampler release includes the corresponding DriftOS source archive, with the build scripts, editable
resources, and license notices. See [LICENSE](LICENSE) for source obligations when distributing
modified builds or offering network access to a modified version.
