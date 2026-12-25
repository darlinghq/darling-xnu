// Terminal ioctls through the BSD interface, on a pseudo terminal made with openpty():
//  - isatty() is true for the terminal and false (ENOTTY) for a pipe and a regular file
//  - tcdrain() (ioctl TIOCDRAIN) returns 0 on a terminal and fails with
//    ENOTTY on a pipe
//  - tcgetattr()/tcsetattr() round trip with TCSANOW, TCSADRAIN and TCSAFLUSH
//  - tcflow() accepts all four actions and sends enabled flow characters unchanged
//  - TIOCGETA on something that is not a terminal fails with ENOTTY and does not write to the caller's buffer
//  - TIOCEXCL and TIOCNXCL succeed on a terminal
//  - TIOCGWINSZ returns what TIOCSWINSZ stored
// The expectations follow isatty(3), tcdrain(3), tcgetattr(3), tcflow(3) and tty(4). No display is needed.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ttycom.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static int failures;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (errno %d)\n", msg, errno); failures++; } } while (0)

static void check_noncanonical_values(int fd, struct termios settings)
{
	// termios(4) defines MIN and TIME as numeric values in noncanonical mode.
	const cc_t cases[][2] = { {1, 0}, {0, 0}, {0, 1}, {1, 1}, {255, 0}, {0, 255} };
	settings.c_lflag &= ~(tcflag_t)ICANON;
	settings.c_cc[VEOL] = _POSIX_VDISABLE;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		struct termios observed;
		settings.c_cc[VMIN] = cases[i][0];
		settings.c_cc[VTIME] = cases[i][1];
		CHECK(tcsetattr(fd, TCSANOW, &settings) == 0 && tcgetattr(fd, &observed) == 0 &&
			!(observed.c_lflag & ICANON) && observed.c_cc[VMIN] == cases[i][0] &&
			observed.c_cc[VTIME] == cases[i][1] && observed.c_cc[VEOL] == _POSIX_VDISABLE,
			"noncanonical MIN and TIME retain numeric values alongside disabled VEOL");
	}
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(30);

	int master = -1, slave = -1;
	if (openpty(&master, &slave, NULL, NULL, NULL) != 0) {
		printf("FAIL: openpty: %s\n", strerror(errno));
		return 1;
	}
	int pfd[2];
	if (pipe(pfd) != 0)
		return 1;
	char path[] = "/tmp/tty-ioctls.XXXXXX";
	int file = mkstemp(path);
	if (file < 0)
		return 1;
	unlink(path);

	// isatty
	errno = 0;
	CHECK(isatty(slave) == 1, "isatty(slave) is 1");
	errno = 0;
	CHECK(isatty(pfd[0]) == 0 && errno == ENOTTY, "isatty(pipe) is 0 with ENOTTY");
	errno = 0;
	CHECK(isatty(file) == 0 && errno == ENOTTY, "isatty(file) is 0 with ENOTTY");

	// tcdrain
	errno = 0;
	CHECK(tcdrain(slave) == 0, "tcdrain(slave) with nothing pending returns 0");
	// output the master has not read yet keeps a drain waiting on some systems: let the master read it first
	CHECK(write(slave, "hello", 5) == 5, "write to the slave");
	char buf[64];
	CHECK(read(master, buf, sizeof(buf)) >= 5, "the master reads what the slave wrote");
	errno = 0;
	CHECK(tcdrain(slave) == 0, "tcdrain(slave) after the output was read returns 0");
	CHECK(ioctl(slave, TIOCDRAIN, 0) == 0, "ioctl(TIOCDRAIN) returns 0");
	errno = 0;
	CHECK(tcdrain(pfd[1]) == -1 && errno == ENOTTY, "tcdrain(pipe) fails with ENOTTY");
	errno = 0;
	CHECK(tcdrain(file) == -1 && errno == ENOTTY, "tcdrain(file) fails with ENOTTY");

	// tcgetattr / tcsetattr
	struct termios t, u;
	CHECK(tcgetattr(slave, &t) == 0, "tcgetattr(slave)");
	struct termios orig = t;
	t.c_lflag &= ~(tcflag_t)ECHO;
	CHECK(tcsetattr(slave, TCSANOW, &t) == 0, "tcsetattr(TCSANOW)");
	CHECK(tcgetattr(slave, &u) == 0 && !(u.c_lflag & ECHO), "ECHO is off after TCSANOW");
	t.c_lflag |= ECHO;
	CHECK(tcsetattr(slave, TCSADRAIN, &t) == 0, "tcsetattr(TCSADRAIN)");
	CHECK(tcgetattr(slave, &u) == 0 && (u.c_lflag & ECHO), "ECHO is on after TCSADRAIN");
	t.c_lflag &= ~(tcflag_t)ECHO;
	CHECK(tcsetattr(slave, TCSAFLUSH, &t) == 0, "tcsetattr(TCSAFLUSH)");
	CHECK(tcgetattr(slave, &u) == 0 && !(u.c_lflag & ECHO), "ECHO is off after TCSAFLUSH");
	check_noncanonical_values(slave, orig);
	CHECK(tcsetattr(slave, TCSANOW, &orig) == 0, "tcsetattr restores the original settings");

	// TIOCGETA on a non-terminal fails and leaves the caller's buffer alone
	struct termios untouched;
	memset(&untouched, 0xA5, sizeof(untouched));
	u = untouched;
	errno = 0;
	CHECK(tcgetattr(pfd[0], &u) == -1 && errno == ENOTTY, "tcgetattr(pipe) fails with ENOTTY");
	CHECK(memcmp(&u, &untouched, sizeof(u)) == 0, "a failed tcgetattr does not write to the caller's struct");

	// tcflow
	CHECK(tcflow(slave, TCOOFF) == 0, "tcflow(TCOOFF) returns 0");
	CHECK(tcflow(slave, TCOON) == 0, "tcflow(TCOON) returns 0");
	t = orig;
	t.c_iflag |= IXOFF;
	t.c_oflag |= OPOST | ONLCR;
	t.c_cc[VSTOP] = '\n';
	t.c_cc[VSTART] = 'R';
	CHECK(tcsetattr(slave, TCSANOW, &t) == 0, "set flow characters with output processing enabled");
	const int send_actions[] = { TCIOFF, TCION };
	const char flow_chars[] = { '\n', 'R' };
	struct pollfd readable = { .fd = master, .events = POLLIN };
	for (size_t i = 0; i < sizeof(send_actions) / sizeof(send_actions[0]); ++i) {
		CHECK(tcflow(slave, send_actions[i]) == 0, "sending a flow character returns 0");
		CHECK(poll(&readable, 1, 1000) == 1 && read(master, buf, sizeof(buf)) == 1 && buf[0] == flow_chars[i],
		      "flow characters bypass normal output processing");
	}
	t.c_cc[VSTART] = t.c_cc[VSTOP] = _POSIX_VDISABLE;
	CHECK(tcsetattr(slave, TCSANOW, &t) == 0, "disable both flow characters");
	CHECK(tcflow(slave, TCIOFF) == 0 && tcflow(slave, TCION) == 0, "disabled flow characters return 0");
	CHECK(write(slave, "x", 1) == 1 && poll(&readable, 1, 1000) == 1 &&
	      read(master, buf, sizeof(buf)) == 1 && buf[0] == 'x', "disabled flow characters emit no bytes");
	CHECK(tcsetattr(slave, TCSANOW, &orig) == 0, "restore settings after tcflow");
	const int flow_actions[] = { TCOOFF, TCOON, TCIOFF, TCION };
	for (size_t i = 0; i < sizeof(flow_actions) / sizeof(flow_actions[0]); ++i) {
		errno = 0;
		CHECK(tcflow(pfd[1], flow_actions[i]) == -1 && errno == ENOTTY, "tcflow(pipe) fails with ENOTTY");
		errno = 0;
		CHECK(tcflow(-1, flow_actions[i]) == -1 && errno == EBADF, "tcflow(-1) fails with EBADF");
	}

	// exclusive use
	CHECK(ioctl(slave, TIOCEXCL, 0) == 0, "ioctl(TIOCEXCL) on the terminal");
	CHECK(ioctl(slave, TIOCNXCL, 0) == 0, "ioctl(TIOCNXCL) on the terminal");

	// window size
	struct winsize ws = { .ws_row = 31, .ws_col = 97 }, got;
	CHECK(ioctl(master, TIOCSWINSZ, &ws) == 0, "ioctl(TIOCSWINSZ)");
	CHECK(ioctl(slave, TIOCGWINSZ, &got) == 0 && got.ws_row == 31 && got.ws_col == 97, "TIOCGWINSZ returns what TIOCSWINSZ stored");

	if (failures == 0)
		printf("PASS: tty ioctls on a pseudo terminal\n");
	return failures ? 1 : 0;
}
