# RecompLauncher tools

A game on this SDK can be installed, set up and updated by [RecompLauncher](https://github.com/elripalda/RecompLauncher). These tools check a release for it and rehearse the release on your computer before you publish it. Each needs only `uv`.

## Check a package

```
uv run tools/launcher/check_file.py out/dist/v0.1.0-jp.3/SimsBustinOut-v0.1.0-jp.3-windows-x64.zip
```

It reads the `recomplauncher.json` of a `.zip` or `.tar.zst`. The launcher skips a file that it cannot read, and the game then loses its setup page. The last line is `PASS` and the exit code 0, or each broken rule has a `FAIL` line and the exit code is 1:

| Line starts with | Rule |
| --- | --- |
| `recomplauncher.json` | The file is beside the program, and it is JSON in UTF-8. The launcher removes a folder that holds the whole package, so in a tarball with such a folder the file belongs inside it. |
| `schema` | The file fits `recomplauncher.schema.json`, a copy of the launcher's `docs/recomplauncher.schema.json`. |
| `start.program`, `prepare.program` | The package has one of the listed programs. |
| `start.args`, `prepare.args` | `--game={input:game}` is there as one word. |
| `prepare.done` | It names `{data}/build/<program>_built.txt`, which the setup step writes last. |
| `saves`, `prepare.done`, `config`, `folders.<name>` | Each path is below `{data}`. |
| `exit_codes` | Each code is from 1 to 125, without 3, 5 and 9. A crash can come in as one of the others. |
| `settings` | With `--settings <file>`, a `settings.toml` that the game saved has every key that the manifest sets or reads. |
| `release file` | Of all files in the same folder, the name of this package fits its system best, and no other name fits equally well. So keep the files of one release, and nothing else, in that folder. |

A `.exe` in `start.program` makes it a Windows package, a `.app` a macOS package and any other program a Linux package.
For both steps, put the app beside `recomplauncher.json` in the zip. The app's `Contents/Info.plist` names the program in `CFBundleExecutable`.
It must be an executable file in `Contents/MacOS`. Its name gives the setup stamp, for example `Urbz_built.txt`.

`release_file.py` holds the launcher's rule for the last line, ported from `pick` in its `src-tauri/src/assets.rs`. When the launcher changes the rule or the schema, copy its `docs/release-file-cases.json` to `tests/launcher_file` and its schema to this folder, and run `uv run tests/run.py launcher_file`.

## Rehearse a release

Run setup on an unpacked test copy. On macOS, give it the whole app. Use only a trusted copy because the script removes its quarantine mark before each start.

```
uv run tools/launcher/setup_cases.py Urbz.app --disc urbz.iso --other bustinout.iso \
  first second kill-translate kill-compile kill-link two-at-once wrong-disc empty-file cut-image full-drive
```

Each case checks the exit code, output and processes left behind. Omit the case names to run all cases.
For `kill-update` on an app, the script changes the compiler key in a copy of the setup stamp to force a relink.
The run without `--data` uses `RECOMPLAUNCHER_DATA` so it leaves your own data alone.

`standin_site.py` answers the launcher in place of its website, from a folder on your computer:

```
releases/
  julian-perge__urbz-recomp/
    entry.json
    v0.6.0-jp.3/Urbz-v0.6.0-jp.3-macos-arm64.zip
    v0.6.0-jp.4/Urbz-v0.6.0-jp.4-macos-arm64.zip
```

Each tag folder is a release, and the one with the newest folder time is the latest. Add a folder while the launcher runs to offer an update. `entry.json` lists the game in the catalog, with the fields of the launcher's own `pc-catalog.json`:

```json
{
  "id": "local-urbz-recomp",
  "name": "Urbz recomp",
  "game": "The Urbz: Sims in the City",
  "origin": "xbox",
  "repo": "julian-perge/urbz-recomp",
  "author": "julian-perge",
  "systems": ["windows", "linux", "macos"],
  "assets": {
    "windows": "Urbz-*-windows-x64.zip",
    "linux": "Urbz-*-linux-x64.tar.zst",
    "macos": "Urbz-*-macos-arm64.zip"
  }
}
```

Start the site, then the launcher with a data folder of its own:

```
uv run tools/launcher/standin_site.py releases
uv run tools/launcher/rlctl.py start state <launcher program> --home home --api http://127.0.0.1:47820
uv run tools/launcher/rlctl.py snap state
uv run tools/launcher/rlctl.py press state down*3 a
uv run tools/launcher/rlctl.py stop state
```

`rlctl.py` drives the launcher through its test control. `snap` prints what is on the screen, `press` sends controller buttons, and `call` runs any other tool of the test control. A press always goes to the main window, so it cannot answer the quick menu that lies over a game. `--home` works on Linux and macOS only. Use Windows Sandbox for a clean start on Windows.

`click state Downloads` clicks the first enabled control whose label starts with `Downloads`.
Use `pick` for drop-down lists, for example `pick state "Frame rate limit" 60`.
HUD, Preset, Screen shape, V-Sync and Speakers use buttons. Use `click` with the label of the choice.
`wait state 90 "Ready to Play" "Try Again"` prints the first match on screen and fails if neither appears in 90 seconds.

[Rehearse on a clean Mac](clean_mac/README.md) covers the guest, the local site and the save check across an update.

## Scan a release with VirusTotal

The submit form of RecompLauncher takes a VirusTotal link for each package, and a release with links does not wait for the site's own scan. After you publish, give the files of the release to:

```
uv run tools/launcher/virustotal.py out/dist/v0.1.0-jp.3/SimsBustinOut-v0.1.0-jp.3-*.zip out/dist/v0.1.0-jp.3/*.tar.zst
```

It sends each file that VirusTotal does not have, waits for the scan, and prints one link for each file to paste into the form. The exit code is 1 when an engine flags a file. A flag on a clean file is a fault of that engine, so report it to its vendor. A file of 82 MB took 2.5 minutes.

The key is `VIRUSTOTAL_API_KEY`, from the environment or from Bitwarden Secrets Manager through `bwsecret`. The free key allows 4 requests a minute and 500 a day. The script sends one request every 16 seconds, and it does not count the requests of a day. VirusTotal shares every file with its users, so send only what is published.

## Fill in the submit form

The form is at https://recomplauncher.com/submit?platform=pc and has four steps. It reads the name, the version and the files from the latest release of the repository.

| Step | What it needs from you |
| --- | --- |
| Your Project | The link of the repository, a file name with `*` for the version for each system, and the VirusTotal links |
| Setup File | Nothing: it finds `recomplauncher.json` in each package. Check the game and the original console |
| Details and Art | The feature boxes, a summary of one line, the description, the credits, what AI tools helped with, an icon and at least one screenshot |
| Review and Send | The box about your rights |

Pictures are PNG, JPEG or WebP of at most 8 MB:

| Picture | Size | Needed |
| --- | --- | --- |
| Icon | 512x512, at least 128x128 | yes |
| Screenshots | 1 to 4, of the game in play and not of a menu | yes |
| Grid | 920x430, at least 460x215 | no |
| Backdrop | 1920x620 or larger, at least 1280x400. 3840 across fits a 4K TV | no |
| Logo | PNG with a transparent background, at least 200x60 | no |

Tick a feature box only when a run of this version showed the feature. Each game keeps the list of its boxes, with the run behind each, in its `tools/release/README.md`.

For a screenshot of an HDR display, capture the desktop as half floats and scale it by the game's HDR white. A normal capture clips it. FFmpeg does the capture with `ddagrab=output_fmt=rgbaf16`.
