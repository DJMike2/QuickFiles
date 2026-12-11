// A file's kind, type and size as people read them, from its name and metadata alone.
#pragma once

#include "constants.h"

// The extensions of a broad kind, such as "image".
const Extensions &extensions_of(const Text &kind);
// The broad kind of the files with that extension, such as "image"; "unknown" for any other.
Text kind_of(const Text &extension);
// A specific type for people, such as "PDF document" or "ZIP archive", from the name alone.
Text type_label(const Text &name, bool is_dir = false, bool executable = false);
// A byte count as people read it: "1.4 MB".
Text size_text(long long size);
