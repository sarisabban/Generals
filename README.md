# Command and Conquer Generals Zero Hour - Terminal Edition

Command and Conquer's Generals game's Zero Hour upgrade, but played in a terminal window with text graphics and the keyboard. It runs the same on macOS, Linux, and Windows and needs nothing but a C++ compiler: no libraries, no installers, and nothing is written outside this repo's folder.

Played with the keyboard only, so expect a short learning curve: keep the key table below open for your first games.

Based on the Command & Conquer Generals Zero Hour source code released by [Electronic Arts](https://github.com/electronicarts/CnC_Generals_Zero_Hour).

## 1. Install a C++ compiler (once)

| System  | How                                                                                                                      |
|---------|--------------------------------------------------------------------------------------------------------------------------|
| Windows | Download [w64devkit](https://github.com/skeeto/w64devkit/releases) (the `.zip` or `.exe`) and unzip it to `C:\w64devkit` |
| macOS   | In Terminal: `xcode-select --install`                                                                                    |
| Linux   | Debian/Ubuntu: `sudo apt install g++` · Fedora: `sudo dnf install gcc-c++` · Arch: `sudo pacman -S gcc`                  |

## 2. Download and Play

Download this repo (the green **Code** button, then **Download ZIP**, and unzip it), then:

| System        | Start the game                                                                  |
|---------------|---------------------------------------------------------------------------------|
| Windows       | Double-click `play.bat` (or run it in Windows Terminal by typing `.\play.bat `) |
| macOS / Linux | In a terminal, in the folder: `./play.sh`                                       |

The first start builds the game (a few minutes, once), then the game starts. Make the terminal window full screen.

## 3. The Map

Black radar screen. White line: the map's edge. Green lines: hills. Brown hatching: ridges (infantry and aircraft only). Blue: water (cross on the white bridges). Dotted grey: roads. Gold `$ Stash` and `$ Oil`: money. Buildings are outlined in their owner's colour; units are their kind's symbol with a line showing where they face.

## 4. Keys

**Menus:** arrows move · Enter chooses · ← → change a setting · Esc goes back

**Replays:** arrows scroll · + − zoom · Space pause · F fast · Esc leave · D deletes one.

**Battle:**

| Key                                        |                                                                                                                        |
|--------------------------------------------|------------------------------------------------------------------------------------------------------------------------|
| Arrows                                     | move the cursor; the map scrolls with it (I J K L: bigger steps)                                                       |
| Page Up/Down, Home, End (Mac: fn + arrows) | move the map                                                                                                           |
| = − 0                                      | zoom in · zoom out · whole map                                                                                         |
| Space                                      | select under the cursor · twice: all of that kind on screen · three times: all of that kind                            |
| ! @ # ...                                  | a kind of unit (its symbol in the list on the right): the closest · twice: all on screen · three times: all            |
| Tab                                        | the next closest unit of the same kind (or the next building)                                                          |
| M                                          | box select: M, move the cursor, Space                                                                                  |
| Enter                                      | the natural order at the cursor: move, attack, gather, build, repair, enter. Nothing selected: tells you what is there |
| Q W E R T / A S D F G / Z X C V B          | the commands in the bottom bar (gold: possible now; grey: not yet). Nothing selected: your buildings ( [ ] more)       |
| [ ]                                        | more commands (builders have a second page) · nothing selected: more of your buildings                                  |
| R (while placing a building)               | turn it (the > < ^ v gap shows where its units come out)                                                               |
| F · G · V · B (units)                      | formation · waypoint · fire at the ground · scatter                                                                    |
| C (a building)                             | repair it. Q on a building still being built: cancel it (the unbuilt part is paid back)                                |
| *                                          | the general's powers: its letter shows what it does, Enter takes it, Enter again uses it (then the place, Enter)       |
| N                                          | go to where you are attacked                                                                                           |
| H                                          | go to your headquarters                                                                                                |
| 1-9 · Y then 1-9                           | select a group (twice: go there) · save the selection as a group                                                       |
| Backspace                                  | cancel the last thing being trained                                                                                    |
| P                                          | pause                                                                                                                  |
| Esc                                        | cancel · then the menu (resume, surrender, leave)                                                                      |