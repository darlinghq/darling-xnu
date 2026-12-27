// Copyright (C) 2026 Lubos Dolezel
// accessx_np(): the last byte of the table counts as a NUL whatever its value is, and is not written to. macOS 26.7.3
// gives these results (black-box observation); a path cut short that way names another file or none, which is an
// ordinary result of its descriptor. Prints PASS and exits 0.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(int line, char* table, size_t size, int first, int second)
{
	int results[2] = { -1, -1 };
	const char last = table[size - 1];
	errno = 0;
	const int ret = accessx_np((struct accessx_descriptor*) table, size, results, getuid());
	if (ret != 0 || results[0] != first || results[1] != second || table[size - 1] != last)
	{
		printf("FAIL line %d: returned %d (errno %d), results %d %d instead of %d %d\n", line, ret, errno, results[0], results[1],
			first, second);
		failures++;
	}
}
#define CHECK(...) check(__LINE__, __VA_ARGS__)

int main(void)
{
	char dir[] = "/tmp/accessx.XXXXXX", file[64], table[4096] __attribute__((aligned(16)));
	struct accessx_descriptor* entries = (struct accessx_descriptor*) table;
	const size_t paths = 2 * sizeof(*entries);

	if (!mkdtemp(dir))
	{
		perror("FAIL: mkdtemp");
		return 1;
	}
	snprintf(file, sizeof(file), "%s/file", dir);
	close(open(file, O_CREAT | O_WRONLY, 0644));
	const size_t length = strlen(file);

	for (int fill = 0; fill < 256; fill += 85)
	{
		memset(table, fill, sizeof(table));
		memset(entries, 0, paths);
		entries[0].ad_name_offset = paths;
		entries[0].ad_flags = R_OK;
		entries[1].ad_flags = F_OK; // of the same path
		strcpy(table + paths, file);
		CHECK(table, paths + length + 1, 0, 0);
		CHECK(table, paths + length + 2, 0, 0);
		CHECK(table, paths + length, ENOENT, ENOENT); // ".../fil"
	}

	// two paths, the second one without its NUL
	entries[1].ad_name_offset = paths + length + 1;
	strcpy(table + paths + length + 1, file);
	table[paths + 2 * length + 1] = 'x';
	CHECK(table, paths + 2 * length + 2, 0, 0);
	CHECK(table, paths + 2 * length + 1, 0, ENOENT);

	// where a path may start: in the last byte it is empty, from the end of the table on the call is refused
	const size_t size = paths + 2 * length + 2;
	entries[1].ad_name_offset = size - 1;
	CHECK(table, size, 0, ENOENT);
	for (int i = 0; i < 2; i++)
	{
		const unsigned int offsets[] = { size, size + 1, size + 64, 0x7fffffff, 0xffffffff };
		for (size_t j = 0; j < sizeof(offsets) / sizeof(offsets[0]); j++)
		{
			int results[2];
			entries[i].ad_name_offset = offsets[j];
			errno = 0;
			if (accessx_np(entries, size, results, getuid()) != -1 || errno != EINVAL)
			{
				printf("FAIL: name offset %#x of entry %d was not refused with EINVAL (errno %d)\n", offsets[j], i, errno);
				failures++;
			}
			entries[i].ad_name_offset = paths;
		}
	}

	unlink(file);
	rmdir(dir);
	if (failures)
		return 1;
	printf("PASS\n");
	return 0;
}
