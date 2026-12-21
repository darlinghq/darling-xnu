# Memory-entry sharing

Build `memory-entry-sharing.c` as an x86_64 and i386 guest executable and run
each inside Darling. The test makes a non-copy Mach memory entry from a
`MAP_SHARED | MAP_ANON` mapping and maps the entry in a fork child. Writes
through the child's entry mapping and either task's original mapping must be
visible through all aliases. It also makes an entry in the child after the
mapping has been inherited, and checks a private `mach_vm_allocate` range.

The lifetime cases unmap the middle of a registered range, replace part of a
range with `MAP_FIXED`, deallocate part of a fork child's range through its
task port, and replace the old address after `posix_spawn`. The surviving
pieces must retain their original backing offsets while replacement mappings
must not alias the old object. A repeated map/touch/unmap case compares the
host's shared-memory accounting before and after twelve 32 MiB objects; this
detects server descriptors that keep otherwise-unreferenced memfd pages alive.

The original shared-anonymous cases fail before the backing object is
registered with darlingserver: the entry is a snapshot, so the first write
through the entry does not reach the original mapping. With registration but
without lifetime tracking, the `MAP_FIXED` case reuses the stale object and
the replacement entry is not a live alias of the replacement mapping.

Suggested commands, from the Darling checkout:

```sh
~/darling-skills/darling-guest-testing/scripts/guest-cc.sh -o /tmp/memory-entry-sharing src/external/xnu/darling/tests/memory-entry-sharing.c
~/darling-skills/darling-guest-testing/scripts/guest-cc.sh -a i386 -o /tmp/memory-entry-sharing-32 src/external/xnu/darling/tests/memory-entry-sharing.c
```

Provenance: public Mach VM APIs, POSIX mapping/process APIs, and their public
headers; black-box observation on macOS 26.7.3 that a non-copy memory entry
made from `mach_vm_allocate` memory is a live two-way alias. No Apple
implementation code was inspected.
