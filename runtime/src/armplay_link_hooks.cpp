// (Empty on purpose.) This file once wrapped two of the game's functions for the Link race and called the game's own code from the
// wrappers, but the build leaves out the game's code of any function the engine replaces, so the game stopped at start-up
// (2026-12-16). A phone that updates the engine's sources keeps files that were removed, so the file stays, empty, to replace the
// old one there. The Link race now runs from the pad read (pad.cpp, armplay_link.cpp).
