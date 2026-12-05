# DS VN Engine v2 (MADE WITH CLAUDE CODE)

Visual novel player for Nintendo DS / DSi homebrew + a converter for your own Ren'Py games.
Includes an original demo story (music, 2 characters on screen, poem minigame, effects).

## Features
Backgrounds, up to 6 characters on screen at once, streamed music (SD), choices (touch/D-pad),
variables + comparisons, persistent variables (`p_*`), save/load, poem word minigame,
effects (`shake`, `flash`, `glitch`), file tricks (`delfile`, `writefile`, `ifexists`).

## 1. Build the .nds (free, nothing to install)
1. Make a free GitHub account, create a new repository.
2. Upload everything from this folder (keep `.github/workflows/build.yml`).
3. Actions tab -> "Build NDS" -> wait ~2 min -> download artifact `dsvn-nds` -> unzip -> `dsvn.nds`.
If it fails, open the failed run, copy the red error text and send it to me.

## 2. Put it on the DS / DSi
1. Copy `dsvn.nds` to the SD card.
2. Copy `sdcard/vn/` to the SD card ROOT -> `/vn/script.vns`, `/vn/bg`, `/vn/spr`, `/vn/mus`, `/vn/poem.txt`.
3. DSi: run it from TWiLight Menu++. DS/DS Lite: flashcart.
4. PC test first: melonDS (set its SD/DLDI folder to the folder containing `vn/`).
Controls: A/touch next, D-pad+A or touch for choices, START save, SELECT load.

## 3. Convert your own copy of a Ren'Py game
Install: Python 3, `pip install pillow unrpa unrpyc`, and ffmpeg (on PATH).
1. Get the game yourself (DDLC is free at ddlc.moe) and extract it.
2. `unrpa` each `.rpa` file in `game/` (scripts, images, audio) so the folders exist on disk.
3. `unrpyc` the `.rpyc` files so `game/*.rpy` appear.
4. `python3 tools/convert.py path/to/game out_game/vn --player-name YourName`
5. Copy `out_game/vn` to the SD card root (replace the demo).
Read the report it prints. Hand-edit `script.vns` for anything skipped.
Don't redistribute converted game files; share only the engine and converter.

## Script commands
label, bg, show TAG FILE [X], hide TAG|all, say Name|text, choice/opt/endchoice, jump,
set/add VAR N|VAR, if VAR N LABEL, cmp A OP B LABEL, music NAME|stop, wait N, shake N AMT,
flash N, glitch N, poem ROUNDS (-> sPoint nPoint yPoint), delfile F, writefile F text, ifexists F LABEL, end.
