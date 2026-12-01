# Case-insensitive lookup in a large directory

`vchroot-icase-index.c` tests the directory index of the case-insensitive lookup in `vchroot_userspace.c`. A path
component that does not exist as spelled is matched against the directory's entries (see `name-equivalence.md`). A
program that looks up thousands of different names in one big directory, each in another case than the file's or for
a file that is not there, used to read the whole directory (12 `getdents64` calls for 5000 entries) on every lookup,
because the per-name cache holds 1024 answers. After 8 such reads of a directory that has not changed for 2 seconds,
the lookup now keeps the directory's names in memory and answers from them while the directory's attributes stay the
same.

The test includes `vchroot_userspace.c` in its `TEST` configuration, counts the `getdents64` calls, and runs on the
host with no Darling build and no darlingserver:

    darling/tests/run-vchroot-icase-index.sh [source-root]

`source-root` is a checkout or a `git archive` of another revision, to see the test fail without the index. The script
runs the test twice, once with the default index arena and once with `-DICASE_ARENA_BYTES=65536`, too small for a
5000 name directory and for two of 1500 names together.

It covers:
- 5000 names looked up in another case and 5000 missing names, three times over: every answer is right and, with the
  default arena, a pass makes no `getdents64` calls once the index is built;
- a missing name that is then created, a name that is unlinked, a name that is renamed, and a name another process
  creates, each seen by the next lookup once the directory has been aged again;
- two names that are the same name in different cases: the first in directory order is chosen, as a scan does;
- a name that is not ASCII matching an ASCII one (the Kelvin sign is a K) and another spelling of itself (decomposed
  and precomposed letters);
- lookups in a forked child;
- two directories taking turns in an arena that holds one of them.

Expected output: `PASS vchroot icase index` twice. The ordinary guest test of the cache, `vchroot-icase-cache.c`,
still applies.
