#ifndef BSD_ID_PATHS_H
#define BSD_ID_PATHS_H

#include <stdbool.h>
#include <stdint.h>

// The paths of the objects whose file IDs the emulation has handed to this process, for fsgetpath().

// longer host paths are not remembered
#define DARLING_ID_PATH_MAX 360

// Remembers that the object (dev, ino) was found at `host_path`. A path that is not absolute is ignored.
void darling_id_paths_note(uint64_t dev, uint64_t ino, const char* host_path);

// The host path last remembered for the object, which may have changed since. `out` takes DARLING_ID_PATH_MAX bytes.
bool darling_id_paths_get(uint32_t dev, uint64_t ino, char* out);

// Follows a rename made by this process: rewrites `from` and the paths below it to `to`.
void darling_id_paths_renamed(const char* from, const char* to);

#endif // BSD_ID_PATHS_H
