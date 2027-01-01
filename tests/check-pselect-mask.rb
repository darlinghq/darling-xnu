# Actual pselect wrapper with controlled syscall adapter; not signal delivery.
require 'tmpdir'
require 'open3'
root=File.realpath(ARGV.fetch(0))
source=File.read("#{root}/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/select/pselect.c").lines.reject{|l|l.start_with?('#include ')}.join
Dir.mktmpdir('pselect-mask-') do |dir|
  File.write("#{dir}/probe.c", <<~C)
    #include <assert.h>
    #include <stdarg.h>
    #include <stdbool.h>
    #include <stddef.h>
    #include <stdint.h>
    #include <string.h>
    typedef unsigned sigset_t;
    typedef unsigned long long linux_sigset_t;
    struct bsd_timespec { long tv_sec; long tv_nsec; };
    #define CANCELATION_POINT() ((void)0)
    #define LINUX_ABI_BEGIN
    #define LINUX_ABI_END
    #define LINUX_TIOCGPTN 0
    enum { __NR_pselect6 = 1, __NR_fcntl, __NR_epoll_create1, __NR_epoll_ctl,
           __NR_epoll_pwait, __NR_mmap, __NR_munmap, __NR_close };
    #define LINUX_SYSCALL(...) probe(__VA_ARGS__)
    #define LINUX_SYSCALL_C(cancelable, ...) probe(__VA_ARGS__)
    static linux_sigset_t expected;
    static int expect_mask, pty, waits;
    static void sigset_bsd_to_linux(const sigset_t *in, linux_sigset_t *out) { *out=*in; }
    static int errno_linux_to_bsd(int e) { return e; }
    static int __real_ioctl(int fd, int request, void *arg) { return pty ? 0 : -1; }
    static long probe(int n, ...) {
      if (n == __NR_epoll_create1) return 1;
      if (n != __NR_pselect6) return 0;
      va_list args;
      va_start(args, n);
      int nfds = va_arg(args, int);
      uint32_t *reads = va_arg(args, uint32_t *);
      for (int i = 0; i < 3; i++) (void)va_arg(args, void *);
      const long *data = va_arg(args, const long *);
      va_end(args);
      waits++;
      assert(!!data==expect_mask);
      if (data) {
        assert(data[1]==sizeof(linux_sigset_t));
        assert((uintptr_t)data[0]>4096);
        assert(*(const linux_sigset_t *)data[0]==expected);
      }
      /* nothing is ready: the kernel clears the sets */
      if (reads && nfds) reads[0]=0;
      return 0;
    }
    long sys_pselect_nocancel(int,void*,void*,void*,const struct bsd_timespec*,const sigset_t*);
    long sys_pselect_common(int,void*,void*,void*,const struct bsd_timespec*,const sigset_t*,bool);
    #{source}
    int main(void) {
      uint32_t exceptions;
      /* the plain wait, then the epoll wait used for a pseudo-terminal master */
      for (pty=0; pty<=1; pty++) {
        sigset_t mask=4; expected=4; expect_mask=1;
        exceptions=1;
        assert(sys_pselect_nocancel(pty,0,0,pty ? &exceptions : 0,0,&mask)==0);
        mask=0; expected=0;
        exceptions=1;
        assert(sys_pselect_nocancel(pty,0,0,pty ? &exceptions : 0,0,&mask)==0);
        expect_mask=0;
        exceptions=1;
        assert(sys_pselect_nocancel(pty,0,0,pty ? &exceptions : 0,0,0)==0);
      }
      assert(waits==6);
    }
  C
  %w[-O0 -O2].each do |opt|
    out,status=Open3.capture2e('clang',opt,'-fsanitize=address,undefined',"#{dir}/probe.c",'-o',"#{dir}/probe")
    abort out unless status.success?
    out,status=Open3.capture2e("#{dir}/probe")
    abort out unless status.success?
  end
  puts 'PASS nonempty, empty and absent pselect signal masks, plain and PTY wait, at O0/O2'
end
