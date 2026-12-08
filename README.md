# Generals - Terminal Edition

![Alt Text](game/screenshot.gif)

**NOT FOR THE FAINT HEARTED**. The Generals real time strategy game, but played in a terminal window with text graphics and the keyboard (**NO MOUSE**). If you want to punish yourself, it has a steep learning curve (but very addictive). It runs the same on macOS, Linux, and Windows and needs nothing but a C++ compiler: no libraries, no installers, no legacy programs, and nothing is written into your computer outside this repo's folder. The game includes online multiplayer (all online users must run this same game to see and play with each other).

Based on the Command & Conquer Generals Zero Hour source code released by [Electronic Arts](https://github.com/electronicarts/CnC_Generals_Zero_Hour).

## 1. Install:

**A. Install a C++ compiler (once):**

| System  | How                                                                                                                      |
|---------|--------------------------------------------------------------------------------------------------------------------------|
| Windows | Download [w64devkit](https://github.com/skeeto/w64devkit/releases) (the `.zip` or `.exe`) and unzip it to `C:\w64devkit` |
| macOS   | In Terminal: `xcode-select --install`                                                                                    |
| Linux   | Debian/Ubuntu: `sudo apt install g++` · Fedora: `sudo dnf install gcc-c++` · Arch: `sudo pacman -S gcc`                  |

**B. Download and Play:**

Download this repo (the green **Code** button, then **Download ZIP**, and unzip it), then:

| System        | Start the game                                                                  |
|---------------|---------------------------------------------------------------------------------|
| Windows       | Double-click `play.bat` (or run it in Windows Terminal by typing `.\play.bat `) |
| macOS / Linux | In a terminal, in the folder: `./play.sh`                                       |

> Note: The first start compiles and builds the game (takes a few minutes, but only once), then the game starts faster every time. Make the terminal window full screen.

## 2. Reference Manual:

Here you can find a [Reference](game/reference.pdf) document to all the buildings, units, upgrades, and powers.

## 3. The Map:

Black radar screen. White line: the map's edge. Green lines: hills. Brown hatching: ridges (infantry and aircraft only). Blue: water (cross on the white bridges). Dotted grey: roads. Gold `$ Stash` and `$ Oil`: money. Buildings are outlined in their owner's colour; units are their kind's symbol with a line showing where they face.

## 4. Keys:

**Menus:** arrows move · Enter chooses · ← → change a setting · Esc goes back.

**Replays:** arrows scroll · + − zoom · Space pause · F fast · Esc leave · D deletes one.

**Battle:**

| Key                                        |                                                                                                                        |
|--------------------------------------------|------------------------------------------------------------------------------------------------------------------------|
| Arrows                                     | Move the cursor; the map scrolls with it (I J K L: bigger steps)                                                       |
| Page Up/Down, Home, End (Mac: fn + arrows) | Move the map                                                                                                           |
| = − 0                                      | Zoom in · zoom out · whole map                                                                                         |
| Space                                      | Select under the cursor · twice: all of that kind on screen · three times: all of that kind                            |
| ! @ # ...                                  | A kind of unit (its symbol in the list on the right): the closest · twice: all on screen · three times: all            |
| Tab                                        | The next closest unit of the same kind (or the next building)                                                          |
| M                                          | Box select: M, move the cursor, Space                                                                                  |
| Enter                                      | The natural order at the cursor: move, attack, gather, build, repair, enter. Nothing selected: tells you what is there |
| Q W E R T / A S D F G / Z X C V B          | The commands in the bottom bar (gold: possible now; grey: not yet). Nothing selected: your buildings ( [ ] more)       |
| [ ]                                        | More commands (builders have a second page) · nothing selected: more of your buildings                                 |
| R (while placing a building)               | Turn it (the > < ^ v gap shows where its units come out)                                                               |
| F · G · V · B (units)                      | Formation · waypoint · fire at the ground · scatter                                                                    |
| C (a building)                             | Repair it. Q on a building still being built: cancel it (the unbuilt part is paid back)                                |
| *                                          | The general's powers: its letter shows what it does, Enter takes it, Enter again uses it (then the place, Enter)       |
| N                                          | Go to where you are attacked                                                                                           |
| H                                          | Go to your headquarters                                                                                                |
| 1-9 · Y then 1-9                           | Select a group (twice: go there) · save the selection as a group                                                       |
| Backspace                                  | Cancel the last thing being trained                                                                                    |
| P                                          | Pause                                                                                                                  |
| Esc                                        | Cancel · then the menu (resume, surrender, leave)                                                                      |

# Notice:

This is a modified version of the source code released by Electronic Arts Inc.
under the GNU General Public License v3. Modified December 2026.

This modified version is released under the GNU General Public License v3 with
Electronic Arts' additional terms under GPL section 7. The full license and those
terms are in [LICENSE.md](LICENSE.md).

This version is not the original program and is not affiliated with, associated
with, or endorsed by Electronic Arts Inc.
