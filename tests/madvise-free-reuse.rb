# sys_madvise maps Darwin MADV_FREE/REUSABLE/REUSE onto Linux; host build with a fake madvise.
require 'tmpdir'
require 'open3'
root=File.realpath(ARGV.fetch(0))
emu="#{root}/darling/src/libsystem_kernel/emulation"
source=File.read("#{emu}/src/xnu_syscall/bsd/impl/mman/madvise.c").lines.reject{|l|l.start_with?('#include ')}.join
Dir.mktmpdir('madvise-free-reuse-') do |dir|
  File.write("#{dir}/probe.c", <<~C)
    #include <assert.h>
    #include <errno.h>
    #include <stddef.h>
    #include <stdlib.h>
    #include <string.h>
    #define LINUX_EINVAL 22
    #define LINUX_ENOMEM 12
    #define LINUX_EFAULT 14
    #define BSD_ENOMEM 1012 /* distinct, so translation is visible */
    #define __NR_madvise fake_madvise
    #define __NR_mincore fake_mincore
    #define LINUX_SYSCALL(n, addr, len, arg) n((void *)(addr), (len), (arg))
    static int old_kernel, calls, probes, last_advice, next_error, huge_pages;
    static unsigned long hole; /* address of an unmapped page, 0 for none */
    static void *last_addr;
    static unsigned long last_len;
    static int fake_madvise(void *addr, unsigned long len, int advice) {
      if (len == 0 && advice == 23) probes++;
      if (old_kernel && advice == 23) return -LINUX_EINVAL; /* Linux < 5.14 */
      if (len == 0) return 0;
      calls++; last_advice=advice; last_len=len; last_addr=addr;
      int e=next_error; next_error=0;
      return e;
    }
    static int fake_mincore(void *addr, unsigned long len, unsigned char *vec) {
      if ((unsigned long)addr & 4095) return -LINUX_EINVAL;
      return hole - (unsigned long)addr < len ? -LINUX_ENOMEM : 0;
    }
    /* huge_pages: the policy is "always" and the size file is unreadable (2 MiB then);
       otherwise there is no policy to read and ranges are passed on whole */
    static int read_string(const char *path, char *buf, unsigned long len) {
      if (!huge_pages || !strstr(path, "enabled")) return 0;
      strcpy(buf, "[always] madvise never");
      return 1;
    }
    static unsigned long __simple_atoi(const char *s, char **end) { return 0; }
    static int errno_linux_to_bsd(int e) { return e == -LINUX_ENOMEM ? -BSD_ENOMEM : e; }
    #{source}
    #define CALL(advice) (calls=0, last_advice=-1, last_addr=0, sys_madvise((void *)0x10000, 0x4000, (advice)))
    int main(int argc, char **argv) {
      old_kernel = argc > 1 && !strcmp(argv[1], "old");

      if (argc > 1 && !strcmp(argv[1], "huge")) {
        huge_pages = 1;
        /* No whole huge page: nothing is freed, but the range must be mapped. */
        assert(CALL(5)==0 && calls==0);
        hole = 0x12000;
        assert(CALL(5)==-EINVAL && calls==0);
        /* One whole huge page inside: it is freed, a hole beside it still fails. */
        hole = 0;
        calls = 0;
        assert(sys_madvise((void *)0x1ff000, 0x202000, 5)==0);
        assert(calls==1 && last_advice==8 && last_addr==(void *)0x200000 && last_len==0x200000);
        hole = 0x1ff000;
        calls = 0;
        assert(sys_madvise((void *)0x1ff000, 0x202000, 5)==-EINVAL && calls==1);
        /* also when Linux cannot lazily free the huge page */
        next_error=-LINUX_EINVAL;
        assert(sys_madvise((void *)0x1ff000, 0x202000, 5)==-EINVAL);
        hole = 0;
        next_error=-LINUX_EINVAL;
        assert(sys_madvise((void *)0x1ff000, 0x202000, 5)==0);
        return 0;
      }

      /* Darwin MADV_FREE (5): Linux MADV_FREE (8) on every kernel. */
      assert(CALL(5)==0 && calls==1 && last_advice==8 && last_len==0x4000 && last_addr==(void *)0x10000);
      /* Mappings Linux cannot lazily free (EINVAL): advisory, still succeeds. */
      next_error=-LINUX_EINVAL;
      assert(CALL(5)==0 && calls==1);
      next_error=-LINUX_ENOMEM;
      assert(CALL(5)==-EINVAL);
      /* Linux may stop at such a mapping before it reaches a hole. */
      hole = 0x13000;
      next_error=-LINUX_EINVAL;
      assert(CALL(5)==-EINVAL);
      hole = 0;

      if (!old_kernel) {
        /* REUSABLE (7) -> MADV_FREE, REUSE (8) -> MADV_POPULATE_WRITE (23). */
        assert(CALL(7)==0 && calls==1 && last_advice==8 && last_addr==(void *)0x10000);
        assert(CALL(8)==0 && calls==1 && last_advice==23 && last_len==0x4000 && last_addr==(void *)0x10000);
        /* XNU's reuse does not populate, so populate failures other than a hole are not errors. */
        next_error=-LINUX_EFAULT;
        assert(CALL(8)==0);
        next_error=-LINUX_ENOMEM;
        assert(CALL(8)==0);
        /* a hole is EINVAL on macOS, where Linux says ENOMEM or stops at an earlier error */
        hole = 0x13000;
        next_error=-LINUX_ENOMEM;
        assert(CALL(8)==-EINVAL);
        next_error=-LINUX_EFAULT;
        assert(CALL(8)==-EINVAL);
        hole = 0;
      } else {
        /* No way to cancel a lazy free: REUSABLE and REUSE stay no-ops. */
        assert(CALL(7)==0 && calls==0);
        assert(CALL(8)==0 && calls==0);
        hole = 0x13000;
        assert(CALL(7)==-EINVAL && calls==0);
        assert(CALL(8)==-EINVAL && calls==0);
        hole = 0;
      }

      /* Shared advice values still pass through; other Darwin-only ones are ignored. */
      assert(CALL(3)==0 && calls==1 && last_advice==3);
      assert(CALL(6)==0 && calls==0);
      assert(CALL(9)==0 && calls==0);
      assert(CALL(10)==-ENOTSUP && calls==0);
      assert(CALL(12)==-EINVAL && calls==0);
      assert(CALL(-1)==-EINVAL && calls==0);
      assert(sys_madvise((void *)0x10001, 0, 3)==0 && calls==0);

      /* A hole is EINVAL for them as well. */
      next_error=-LINUX_ENOMEM;
      assert(CALL(3)==-EINVAL);
      hole = 0x10000;
      assert(CALL(6)==-EINVAL && calls==0);
      assert(CALL(9)==-EINVAL && calls==0);
      /* past the first 2 MiB that are checked at once */
      hole = 0x310000;
      assert(sys_madvise((void *)0x10000, 0x300000, 9)==0);
      assert(sys_madvise((void *)0x10000, 0x301000, 9)==-EINVAL);
      hole = 0;
      /* A length that wraps around. */
      assert(sys_madvise((void *)0x10001, -1UL, 9)==-EINVAL);
      assert(sys_madvise((void *)0x10000, -1UL, 3)==-EINVAL);
      /* The first page and addresses above the user's are ENOMEM. */
      hole = 0x800000000000;
      assert(sys_madvise((void *)hole, 0x1000, 9)==-ENOMEM);
      hole = 0;
      next_error=-LINUX_ENOMEM;
      assert(sys_madvise(NULL, 0x1000, 3)==-ENOMEM);

      /* The kernel-support probe runs once per process, not per call. */
      assert(probes==1);
    }
  C
  %w[-O0 -O2].each do |opt|
    out,status=Open3.capture2e('clang',opt,"#{dir}/probe.c",'-o',"#{dir}/probe")
    abort out unless status.success?
    %w[new old huge].each do |kernel|
      out,status=Open3.capture2e("#{dir}/probe",kernel)
      abort "#{kernel} kernel: #{out}" unless status.success?
    end
  end
  puts 'PASS madvise FREE/REUSABLE/REUSE map to Linux MADV_FREE/POPULATE_WRITE, no-op without 5.14, whole huge pages only under "always", at O0/O2'
end
