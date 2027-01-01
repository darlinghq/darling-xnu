// NECP client descriptors (necp_open and necp_client_action, syscalls 501 and 502; bsd/net/necp.h in the xnu
// sources): a client's path is evaluated against the host's interfaces and routes, the descriptor is readable while a
// result is unread, and the actions fail with the kernel's errors. See necp-client.md. Prints no addresses.
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <unistd.h>

extern int necp_open(int flags);
extern int necp_client_action(int necp_fd, uint32_t action, uint8_t* client_id, size_t client_id_len, uint8_t* buffer, size_t buffer_size);

enum {
	ACTION_ADD = 1, ACTION_REMOVE = 2, ACTION_COPY_PARAMETERS = 3, ACTION_COPY_RESULT = 4, ACTION_COPY_LIST = 5,
	ACTION_COPY_AGENT = 8, ACTION_COPY_INTERFACE = 9, ACTION_COPY_ROUTE_STATISTICS = 11, ACTION_UPDATE_CACHE = 14,
	ACTION_COPY_CLIENT_UPDATE = 15, ACTION_COPY_UPDATED_RESULT = 16, ACTION_CLAIM = 19,
};
enum {
	PARAMETER_BOUND_INTERFACE = 9, PARAMETER_REMOTE_ADDRESS = 13, PARAMETER_REQUIRE_IF_TYPE = 111,
	PARAMETER_FLAGS = 250, PARAMETER_FLAG_LISTENER = 0x8,
};
enum {
	RESULT_CLIENT_ID = 1, RESULT_POLICY_RESULT = 2, RESULT_POLICY_RESULT_PARAMETER = 3, RESULT_INTERFACE_INDEX = 5,
	RESULT_FLAGS = 7, RESULT_INTERFACE = 8, RESULT_EFFECTIVE_MTU = 10, RESULT_GATEWAY = 212,
};
enum {
	FLAG_IS_LOCAL = 0x1, FLAG_IS_DIRECT = 0x2, FLAG_HAS_IPV4 = 0x4, FLAG_HAS_IPV6 = 0x8, FLAG_SATISFIED = 0x20,
	FLAG_IS_GLOBAL_INTERNET = 0x100000,
};
#define POLICY_PASS 1
#define POLICY_SOCKET_SCOPED 12
#define FUNCTIONAL_CELLULAR 5
#define INTERFACE_DETAILS_SIZE 116

static int failures;

static void check(int condition, const char* what)
{
	if (!condition) {
		printf("FAIL: %s (errno %d)\n", what, errno);
		failures++;
	}
}

static size_t tlv(uint8_t* out, uint8_t type, uint32_t length, const void* value)
{
	out[0] = type;
	memcpy(out + 1, &length, 4);
	memcpy(out + 5, value, length);
	return 5 + length;
}

// Finds TLV `type` in a result; returns its length or -1.
static int find(const uint8_t* result, int size, uint8_t type, int nth, uint8_t* value, size_t capacity)
{
	int offset = 0;
	while (offset + 5 <= size) {
		uint32_t length;
		memcpy(&length, result + offset + 1, 4);
		if (offset + 5 + (int)length > size)
			return -1;
		if (result[offset] == type && nth-- == 0) {
			memcpy(value, result + offset + 5, length < capacity ? length : capacity);
			return length;
		}
		offset += 5 + length;
	}
	return -1;
}

static uint32_t find_u32(const uint8_t* result, int size, uint8_t type, int* present)
{
	uint32_t value = 0;
	int length = find(result, size, type, 0, (uint8_t*)&value, sizeof value);
	if (present)
		*present = length == 4;
	return value;
}

static int readable(int fd)
{
	struct pollfd entry = { fd, POLLIN, 0 };
	return poll(&entry, 1, 0) == 1 && (entry.revents & POLLIN);
}

struct client {
	uint8_t id[16];
	uint8_t result[2048];
	int size;
};

// Adds a client and reads its result.
static int add(int fd, const uint8_t* parameters, size_t length, struct client* client, const char* what)
{
	char text[160];
	memset(client, 0, sizeof *client);
	snprintf(text, sizeof text, "%s: add", what);
	int status = necp_client_action(fd, ACTION_ADD, client->id, 16, (uint8_t*)parameters, length);
	check(status == 0, text);
	if (status != 0)
		return -1;
	snprintf(text, sizeof text, "%s: readable after add", what);
	check(readable(fd), text);
	client->size = necp_client_action(fd, ACTION_COPY_RESULT, client->id, 16, client->result, sizeof client->result);
	snprintf(text, sizeof text, "%s: copy result", what);
	check(client->size > 0, text);
	snprintf(text, sizeof text, "%s: not readable after copy", what);
	check(!readable(fd), text);
	snprintf(text, sizeof text, "%s: result starts with flags, client ID, policy", what);
	check(client->size >= 39 && client->result[0] == RESULT_FLAGS && client->result[9] == RESULT_CLIENT_ID &&
		memcmp(client->result + 14, client->id, 16) == 0 && client->result[30] == RESULT_POLICY_RESULT, text);
	return client->size > 0 ? 0 : -1;
}

static void removeClient(int fd, struct client* client)
{
	check(necp_client_action(fd, ACTION_REMOVE, client->id, 16, NULL, 0) == 0, "remove");
}

static uint32_t flags_of(const struct client* client)
{
	return find_u32(client->result, client->size, RESULT_FLAGS, NULL);
}

int main(void)
{
	char loopback[IFNAMSIZ] = "";
	struct ifaddrs* list;
	check(getifaddrs(&list) == 0, "getifaddrs");
	for (struct ifaddrs* entry = list; entry; entry = entry->ifa_next) {
		if ((entry->ifa_flags & IFF_LOOPBACK) && !loopback[0])
			strlcpy(loopback, entry->ifa_name, sizeof loopback);
	}
	freeifaddrs(list);
	check(loopback[0] != 0, "a loopback interface exists");
	unsigned loopback_index = if_nametoindex(loopback);

	int fd = necp_open(0);
	check(fd >= 0, "necp_open");
	if (fd < 0)
		return 1;
	check(fcntl(fd, F_GETFD) == FD_CLOEXEC, "descriptor is close-on-exec");
	check(!readable(fd), "a new descriptor is not readable");

	uint8_t parameters[256];
	size_t length;
	uint32_t zero = 0;
	struct client client;

	// A client with no requirements: the default path.
	length = tlv(parameters, PARAMETER_FLAGS, 4, &zero);
	int default_route = 0;
	unsigned routed = 0;
	if (add(fd, parameters, length, &client, "default path") == 0) {
		uint32_t flags = flags_of(&client);
		int present;
		routed = find_u32(client.result, client.size, RESULT_INTERFACE_INDEX, &present);
		default_route = (flags & FLAG_SATISFIED) != 0;
		if (default_route) {
			char name[IFNAMSIZ];
			check(present && routed != 0 && if_indextoname(routed, name) != NULL, "default path: routed interface exists");
			check(find_u32(client.result, client.size, RESULT_EFFECTIVE_MTU, &present) > 0 && present, "default path: MTU");
			uint32_t interface[2];
			check(find(client.result, client.size, RESULT_INTERFACE, 0, (uint8_t*)interface, sizeof interface) == 8 &&
				interface[1] == routed, "default path: interface TLV");
			check(flags & (FLAG_HAS_IPV4 | FLAG_HAS_IPV6), "default path: IPv4 or IPv6");
			uint8_t gateway[28];
			if (flags & FLAG_IS_GLOBAL_INTERNET) {
				check(find(client.result, client.size, RESULT_GATEWAY, 0, gateway, sizeof gateway) == 28 &&
					(gateway[1] == AF_INET || gateway[1] == AF_INET6), "default path: gateway");
			}
			check(!(flags & FLAG_IS_LOCAL), "default path: not local");
		} else {
			printf("note: no default route, default path checks skipped\n");
			check(flags == 0 || !(flags & FLAG_IS_LOCAL), "default path: unsatisfied");
		}

		uint8_t buffer[2048];
		check(necp_client_action(fd, ACTION_COPY_UPDATED_RESULT, client.id, 16, buffer, sizeof buffer) == 0,
			"unchanged result: copy updated result gives 0");
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_RESULT, client.id, 16, buffer, 8) == -1 && errno == EINVAL,
			"short result buffer: EINVAL");
		int copied = necp_client_action(fd, ACTION_COPY_PARAMETERS, client.id, 16, buffer, sizeof buffer);
		check(copied == (int)length && memcmp(buffer, parameters, length) == 0, "copy parameters");
		check(necp_client_action(fd, ACTION_COPY_ROUTE_STATISTICS, client.id, 16, buffer, 256) == 0, "route statistics");
		removeClient(fd, &client);
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_RESULT, client.id, 16, buffer, sizeof buffer) == -1 && errno == ENOENT,
			"removed client: ENOENT");
	}

	// Interface details of the routed interface.
	if (routed) {
		uint8_t details[512];
		memset(details, 0xee, sizeof details);
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, (uint8_t*)&routed, 4, details, sizeof details) == 0, "copy interface");
		char name[IFNAMSIZ];
		uint32_t fields[6];
		memcpy(fields, details + 24, sizeof fields);
		check(if_indextoname(routed, name) && strcmp((char*)details, name) == 0, "copy interface: name");
		check(fields[0] == routed && fields[5] > 0, "copy interface: index and MTU");
		check(details[INTERFACE_DETAILS_SIZE] == 0xee && details[INTERFACE_DETAILS_SIZE - 1] != 0xee, "copy interface: 116 bytes");
	}
	{
		uint8_t details[512];
		uint32_t index = loopback_index;
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, (uint8_t*)&index, 4, details, sizeof details) == 0, "copy loopback interface");
		uint32_t fields[6];
		memcpy(fields, details + 24, sizeof fields);
		check(fields[0] == loopback_index && fields[2] == 1, "loopback interface: functional type loopback");
		index = 0;
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, (uint8_t*)&index, 4, details, sizeof details) == -1 && errno == ENOENT,
			"interface 0: ENOENT");
		index = 9999;
		memset(details, 0xee, sizeof details);
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, (uint8_t*)&index, 4, details, sizeof details) == 0 &&
			details[0] == 0 && details[24] == 0, "unknown interface: empty details");
		index = loopback_index;
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, (uint8_t*)&index, 4, details, 40) == -1 && errno == EINVAL,
			"short interface buffer: EINVAL");
		uint8_t sixteen[16] = { 1 };
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_INTERFACE, sixteen, 16, details, sizeof details) == -1 && errno == EINVAL,
			"interface index of 16 bytes: EINVAL");
	}

	// Bound to the loopback interface: local, direct, scoped.
	length = tlv(parameters, PARAMETER_BOUND_INTERFACE, strlen(loopback) + 1, loopback);
	if (add(fd, parameters, length, &client, "bound to loopback") == 0) {
		int present;
		check(flags_of(&client) == (FLAG_SATISFIED | FLAG_IS_LOCAL | FLAG_IS_DIRECT), "bound to loopback: local and direct");
		check(find_u32(client.result, client.size, RESULT_POLICY_RESULT, NULL) == POLICY_SOCKET_SCOPED, "bound to loopback: scoped");
		check(find_u32(client.result, client.size, RESULT_POLICY_RESULT_PARAMETER, &present) == loopback_index && present,
			"bound to loopback: scoped to it");
		check(find_u32(client.result, client.size, RESULT_INTERFACE_INDEX, NULL) == loopback_index, "bound to loopback: routed over it");
		removeClient(fd, &client);
	}

	// A bound interface that does not exist is ignored.
	length = tlv(parameters, PARAMETER_BOUND_INTERFACE, 4, "zz9");
	if (add(fd, parameters, length, &client, "bound to a missing interface") == 0) {
		check((flags_of(&client) & FLAG_SATISFIED) == (default_route ? FLAG_SATISFIED : 0), "bound to a missing interface: as unbound");
		removeClient(fd, &client);
	}

	// A remote loopback address goes over the loopback interface.
	{
		uint8_t address[29] = { 32, 16, AF_INET };
		address[5] = 127;
		address[8] = 1;
		length = tlv(parameters, PARAMETER_REMOTE_ADDRESS, sizeof address, address);
		if (add(fd, parameters, length, &client, "remote 127.0.0.1") == 0) {
			check(flags_of(&client) == (FLAG_SATISFIED | FLAG_IS_LOCAL | FLAG_IS_DIRECT), "remote 127.0.0.1: local and direct");
			check(find_u32(client.result, client.size, RESULT_POLICY_RESULT, NULL) == POLICY_PASS, "remote 127.0.0.1: passes");
			check(find_u32(client.result, client.size, RESULT_INTERFACE_INDEX, NULL) == loopback_index, "remote 127.0.0.1: over loopback");
			removeClient(fd, &client);
		}
	}

	// A required interface type that no interface has: unsatisfied, nothing but flags, client ID and policy.
	{
		uint8_t type = FUNCTIONAL_CELLULAR;
		length = tlv(parameters, PARAMETER_REQUIRE_IF_TYPE, 1, &type);
		if (add(fd, parameters, length, &client, "require cellular") == 0) {
			check(client.size == 39 && flags_of(&client) == 0, "require cellular: empty result");
			removeClient(fd, &client);
		}
	}

	// A listener is satisfied but neither local, direct nor global.
	{
		uint32_t flags = PARAMETER_FLAG_LISTENER;
		length = tlv(parameters, PARAMETER_FLAGS, 4, &flags);
		if (add(fd, parameters, length, &client, "listener") == 0) {
			uint32_t result = flags_of(&client);
			check(result & FLAG_SATISFIED, "listener: satisfied");
			check(!(result & (FLAG_IS_LOCAL | FLAG_IS_DIRECT | FLAG_IS_GLOBAL_INTERNET)), "listener: not local, direct or global");
			removeClient(fd, &client);
		}
	}

	// Wildcard copies: the first client with an unread result.
	{
		uint8_t none[16] = {0}, buffer[2048];
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_RESULT, none, 16, buffer, sizeof buffer) == -1 && errno == ENOENT,
			"wildcard copy with nothing unread: ENOENT");
		length = tlv(parameters, PARAMETER_FLAGS, 4, &zero);
		uint8_t id[16];
		check(necp_client_action(fd, ACTION_ADD, id, 16, parameters, length) == 0, "wildcard: add");

		// kqueue reports the unread result.
		int queue = kqueue();
		struct kevent change, event;
		EV_SET(&change, fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
		struct timespec none_time = { 0, 0 };
		check(kevent(queue, &change, 1, &event, 1, &none_time) == 1 && event.ident == (uintptr_t)fd, "kqueue: readable after add");

		int size = necp_client_action(fd, ACTION_COPY_RESULT, none, 16, buffer, sizeof buffer);
		check(size > 30 && memcmp(buffer + 14, id, 16) == 0, "wildcard copy: the new client's result");
		check(kevent(queue, NULL, 0, &event, 1, &none_time) == 0, "kqueue: nothing after the copy");
		close(queue);
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_UPDATED_RESULT, none, 16, buffer, sizeof buffer) == -1 && errno == ENOENT,
			"wildcard copy updated with nothing unread: ENOENT");
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_RESULT, NULL, 0, buffer, sizeof buffer) == -1 && errno == ENOENT,
			"copy without a client ID and nothing unread: ENOENT");
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_RESULT, id, 15, buffer, sizeof buffer) == -1 && errno == ERANGE,
			"client ID of 15 bytes: ERANGE");
		check(necp_client_action(fd, ACTION_REMOVE, id, 16, NULL, 0) == 0, "wildcard: remove");
	}

	// Errors.
	{
		uint8_t id[16] = {0}, other[16] = { 1 }, buffer[4096] = {0};
		errno = 0;
		check(necp_client_action(fd, ACTION_ADD, id, 16, buffer, 0) == -1 && errno == EINVAL, "add without parameters: EINVAL");
		errno = 0;
		check(necp_client_action(fd, ACTION_ADD, id, 16, buffer, 4096) == -1 && errno == EINVAL, "add with 4096 bytes: EINVAL");
		uint32_t count = 0;
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_LIST, NULL, 0, (uint8_t*)&count, 4) == -1 && errno == EACCES,
			"copy list without observing: EACCES");
		errno = 0;
		check(necp_client_action(fd, ACTION_UPDATE_CACHE, NULL, 0, buffer, 0) == -1 && errno == EINVAL, "update cache without data: EINVAL");
		errno = 0;
		check(necp_client_action(fd, 99, NULL, 0, NULL, 0) == -1 && errno == EINVAL, "unknown action: EINVAL");
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_CLIENT_UPDATE, NULL, 0, buffer, sizeof buffer) == -1 && errno == EINVAL,
			"client update without push observing: EINVAL");
		errno = 0;
		check(necp_client_action(fd, ACTION_COPY_AGENT, other, 16, buffer, sizeof buffer) == -1 && errno == ENOENT,
			"unknown agent: ENOENT");
		errno = 0;
		check(necp_client_action(fd, ACTION_CLAIM, other, 16, NULL, 0) == -1 && errno == ENOENT, "claim unknown client: ENOENT");
		errno = 0;
		check(necp_client_action(fd, ACTION_REMOVE, other, 16, NULL, 0) == -1 && errno == ENOENT, "remove unknown client: ENOENT");
		int null_fd = open("/dev/null", O_RDONLY);
		errno = 0;
		check(necp_client_action(null_fd, ACTION_COPY_RESULT, id, 16, buffer, sizeof buffer) == -1 && errno == ENODEV,
			"action on another descriptor: ENODEV");
		close(null_fd);
		errno = 0;
		check(necp_client_action(999, ACTION_COPY_RESULT, id, 16, buffer, sizeof buffer) == -1 && errno == EBADF,
			"action on a closed descriptor: EBADF");
	}

	close(fd);
	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
