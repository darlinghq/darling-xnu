/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <darling/emulation/xnu_syscall/bsd/helper/misc/host_platform.h>

#include <darling/emulation/conversion/common_at.h>
#include <darling/emulation/conversion/fcntl/open.h>

#include <stddef.h>
#include <stdint.h>

#include <darling/emulation/common/base.h>
#include <darling/emulation/linux_premigration/linux-syscalls/linux.h>

enum {
	ELFCLASS32_ = 1,
	ELFCLASS64_ = 2,
	ELFDATA2LSB_ = 1,
	ELFDATA2MSB_ = 2,
	PT_INTERP_ = 3,
};

static uint64_t elf_uint(const unsigned char* field, size_t width, bool little_endian)
{
	uint64_t value = 0;
	for (size_t i = 0; i < width; ++i)
		value = (value << 8) | field[little_endian ? width - 1 - i : i];
	return value;
}

static bool read_elf(int fd, void* data, size_t size, uint64_t offset)
{
	if (offset > INT64_MAX)
		return false;
	return LINUX_SYSCALL(__NR_pread64, fd, data, size, LL_ARG(offset)) == (long)size;
}

// Android's dynamic loader is /system/bin/linker (32-bit) or linker64, with
// sanitizer variants named linker_asan and so on; glibc's is ld-linux*.so*
// and musl's ld-musl*.so*.
static bool is_bionic_linker_path(const char* path, size_t max)
{
	size_t base = 0;
	size_t i;

	for (i = 0; i < max && path[i]; i++)
		if (path[i] == '/')
			base = i + 1;
	if (i == max)
		return false;

	static const char prefix[] = "linker";
	for (i = 0; i < sizeof(prefix) - 1; i++)
		if (path[base + i] != prefix[i])
			return false;
	return true;
}

static bool elf_uses_bionic(int fd)
{
	unsigned char header[64];
	if (!read_elf(fd, header, sizeof(header), 0) ||
			header[0] != 0x7f || header[1] != 'E' || header[2] != 'L' || header[3] != 'F')
		return false;

	const unsigned char elf_class = header[4];
	const unsigned char elf_data = header[5];
	if ((elf_class != ELFCLASS32_ && elf_class != ELFCLASS64_) ||
			(elf_data != ELFDATA2LSB_ && elf_data != ELFDATA2MSB_))
		return false;

	const bool wide = elf_class == ELFCLASS64_;
	const bool little_endian = elf_data == ELFDATA2LSB_;
	const size_t word_size = wide ? 8 : 4;
	const uint64_t phoff = elf_uint(header + (wide ? 32 : 28), word_size, little_endian);
	const uint64_t phentsize = elf_uint(header + (wide ? 54 : 42), 2, little_endian);
	const uint64_t phnum = elf_uint(header + (wide ? 56 : 44), 2, little_endian);
	unsigned char entry[56];
	if (phentsize != (wide ? 56 : 32) || phoff > INT64_MAX - phnum * phentsize)
		return false;

	for (uint64_t i = 0; i < phnum; ++i) {
		if (!read_elf(fd, entry, phentsize, phoff + i * phentsize))
			return false;
		if (elf_uint(entry, 4, little_endian) != PT_INTERP_)
			continue;

		const uint64_t offset = elf_uint(entry + (wide ? 8 : 4), word_size, little_endian);
		const uint64_t size = elf_uint(entry + (wide ? 32 : 16), word_size, little_endian);
		char path[4096];
		return size && size <= sizeof(path) && read_elf(fd, path, size, offset) &&
			is_bionic_linker_path(path, size);
	}
	return false;
}

static bool detect_android(void)
{
	// auxv's AT_PHDR points into the host loader's address space, which an
	// emulated guest cannot read. Read the host executable's ELF metadata
	// through the same file interface for native and emulated guests.
	int fd = LINUX_SYSCALL(__NR_openat, LINUX_AT_FDCWD, "/proc/self/exe", LINUX_O_RDONLY | LINUX_O_CLOEXEC, 0);
	if (fd < 0)
		return false;

	const bool found = elf_uses_bionic(fd);
	LINUX_SYSCALL(__NR_close, fd);
	return found;
}

bool host_platform_is_android(void)
{
	// 0: not determined yet, 1: no, 2: yes. Threads that find it undetermined
	// each compute the same answer, so a race only repeats the work.
	static int state;
	int current = __atomic_load_n(&state, __ATOMIC_ACQUIRE);

	if (current == 0)
	{
		current = detect_android() ? 2 : 1;
		__atomic_store_n(&state, current, __ATOMIC_RELEASE);
	}
	return current == 2;
}
