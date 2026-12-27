// LOCAL_PEERTOKEN (<sys/un.h>, level SOL_LOCAL): the audit token of the peer of a local socket. It has to be the token that
// the peer itself has, and there must be none once the process that Linux recorded, and macOS saw last, is gone.
#include <errno.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define CS_OPS_STATUS 0
int csops_audittoken(pid_t pid, unsigned int ops, void* useraddr, size_t usersize, audit_token_t* token);

static int failures;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static int peer_token(int fd, audit_token_t* token)
{
	socklen_t length = sizeof *token;
	memset(token, 0xAA, sizeof *token);
	if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERTOKEN, token, &length) < 0)
		return errno;
	return length == sizeof *token ? 0 : -1;
}

static audit_token_t own_token(void)
{
	audit_token_t token = { { 0 } };
	mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
	task_info(mach_task_self(), TASK_AUDIT_TOKEN, (task_info_t)&token, &count);
	return token;
}

static int equal(audit_token_t a, audit_token_t b) { return memcmp(&a, &b, sizeof a) == 0; }

static int accepted(audit_token_t token)
{
	uint32_t status;
	return csops_audittoken(token.val[5], CS_OPS_STATUS, &status, sizeof status, &token) == 0;
}

// the child tells its own token, then waits for a byte
static void tell_token(int fd)
{
	audit_token_t token = own_token();
	char byte;
	write(fd, &token, sizeof token);
	read(fd, &byte, 1);
}

int main(int argc, char** argv)
{
	if (argc == 2 && strcmp(argv[1], "exec") == 0) { // the child after exec
		tell_token(3);
		return 0;
	}

	int pair[2], status = -1;
	audit_token_t token, told, before;

	int stream = socket(AF_UNIX, SOCK_STREAM, 0);
	check(peer_token(stream, &token) == ENOTCONN, "unconnected socket: ENOTCONN");

	// own process
	socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	check(peer_token(pair[0], &token) == 0 && equal(token, own_token()), "socketpair: own token");
	for (int length = 0; length <= 40; length += 5) {
		unsigned char value[41];
		socklen_t got = length;
		int expected = length > 32 ? 32 : length;
		memset(value, 0xAA, sizeof value);
		check(getsockopt(pair[0], SOL_LOCAL, LOCAL_PEERTOKEN, value, &got) == 0 && got == expected &&
			memcmp(value, &token, expected) == 0 && value[expected == 32 ? 32 : length] == 0xAA, "a buffer of another size");
	}
	close(pair[1]);
	check(peer_token(pair[0], &token) == ENOTCONN, "peer closed: ENOTCONN");
	close(pair[0]);

	// a client, before and after exec
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	snprintf(address.sun_path, sizeof address.sun_path, "%s/peertok.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", getpid());
	unlink(address.sun_path);
	check(bind(stream, (struct sockaddr*)&address, sizeof address) == 0 && listen(stream, 5) == 0, "bind and listen");
	check(peer_token(stream, &token) == ENOTCONN, "listening socket: ENOTCONN");
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		int client = socket(AF_UNIX, SOCK_STREAM, 0);
		connect(client, (struct sockaddr*)&address, sizeof address);
		tell_token(client);
		if (client != 3) {
			dup2(client, 3);
			close(client);
		}
		execl(argv[0], argv[0], "exec", (char*)NULL);
		_exit(1);
	}
	int server = accept(stream, NULL, NULL);
	check(read(server, &told, sizeof told) == sizeof told, "the client tells its token");
	check(peer_token(server, &before) == 0 && equal(before, told), "the client's own token");
	check(before.val[5] == (unsigned int)child, "its pid is in the token");
	check(accepted(before), "csops_audittoken() accepts it");
	write(server, "x", 1);
	check(read(server, &told, sizeof told) == sizeof told, "the client tells its token after exec");
	check(peer_token(server, &token) == 0 && equal(token, told), "the client's own token after exec");
	check(token.val[5] == before.val[5] && token.val[7] != before.val[7], "exec changes the pid version");
	check(accepted(token) && !accepted(before), "csops_audittoken() refuses the token from before exec");
	write(server, "x", 1);
	waitpid(child, &status, 0);
	check(status == 0, "client");
	check(peer_token(server, &token) == ENOTCONN, "peer exited: ENOTCONN");
	check(!accepted(before), "csops_audittoken() refuses the token of a process that is gone");
	close(server);

	// the client is gone, but its child holds its end: its pid is free to be used again
	int hold[2];
	pipe(hold);
	fflush(stdout);
	child = fork();
	if (child == 0) {
		char byte;
		int client = socket(AF_UNIX, SOCK_STREAM, 0);
		connect(client, (struct sockaddr*)&address, sizeof address);
		if (fork() == 0) {
			close(hold[1]);
			read(hold[0], &byte, 1);
		}
		_exit(0);
	}
	server = accept(stream, NULL, NULL);
	waitpid(child, NULL, 0);
	pid_t pid = -1;
	socklen_t length = sizeof pid;
	check(getsockopt(server, SOL_LOCAL, LOCAL_PEERPID, &pid, &length) == 0 && pid == child, "client gone, end open: still its pid");
	check(peer_token(server, &token) == EINVAL, "client gone, end open: no token (EINVAL)");
	close(hold[1]);
	close(server);
	close(stream);
	unlink(address.sun_path);

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
