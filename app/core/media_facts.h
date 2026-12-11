// What a picture, video or sound file says about itself besides what it shows or plays.
//
// A camera writes when and with what a photo was taken; a recorder writes a clip's length and often
// its own name; a music file carries its title, artist and album. These are read from the file's
// header only, never by decoding it, and a file that cannot be read simply has no facts.
#pragma once

#include "core.h"

// The facts of a video or sound file, from the part of the program that can open recordings.
using RecordingFacts = std::function<Text(const Text &path, bool video)>;

// One line of facts for a picture, video or sound file; "" for any other file or none found.
Text media_facts(const Text &path, const Text &extension, const RecordingFacts &recording_facts = nullptr);
// The camera a line of facts names after "camera: ", up to the next comma; "" when it names none.
Text camera_named(const Text &facts);
