# Contributing

Thanks for helping. A few things to know first:

- **The protocol lives in [OEPL2_Protocol](https://github.com/OpenEPaperLink/OEPL2_Protocol).** A change to what goes
  over the air or the link starts there (an issue or pull request), so that every AP, tag and coordinator stays in step.
  Bug fixes and changes inside the AP need nothing there.
- **Test on hardware.** Say in the pull request which chips you tested on (C6, H2, MG24, MG21), with which tags, and what you
  measured. Timing changes (bursts, pacing, the chunk cache) need a measurement before and after; the coordinator's AP
  statistics (`link_bad`, block waits) are a good start.
- **Keep the OEPL1 bridge apart.** It lives in `oepl1.c` behind three hooks, so it can be dropped later.
- **Put features in `core/`**, so every platform gets them at once, and add them to [docs/features.md](docs/features.md).
  A new platform or board: [docs/porting.md](docs/porting.md).
- **Run `tests/run.sh`** after changes in `core/`.
- **Style:** as the code around it; C, 4 spaces, about 120 columns, comments that say why.
- **Releases** are made by the maintainers ([docs/releases.md](docs/releases.md)): you don't bump the version.

By contributing you agree that your contribution is licensed under the repository's license (GPL-3.0-or-later with
the additional permission in [LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md)).
