# sys_madvise must keep the contents on Darwin MADV_DONTNEED; host build on the real Linux madvise.
require 'tmpdir'
require 'open3'
root=File.realpath(ARGV.fetch(0))
emu="#{root}/darling/src/libsystem_kernel/emulation"
source=File.read("#{emu}/src/xnu_syscall/bsd/impl/mman/madvise.c").lines.reject{|l|l.start_with?('#include ')}.join
Dir.mktmpdir('madvise-dontneed-') do |dir|
  File.write("#{dir}/probe.c", <<~C)
    #define _GNU_SOURCE
    #include <assert.h>
    #include <errno.h>
    #include <string.h>
    #include <sys/syscall.h>
    #include <unistd.h>
    #define LINUX_EINVAL EINVAL
    #define LINUX_ENOMEM ENOMEM
    #define LINUX_SYSCALL(...) raw(syscall(__VA_ARGS__))
    static long raw(long r) { return r == -1 ? -errno : r; }
    static int errno_linux_to_bsd(int e) { return e; }
    #define VARIANT_DYLD 1 /* without the descriptor for the host's pages, which only MADV_FREE uses */
    #define LINUX_ABI_BEGIN
    #define LINUX_ABI_END
    static int read_string(const char *path, char *buf, unsigned long len) { return 0; }
    static unsigned long __simple_atoi(const char *s, char **end) { return 0; }
    #{source}
    #undef MADV_FREE
    #include <sys/mman.h>
    static void filled(const char *p, unsigned long len) {
      for (unsigned long i = 0; i < len; i++) assert(p[i] == 0x5a);
    }
    int main(void) {
      unsigned long pg = sysconf(_SC_PAGESIZE);
      char *p = mmap(0, 3 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      assert(p != MAP_FAILED);
      assert(!munmap(p + 2 * pg, pg));
      memset(p, 0x5a, 2 * pg);

      /* Darwin MADV_DONTNEED (4) is a hint: the data stays. */
      assert(sys_madvise(p, 2 * pg, 4) == 0);
      filled(p, 2 * pg);
      /* Unaligned address and zero length succeed. */
      assert(sys_madvise(p + 1, pg, 4) == 0);
      assert(sys_madvise(p + 1, 0, 4) == 0);
      filled(p, 2 * pg);
      /* Locked pages take the hint too. */
      assert(!mlock(p, pg));
      assert(sys_madvise(p, pg, 4) == 0);
      assert(!munlock(p, pg));
      /* A locked page does not hide the hole after it. */
      assert(!mlock(p + pg, pg));
      assert(sys_madvise(p + pg, 2 * pg, 4) == -EINVAL);
      assert(!munlock(p + pg, pg));
      /* Unallocated regions and wrapping ranges are EINVAL. */
      assert(sys_madvise(p + 2 * pg, pg, 4) == -EINVAL);
      assert(sys_madvise(p, 3 * pg, 4) == -EINVAL);
      assert(sys_madvise(p, -1UL, 4) == -EINVAL);
      assert(sys_madvise(p + 1, -2UL, 4) == -EINVAL);
      /* So are ranges ending at the top of the address space. */
      assert(sys_madvise(p, -1UL - (unsigned long) p, 4) == -EINVAL);
      assert(sys_madvise(p + 1, -2UL - (unsigned long) p, 4) == -EINVAL);
      /* A huge length from a 4K-only-aligned start returns; a 16K host cannot see the hole. */
      long r = sys_madvise(p + 4096, 1UL << 60, 4);
      assert(pg > 4096 ? r == 0 : r == -EINVAL);
      filled(p, 2 * pg);
      return 0;
    }
  C
  # An advice number Linux rejects stands in for a kernel without MADV_COLD.
  probe=File.read("#{dir}/probe.c")
  old=probe.sub(/^#define LINUX_MADV_COLD 20$/,'#define LINUX_MADV_COLD 999')
  File.write("#{dir}/old.c",old)
  %w[probe old].product(%w[-O0 -O2]).each do |name,opt|
    out,status=Open3.capture2e('clang',opt,"#{dir}/#{name}.c",'-o',"#{dir}/#{name}")
    abort out unless status.success?
    out,status=Open3.capture2e('timeout','30',"#{dir}/#{name}")
    abort "#{name} #{opt}: exit #{status.exitstatus} #{out}" unless status.success?
  end
  abort 'LINUX_MADV_COLD not found' if old==probe
  puts 'PASS madvise DONTNEED keeps contents, EINVAL for holes, with and without MADV_COLD, at O0/O2'
end
