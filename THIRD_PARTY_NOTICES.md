# Third-party Notices

[LICENSE](LICENSE) preserves the original MIT grant and its exceptions.
This repository does not assign ownership of upstream code to the publisher.

| Component | Terms / source |
| --- | --- |
| Port and PortableKit patches | MIT; copyright notices retained |
| PortableKit | [TeamGDB/PortableKit](https://github.com/TeamGDB/PortableKit), pinned by `scripts/get-portablekit.sh`; preserve its LICENSE and third-party notices after fetching |
| vitaGL and local patches | GPL-3.0; `licenses/GPL-3.0.txt` and file notices |
| FFmpeg and local patch | LGPL-2.1-or-later for the selected configuration; fetched source contains the full terms |
| kubridge (optional AOT build only) | [TheOfficialFloW/kubridge](https://github.com/TheOfficialFloW/kubridge) (GPL-3.0); headers/stubs used only when built with `INFECTED_AOT_ONLY=ON` |
| Other graphics/audio dependencies | Pinned in `vita/scripts/fetch-third-party.sh`; retain their source notices when packaging |
| HDcube model | Separate restricted model license; obtained from the author, not bundled |
| Real-ESRGAN and encoding tools | See [Texture Tools](tools/texpack/README.md) for upstream links and terms |

The static-recompiled build (`infected-build` / CBOC Vita Installer) translates retail game code locally from your own disc; the port's MIT license does not permit redistributing that translated game code. Disc artwork, screenshots, texture packs and movies are separate from code licenses.

The optional Zero-PC On-Vita AOT VPK (`INFECTED_AOT_ONLY=ON`) contains zero retail game code or disc assets and compiles the player's own `infected.iso` directly on the PlayStation Vita at runtime. Any distribution of that VPK must still satisfy the GPL-3.0 (`vitaGL`) and LGPL-2.1 (`FFmpeg`) source terms.
