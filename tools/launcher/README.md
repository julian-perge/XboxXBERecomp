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

A `.exe` in `start.program` makes it a Windows package, any other program a Linux package. A macOS `.app` is not supported.

`release_file.py` holds the launcher's rule for the last line, ported from `pick` in its `src-tauri/src/assets.rs`. When the launcher changes the rule or the schema, copy its `docs/release-file-cases.json` to `tests/launcher_file` and its schema to this folder, and run `uv run tests/run.py launcher_file`.

## Rehearse a release

`standin_site.py` answers the launcher in place of its website, from a folder on your computer:

```
releases/
  julian-perge__urbz-recomp/
    entry.json
    v0.6.0-jp.3/Urbz-v0.6.0-jp.3-windows-x64.zip
    v0.6.0-jp.4/Urbz-v0.6.0-jp.4-windows-x64.zip
```

Each tag folder is a release, and the one with the newest folder time is the latest. Add a folder while the launcher runs to offer an update. `entry.json` lists the game in the catalog, with the fields of the launcher's own `pc-catalog.json`:

```json
{
  "id": "local-urbz",
  "name": "Urbz recomp",
  "game": "The Urbz: Sims in the City",
  "origin": "xbox",
  "repo": "julian-perge/urbz-recomp",
  "author": "julian-perge",
  "systems": ["windows", "linux"],
  "assets": {"windows": "Urbz-*-windows-x64.zip", "linux": "Urbz-*-linux-x64.tar.zst"}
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
