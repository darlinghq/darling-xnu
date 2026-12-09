/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling extension, not macOS behaviour: recognising a classic Mac OS
 * application at execve() time, so that it can be started by its path.
 *
 * On macOS the kernel does not execute a PEF file or a 68k application (execve fails), and
 * LaunchServices runs it through LaunchCFMApp. Darling's users mostly work in a shell, so
 * sys_execve() hands such a file to LaunchCFMApp itself. This is only done for a file that
 * is not Mach-O, not a universal binary and not a "#!" script, and that would otherwise
 * fail with ENOEXEC (or, when its first bytes are text, run through /bin/sh).
 */
#ifndef DARLING_EMULATION_EXECVE_CLASSIC_H
#define DARLING_EMULATION_EXECVE_CLASSIC_H

#include <stdint.h>

// Where the launcher is installed, as a path inside the prefix. LaunchCFMApp exists only in
// a Darling built with PowerPC emulation; without it the file is not recognised at all.
#define EXECVE_CLASSIC_LAUNCHER "/System/Library/Frameworks/Carbon.framework/Versions/A/Support/LaunchCFMApp"

// 1 if the first `head_len` bytes of a file (up to 256 of them) leave open that it is a classic application, so that it is
// worth looking at the file further: they are a PEF tag, or not text and not "#!". The caller has ruled out Mach-O and
// fat files. A `head_len` below 4 (an empty data fork, say) counts.
int execve_classic_candidate(const uint8_t* head, long head_len);

// Whether the file is a classic application, by the rules of LaunchCFMApp:
//  - the data fork is a PEF container (starts with "Joy!peff");
//  - a MacBinary file of type APPL whose data fork is a PEF container or whose resource fork has a cfrg 0 or CODE 0 resource;
//  - a file of any other kind of data fork (usually empty) whose resource fork has a cfrg 0 or CODE 0 resource, unless the
//    Finder info says that its file type is not APPL. The fork is the "com.apple.ResourceFork" attribute (native or
//    AppleDouble sidecar) or else the data fork of "<path>.rsrc".
// `fd` is the file open for reading, `dfd` and `path` the host path of the same file (as vchroot_expand made it) and
// `guest_path` the path as the caller gave it. The file's data fork head is `head`, as for execve_classic_candidate.
int execve_classic_app(int fd, int dfd, const char* path, const char* guest_path, const uint8_t* head, long head_len);

#endif
