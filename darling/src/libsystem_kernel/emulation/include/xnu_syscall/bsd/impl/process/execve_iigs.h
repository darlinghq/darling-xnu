/*
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling extension, not macOS behaviour: recognising an application of the Apple IIgs at execve() time, so that it can be
 * started by its path, like a classic one (execve_classic.h). sys_execve() gives it to LaunchIIgsApp. As there, only a file is
 * looked at that would otherwise fail with ENOEXEC.
 */
#ifndef DARLING_EMULATION_EXECVE_IIGS_H
#define DARLING_EMULATION_EXECVE_IIGS_H

#include <stdint.h>

// Where the launcher is installed, as a path inside the prefix. A Darling built without i386 does not have it, and then the
// file is not recognised.
#define EXECVE_IIGS_LAUNCHER "/System/Library/Frameworks/Carbon.framework/Versions/A/Support/LaunchIIgsApp"

// Whether a file of `size` bytes that begins with `head` begins as a load file does, which every such application is.
int execve_iigs_candidate(const uint8_t* head, long head_len, long long size);

// Whether the file is an application: one of the ProDOS type S16 ($B3). These are the rules of LaunchServices (iigs_file_type.h in
// src/frameworks/Carbon/IIgs of Darling); the test iigs_exec there checks both with one table. The type is that of the first of these that
// the file has: the ProDOS entry of its AppleDouble companion, the end ",ttaaaa" of its name, its Finder information.
// `dfd` and `path` are the host path of the file, with symbolic links followed.
int execve_iigs_app(int dfd, const char* path);

#endif
