// termui.h: the game's screens in the terminal (keyboard only).
//   Home: Play, Load Replay, Credits, Exit
//   Play: the game setup page (Start, Play AI, Play Local Network, Play Online)
//   Load Replay: the saved replays; watch one in the text map view, delete one
//   Credits: the scrolling credits
//   Exit: asks, then leaves the game
#pragma once

namespace TermUI {

// at program start: takes over the terminal and shows the title while the game loads.
// False when there is no terminal.
bool start();
// once per engine frame, before the frame: terminal size and keys
void service();
// once per drawn frame: handles the keys and draws the current screen
void frame();

}
