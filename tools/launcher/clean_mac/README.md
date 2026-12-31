# Rehearse an update on a clean Mac

Use an Apple silicon Mac with [Lima](https://lima-vm.io/docs/usage/guests/macos/) and [Blood](https://github.com/anomalyco/blood) on the host.
Check that `limactl screenshot --help` works for [guest pictures](https://lima-vm.io/docs/reference/limactl_screenshot/).
The guest has no Homebrew, Xcode or Command Line Tools. The launcher and game run in a disposable clone.
Run the commands here in the SDK on the host. Build the tools once, because the guest gets the same program:

```sh
blood build recomp.main -o out/recomp
```

## Make macbase once

Use the macOS 27 template with a display and no shared home folder.

```sh
limactl create --name=macbase --memory=8 --mount-none template:macos-27
limactl start macbase
```

Log in to the guest with the local user Lima made. Lima keeps the initial password in the guest's `~/password`. Keep it out of logs.
Read each setup page before choosing an option. Skip Apple Account sign-in, leave FileVault off and choose a local password.
In System Settings, Users & Groups, turn on automatic login for the guest user.
The commands use Lima's shell and display. They need no Remote Management access.
Restart the guest once and check that it reaches the desktop or Setup Assistant on its own.
Stop it with `limactl stop macbase` before copying any tools or games.

## Start a fresh clone

Never restart a clone. Make a new one instead. Use `launcher vm assistant` only on the first boot.
On later boots, ending Setup Assistant logged the guest out in two of three trials. The launcher then reported "the window never answered".

```sh
export GUEST=launcher-test
limactl clone macbase "$GUEST"
limactl start "$GUEST"
out/recomp launcher vm shot login.png
```

`limactl start` returns before automatic login finishes. Inspect `login.png` and repeat `out/recomp launcher vm shot login.png` until the desktop appears, possibly behind Setup Assistant.
Only then run the following commands.

```sh
out/recomp launcher vm assistant
out/recomp launcher vm shot desktop.png
out/recomp launcher vm sh 'sw_vers; xcode-select -p || echo "No developer directory"'
```

The assistant can return at login. The command ends its process inside the clone without clicking any page.
Check the picture for a desktop. Read any remaining dialog in the foreground before acting on it.
Keep the host unlocked while you need the guest window.

## Stage the test files

Use a local copy of the RecompLauncher disk image, your own disc image and the [local release tree](../README.md#rehearse-a-release).
For each project, start with just the older tag. Use `local-urbz-recomp` or `local-bustinout-recomp` as the catalog ID so the save and quit commands find it.
Include `macos` in `systems` and the matching zip pattern in `assets`. Keep disc images outside `releases`.

```sh
stage=$(mktemp -d)
mkdir "$stage/share"
cp out/recomp RecompLauncher*.dmg game.iso "$stage/share/"
cp -R releases "$stage/share/"
limactl copy -r "$stage/share" "$GUEST":/Users/Shared/
out/recomp launcher vm start
out/recomp launcher vm rl snap --text
```

Start once per clone. The guest runs a copy of the launcher from `~/lab` and serves the releases on loopback.
Use trusted test files only. The command removes the quarantine mark from the launcher copy before it starts.
Check `~/lab/site.log` and `~/lab/state/launcher-output.txt` in the guest if startup fails.
If `launcher vm start` fails, make a new clone before trying again.

## Check setup and an update

Open the page of the game in the local catalog. The home page can show "Details" twice, and `click` refuses a label that two controls have:

```sh
out/recomp launcher vm rl call ui_navigate '{"page": "game", "id": "local-urbz-recomp"}'
```

Click Add to Library, then Install.
In the guest file picker, choose `/Users/Shared/share/game.iso` and run Easy Setup.
Click Game Settings. Use `snap --text` to read the labels on each page. Try two choices and check that they stick.

```sh
out/recomp launcher vm rl pick "Frame rate limit" 60
out/recomp launcher vm rl pick Window Borderless
out/recomp launcher vm rl snap --text
out/recomp launcher vm rl click Play
out/recomp launcher vm shot game.png
```

Play to a save. Take a picture of the guest display to include menus and the HUD.
For builds with the virtual controller, `quit` presses both sticks and confirms the prompt. Otherwise quit in the game.
Use `bustinout` in place of `urbz` for the other game.

```sh
out/recomp launcher vm quit urbz
out/recomp launcher vm hashes urbz >before.txt
limactl copy -r v0.6.0-jp.4 "$GUEST":/Users/Shared/share/releases/julian-perge__urbz-recomp/
out/recomp launcher vm sh 'touch /Users/Shared/share/releases/julian-perge__urbz-recomp/v0.6.0-jp.4'
out/recomp launcher vm rl click Downloads
out/recomp launcher vm rl click "Check for Updates"
```

The new tag folder needs a later modification time. Use the game page to install the update.
Choose Finish the Update if offered. Check the hashes before playing again, then load the same save.

```sh
out/recomp launcher vm rl wait 90 "Ready to Play"
out/recomp launcher vm hashes urbz >after.txt
diff -u before.txt after.txt
out/recomp launcher vm rl click Play
```

Check the installed app with `codesign --verify --strict` after each install and setup.
The log of the clicks and waits is `~/lab/state/log.jsonl` in the guest. Save it with your evidence outside the guest, quit the game and end the rehearsal.

```sh
out/recomp launcher vm rl stop
limactl stop "$GUEST"
limactl delete "$GUEST"
```
