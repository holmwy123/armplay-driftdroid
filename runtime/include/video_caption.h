#pragma once

#include <cstdint>
#include <string>

// mkw100: writing on the pictures of a recorded video (race_recorder.cpp). They are taken before anything the runtime itself draws over
// the game, so a line that belongs in the video has to be put on it here.
namespace VideoCaption {

struct Text {
    std::string line;    // at the top, in the middle
    std::string banner;  // yellow and a little larger, for a moment in its place
    bool alarm = false;  // the line in red
    bool operator==(const Text&) const = default;
};

// On an NV12 picture without gaps. One thread only. Without a font on this system it does nothing.
void Draw(uint8_t* picture, uint32_t width, uint32_t height, const Text& text);

} // namespace VideoCaption
