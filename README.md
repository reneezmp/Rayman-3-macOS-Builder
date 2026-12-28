# Rayman 3 macOS Builder

**English** · [Français](README.fr.md)

Turn your own GOG copy of *Rayman 3: Hoodlum Havoc* into a real Mac app: no Windows, no emulator, nothing else to buy.

![The builder's window](docs/builder.png)

> **Unofficial, and a beta.** This project has no connection with Ubisoft or GOG.
> **The game is not included**, and nothing here contains any part of it. You need your own copy, [sold on GOG](https://www.gog.com/en/game/rayman_3_hoodlum_havoc).

## What you get
- A native app for Macs with Apple silicon, and for Intel Macs too if you wish
- Sharp pictures at your screen's resolution, in widescreen or in the original shape
- Game controllers, chosen and set up in the app
- 10 trophies made for this version
- Your saves on several Macs, through your own Dropbox (optional)

## What you need
- macOS 11 or later
- About 5 GB of free space while it works
- The game's **offline installer** from GOG: on gog.com, open your library, choose Rayman 3, and download the Windows installer. An installed game folder works too.
- Apple's free developer tools. If they are missing, the builder tells you. To install them, open Terminal and run:

  ```bash
  xcode-select --install
  ```

## Make your app
1. Download this project (green **Code** button, then **Download ZIP**) and open the ZIP.
2. Open **Terminal**, type `zsh` and a space, drag the file `start.sh` into the window, and press Return.
3. In the window that opens, drop the GOG installer or click **Choose…**.
4. By default the app is made for your Mac's kind of chip. Tick the box if it should work on the other kind too.
5. Click **Create the app**, and have a coffee. It takes about 2 minutes on an M4 and 7 on a small 2017 MacBook.

**Rayman 3** is then in your Applications folder. The builder works only on your Mac: it sends nothing and downloads nothing.
When you are happy with the app, **Empty the work folder** gives the space back.

**To update**, download the new version and do the same again. Your saves stay where they are.

## Good to know
- Saves and settings are in `~/Library/Application Support/Rayman 3`. Some cleaning apps delete that folder with the app, so keep a copy.
- To bring saves from the Windows version, use **Import Saves…** in the Rayman 3 menu.
- Please do not share the app you make: it contains the game.

## What is new (28 December 2026)
- On older Intel Macs, the game no longer stops at the end of one of the tower levels. If yours did, please update.
- "Game over" now darkens the whole width of a widescreen picture
- A menu for the controller's buttons: automatic, Nintendo or Xbox. It decides which button confirms and which goes back in the game's menus.

Before, on 23 December: no more coloured lines beside the black bars or the menus, imported saves that keep both copies, menus and trophies in
Brazilian Portuguese, and the same shared parts as our [Pharaoh builder](https://github.com/reneezmp/Pharaoh-macOS-Builder).

## What has been tested

| Mac | macOS | Result |
|---|---|---|
| MacBook Air, M4 | 27 | works |
| MacBook 12", 2017, Intel Core m3 | 14 (through OpenCore Legacy Patcher) | works |

The new version has been played on both.

macOS 11, 12 and 13 should work, but nobody has tried them yet. Nobody has yet played this version from beginning to end either.
If you do either, please say so in an issue, even if everything went well.

## If something goes wrong
Open an issue with your Mac's model, your macOS version, what you were doing, and the right file:
- the builder stopped: `~/Library/Logs/r3-builder.log`
- the game stopped: `~/Library/Logs/Rayman 3.log`

In Finder, choose **Go › Go to Folder…** and paste the path. **Never attach the game's files, the installer or the app.**

## How it works
The builder reads the game's Windows program on your Mac, translates its machine code to C, and compiles that with Apple's compiler.
Everything the game expects from Windows (pictures, sound, controllers, files) was written again for macOS.
More in [How it works](docs/HOW-IT-WORKS.md).

This project was made by one fan, with a lot of help from AI models, which wrote the code.

## Licence
The code in this project is under the [MIT licence](LICENSE): use it, change it, share it.
The licence does not cover the game. *Rayman* and *Rayman 3: Hoodlum Havoc* belong to Ubisoft.
