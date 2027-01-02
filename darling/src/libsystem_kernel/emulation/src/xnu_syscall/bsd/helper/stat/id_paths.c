/*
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

#include <darling/emulation/xnu_syscall/bsd/helper/stat/id_paths.h>

// A set-associative table with least recently used replacement in each set, in static memory (under 400 KiB, of which
// only the pages used are touched).
//
// It is filled from stat() and similar calls, which signal handlers may make and which run around fork(), so there is
// no lock to wait for: each slot has a sequence number that is odd while the slot is being written. A writer that
// finds a slot busy gives up, and so does a reader that sees the number change. Every answer is checked against the
// file system by the caller, so a lost or outdated entry only makes a lookup fail.

#ifndef VARIANT_DYLD

#define ID_PATHS_SETS 256
#define ID_PATHS_WAYS 4

extern __SIZE_TYPE__ strlen(const char* s);
extern void* memcpy(void* dest, const void* src, __SIZE_TYPE__ n);
extern int memcmp(const void* a, const void* b, __SIZE_TYPE__ n);

struct id_path
{
	uint32_t seq;
	uint32_t used;
	uint32_t dev;
	uint32_t len; // 0: empty
	uint64_t ino;
	char path[DARLING_ID_PATH_MAX];
};

static struct id_path id_paths[ID_PATHS_SETS][ID_PATHS_WAYS];
static uint32_t id_paths_clock;

static struct id_path* id_paths_set(uint32_t dev, uint64_t ino)
{
	uint32_t hash = ((uint32_t) ino ^ (uint32_t) (ino >> 32) ^ dev) * 2654435761u;

	return id_paths[(hash >> 24) % ID_PATHS_SETS];
}

static uint32_t id_paths_tick(void)
{
	return __atomic_add_fetch(&id_paths_clock, 1, __ATOMIC_RELAXED);
}

static bool id_path_lock(struct id_path* e, uint32_t* seq)
{
	*seq = __atomic_load_n(&e->seq, __ATOMIC_RELAXED);
	return !(*seq & 1)
		&& __atomic_compare_exchange_n(&e->seq, seq, *seq + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static void id_path_unlock(struct id_path* e, uint32_t seq)
{
	__atomic_store_n(&e->seq, seq + 2, __ATOMIC_RELEASE);
}

void darling_id_paths_note(uint64_t dev, uint64_t ino, const char* host_path)
{
	struct id_path* set = id_paths_set(dev, ino);
	struct id_path* victim = &set[0];
	__SIZE_TYPE__ len;
	uint32_t seq;

	if (ino == 0 || host_path[0] != '/')
		return;
	len = strlen(host_path);
	if (len >= DARLING_ID_PATH_MAX)
		return;

	for (int i = 0; i < ID_PATHS_WAYS; i++)
	{
		if (set[i].len && set[i].dev == (uint32_t) dev && set[i].ino == ino)
		{
			victim = &set[i];
			// don't write to the slot again when nothing changes
			if (victim->len == len && memcmp(victim->path, host_path, len) == 0)
			{
				victim->used = id_paths_tick();
				return;
			}
			break;
		}
		if (!set[i].len || (victim->len && (int32_t) (set[i].used - victim->used) < 0))
			victim = &set[i];
	}

	if (!id_path_lock(victim, &seq))
		return;
	victim->dev = dev;
	victim->ino = ino;
	victim->len = len;
	victim->used = id_paths_tick();
	memcpy(victim->path, host_path, len + 1);
	id_path_unlock(victim, seq);
}

bool darling_id_paths_get(uint32_t dev, uint64_t ino, char* out)
{
	struct id_path* set = id_paths_set(dev, ino);

	for (int i = 0; i < ID_PATHS_WAYS; i++)
	{
		struct id_path* e = &set[i];
		uint32_t seq = __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE);
		uint32_t len = e->len;

		if ((seq & 1) || len == 0 || len >= DARLING_ID_PATH_MAX || e->dev != dev || e->ino != ino)
			continue;
		memcpy(out, e->path, len);
		out[len] = 0;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if (__atomic_load_n(&e->seq, __ATOMIC_RELAXED) != seq)
			continue;
		e->used = id_paths_tick();
		return true;
	}
	return false;
}

// Whether the slot's path is `from` or lies below it. from_len is less than DARLING_ID_PATH_MAX.
static bool id_path_below(const struct id_path* e, const char* from, __SIZE_TYPE__ from_len)
{
	__SIZE_TYPE__ len = e->len;

	return len >= from_len && len < DARLING_ID_PATH_MAX && memcmp(e->path, from, from_len) == 0
		&& (e->path[from_len] == 0 || e->path[from_len] == '/');
}

void darling_id_paths_renamed(const char* from, const char* to)
{
	__SIZE_TYPE__ from_len = strlen(from), to_len = strlen(to);

	if (from[0] != '/' || to[0] != '/' || from_len >= DARLING_ID_PATH_MAX)
		return;

	for (int s = 0; s < ID_PATHS_SETS; s++)
	{
		for (int i = 0; i < ID_PATHS_WAYS; i++)
		{
			struct id_path* e = &id_paths[s][i];
			char path[DARLING_ID_PATH_MAX];
			uint32_t seq;
			__SIZE_TYPE__ rest;

			if (!id_path_below(e, from, from_len) || !id_path_lock(e, &seq))
				continue;
			// another thread may have written the slot between the look above and the lock
			if (!id_path_below(e, from, from_len))
			{
				id_path_unlock(e, seq);
				continue;
			}
			rest = e->len - from_len;
			if (to_len + rest >= DARLING_ID_PATH_MAX)
				e->len = 0;
			else
			{
				memcpy(path, e->path + from_len, rest + 1);
				memcpy(e->path, to, to_len);
				memcpy(e->path + to_len, path, rest + 1);
				e->len = to_len + rest;
			}
			id_path_unlock(e, seq);
		}
	}
}

#else // dyld has no use for fsgetpath() by ID

void darling_id_paths_note(uint64_t dev, uint64_t ino, const char* host_path)
{
}

bool darling_id_paths_get(uint32_t dev, uint64_t ino, char* out)
{
	return false;
}

void darling_id_paths_renamed(const char* from, const char* to)
{
}

#endif
