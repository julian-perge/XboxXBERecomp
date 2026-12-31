# RecompLauncher tools

A game on this SDK can be installed, set up and updated by [RecompLauncher](https://github.com/elripalda/RecompLauncher). These tools check a release for it and rehearse the release on your computer before you publish it. Each is a command of `recomp`, which needs [Blood](https://github.com/anomalyco/blood) to build and nothing else to run but `curl`. Start them in the SDK or in a game folder.

## Check a package

```
blood run recomp.main -- launcher check-file out/dist/v0.1.0-jp.3/SimsBustinOut-v0.1.0-jp.3-windows-x64.zip
```

It reads the `recomplauncher.json` of a `.zip` or `.tar.zst`. The launcher skips a file that it cannot read, and the game then loses its setup page. The report has a line for each rule below and a verdict line. The exit code is 0 when no rule is broken and 1 when one is. A rule that an earlier failure hides could not be judged:

| Rule | What it asks |
| --- | --- |
| `recomplauncher.json` | The file is beside the program, and it is JSON in UTF-8. The launcher removes a folder that holds the whole package, so in a tarball with such a folder the file belongs inside it. |
| `schema` | The file fits `recomplauncher.schema.json`, a copy of the launcher's `docs/recomplauncher.schema.json`. |
| `start.program`, `prepare.program` | The package has one of the listed programs. |
| `start.args`, `prepare.args` | `--game={input:game}` is there as one word. |
| `prepare.done` | It names `{data}/build/<program>_built.txt`, which the setup step writes last. |
| `saves`, `prepare.done`, `config`, `folders` | Each path is below `{data}`. |
| `exit_codes` | Each code is from 1 to 125, without 3, 5 and 9. A crash can come in as one of the others. |
| `settings` | With `--settings <file>`, a `settings.toml` that the game saved has every key that the manifest sets or reads. |
| `release_file` | Of all files in the same folder, the name of this package fits its system best, and no other name fits equally well. So keep the files of one release, and nothing else, in that folder. |

A `.exe` in `start.program` makes it a Windows package, a `.app` a macOS package and any other program a Linux package.
For both steps, put the app beside `recomplauncher.json` in the zip. The app's `Contents/Info.plist` names the program in `CFBundleExecutable`.
It must be an executable file in `Contents/MacOS`. Its name gives the setup stamp, for example `Urbz_built.txt`.

`tools/blood/core/release_file.blood` holds the launcher's rule for the last line, ported from `pick` in its `src-tauri/src/assets.rs`. When the launcher changes the rule or the schema, copy its `docs/release-file-cases.json` to `tests/launcher` and its schema to this folder, and run `blood run recomp.main -- test launcher`. A keyword of the schema that the check does not know stops it, so a new schema cannot pass unread.

`check_file.py` and `release_file.py` in this folder are the old form of the check. The release tools of the games still start them.

## Rehearse a release

Run setup on an unpacked test copy. On macOS, give it the whole app. Use only a trusted copy because the command removes its quarantine mark before each start.

```
blood run recomp.main -- launcher setup-cases Urbz.app --disc urbz.iso --other bustinout.iso
```

Each case checks the exit code, the output and the processes left behind. Name cases after the game to run only those:

| Case | What happens | Exit code of the setup |
| --- | --- | --- |
| `first` | An empty data folder | 0 |
| `second` | The same folder again. `Already built` is the only line | 0 |
| `kill-translate`, `kill-compile`, `kill-link` | The setup is killed in that step, then runs again | 0 for the second run |
| `kill-update` | A relink is killed, with `--data` and without it. Then both rebuild | 0 for the second run |
| `two-at-once` | Two setups of one folder at the same time | 0 and 0 |
| `wrong-disc` | The image of `--other` | 2 |
| `empty-file` | A file of 0 bytes as the image | 2 |
| `cut-image` | The first 3 GB of the image | 2 |
| `only-xbe` | A folder with only `default.xbe` and a file that Finder makes | 2 |
| `read-only` | A data folder, or one folder in it, that cannot be written. Not on Windows | 6 |
| `full-drive` | A small drive that fills up while it compiles, then has room again | 5, then 0 |

`full-drive` needs an empty drive with 1.1 to 2 GB. On macOS the command makes one. On another system `--small-drive` names its folder. A system can give the space of a deleted file back late, so the second run waits until the drive takes a byte again. When that takes over 10 seconds, the case could not be judged.
For `kill-update` on an app, the command changes the compiler key in a copy of the setup stamp to force a relink.
The run without `--data` uses `RECOMPLAUNCHER_DATA` so it leaves your own data alone.

`launcher site` answers the launcher in place of its website, from a folder on your computer:

```
releases/
  julian-perge__urbz-recomp/
    entry.json
    v0.6.0-jp.3/Urbz-v0.6.0-jp.3-macos-arm64.zip
    v0.6.0-jp.4/Urbz-v0.6.0-jp.4-macos-arm64.zip
```

Each tag folder is a release, and the one with the newest folder time is the latest. Add a folder while the launcher runs to offer an update. A `release.json` in a tag folder can set `prerelease`, `published_at` and `body`. `entry.json` lists the game in the catalog, with the fields of the launcher's own `pc-catalog.json`:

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
blood run recomp.main -- launcher site releases
blood run recomp.main -- launcher ctl start state <launcher program> --home home --api http://127.0.0.1:47820
blood run recomp.main -- launcher ctl snap state
blood run recomp.main -- launcher ctl press state down*3 a
blood run recomp.main -- launcher ctl stop state
```

`launcher site` prints each request. `--catalog live` starts from the real list of games, and `--catalog <file>` from a list of yours.

`launcher ctl` drives the launcher through its test control. `snap` prints what is on the screen, `press` sends controller buttons, and `call` runs any other tool of the test control. A press always goes to the main window, so it cannot answer the quick menu that lies over a game. `--home` works on Linux and macOS only. It sets `HOME` and the XDG folders. The frameworks of macOS take the home folder from `CFFIXED_USER_HOME`, so add `--env CFFIXED_USER_HOME="$PWD/home"` there, or they can write into your own `~/Library`. Use Windows Sandbox for a clean start on Windows.

`click state Downloads` clicks the enabled control with the label `Downloads`, or else the one whose label starts with it. When more than one fits, it clicks none and lists them with their refs. Click one of those with `call state ui_click '{"ref": "<ref>"}'`. HUD, Preset, Screen shape, V-Sync and Speakers use buttons, and some of their choices have the same label.
Use `pick` for drop-down lists, for example `pick state "Frame rate limit" 60`.
`wait state 90 "Ready to Play" "Try Again"` prints the first match on screen and fails if neither appears in 90 seconds.

Each click, wait, press and call is a line in `state/log.jsonl`, with its time, the screen before a click and the result. A second `click` on the same control fails when the screen did not change since the first one. Find out why the first click did nothing before you go on.

[Rehearse on a clean Mac](clean_mac/README.md) covers the guest, the local site and the save check across an update.

## Fill in the submit form

The form is at https://recomplauncher.com/submit?platform=pc and has four steps. It reads the name, the version and the files from the latest release of the repository.

| Step | What it needs from you |
| --- | --- |
| Your Project | The link of the repository, and a file name with `*` for the version for each system |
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
