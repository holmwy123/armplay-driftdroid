#pragma once

#include "video_caption.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// mkw100: records races as video files ([video] record_races, F10, Graphics; off by default).
//
// Every picture the game draws gets the time of its race step, 60 to a second, and the sound is made at the pace of
// the race. So the video is smooth and at normal speed however slowly the game runs, and no step of the race is
// skipped for it: if the encoder falls behind, the game waits. Not online, where the other players would wait too:
// there a picture is left out.
namespace RaceRecorder {

// Whether this system can make video files (race_video_file.cpp).
bool Available();
bool Enabled();
void SetEnabled(bool on);
// --race-record: as if the setting were on, for this run of the game only.
void RecordThisRun();
// Where the videos go: Recordings in the user data folder.
std::filesystem::path Folder();

struct Status {
    bool recording = false;
    uint32_t seconds = 0;    // length of the video so far
    uint64_t bytes = 0;      // size of its file so far
    uint32_t finishing = 0;  // earlier videos whose files are still being completed
    std::string notice;      // for a few seconds: why a recording did not start or ended early
};
Status CurrentStatus();

// The rest is called on the game thread, and does nothing while no race is recorded.

// After every step of a race.
void RaceStep(uint32_t raceinfo);
bool Recording();
// A line for the list of moments, a text file with the name of the video next to it: the time in the video and this
// (hle/race_moments.cpp).
void Moment(std::string_view text);
// What is written on the video from now on; empty texts: nothing.
void Caption(const VideoCaption::Text& text);
// The game leaves the race for another part of the game.
void RaceLeft();
// A frame ends now; gamePicture: with a new picture of the game in it.
void BeforePresent(bool gamePicture);
// How much sound to make now, in microseconds, when `real` have passed since the last time.
int64_t SoundMicros(int64_t real);
// Whether that goes by the race and not by the clock: then the sound is never behind for longer than it takes to make.
bool SoundFollowsRace();
// A finished block of the game's sound: 32 kHz, 16 bit big endian, right before left.
void Sound(uint32_t address, uint32_t bytes);

// The game ends: completes the videos, at most for a minute. On any thread.
void Finish();

} // namespace RaceRecorder
