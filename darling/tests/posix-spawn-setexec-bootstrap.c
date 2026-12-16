// Copyright (C) 2026 Lubos Dolezel
// Invoke with an absolute executable path. The sender retains both receive rights across exec.
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
extern int posix_spawnattr_setspecialport_np(posix_spawnattr_t *, mach_port_t, int);
typedef int (*set_dataless_policy)(posix_spawnattr_t *, int);
typedef int (*set_registered_ports)(posix_spawnattr_t *, mach_port_t[], uint32_t);

static void check(const char *op, long actual, long expected)
{
    if (actual != expected) {
        fprintf(stderr, "%s got=%ld expected=%ld\n", op, actual, expected);
        exit(1);
    }
}

static mach_port_t get_bootstrap(void)
{
    mach_port_t port;
    check("get bootstrap", task_get_bootstrap_port(mach_task_self(), &port), KERN_SUCCESS);
    return port;
}

static int set_ports(posix_spawnattr_t *attr, mach_port_t first, mach_port_t second, mach_port_t third)
{
    set_registered_ports setter = (set_registered_ports)dlsym(RTLD_DEFAULT,
        "posix_spawnattr_set_registered_ports_np");
    if (setter == NULL) {
        fprintf(stderr, "missing registered port setter\n");
        exit(7);
    }
    mach_port_t names[] = { first, second, third };
    return setter(attr, names, 3);
}

static mach_port_t check_registered_ports(int installed)
{
    mach_port_array_t ports;
    mach_msg_type_number_t count;
    check("look up registered ports", mach_ports_lookup(mach_task_self(), &ports, &count), KERN_SUCCESS);
    check("number of registered slots", count, 3);
    mach_port_t first = ports[0];
    check("first slot contains a right", MACH_PORT_VALID(first), installed);
    check("second slot remains null", ports[1], MACH_PORT_NULL);
    check("last slot matches first", ports[2], first);
    vm_deallocate(mach_task_self(), (vm_address_t)ports, count * sizeof(*ports));
    return first;
}

static mach_port_t receive_port(void)
{
    mach_port_t port;
    check("allocate receive right", mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE,
        &port), KERN_SUCCESS);
    check("create send right", mach_port_insert_right(mach_task_self(), port, port,
        MACH_MSG_TYPE_MAKE_SEND), KERN_SUCCESS);
    return port;
}

struct port_reply {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t port;
};

static mach_port_t request_port(mach_port_t initial)
{
    mach_port_t receiver = receive_port();
    union {
        mach_msg_header_t request;
        struct port_reply reply;
        unsigned char bytes[256];
    } message = {0};
    message.request = (mach_msg_header_t) {
        .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE),
        .msgh_size = sizeof(message.request),
        .msgh_remote_port = initial,
        .msgh_local_port = receiver,
        .msgh_id = 43151,
    };
    check("request alternate bootstrap", mach_msg(&message.request,
        MACH_SEND_MSG | MACH_RCV_MSG | MACH_RCV_TIMEOUT, sizeof(message.request),
        sizeof(message), receiver, 6000, MACH_PORT_NULL), KERN_SUCCESS);
    check("port reply id", message.reply.header.msgh_id, 43152);
    check("port descriptor count", message.reply.body.msgh_descriptor_count, 1);
    return message.reply.port.name;
}

static void provide_port(mach_port_t initial, mach_port_t alternate)
{
    union {
        mach_msg_header_t header;
        unsigned char bytes[256];
    } request;
    check("read port request", mach_msg(&request.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        0, sizeof(request), initial, 6000, MACH_PORT_NULL), KERN_SUCCESS);
    check("port request id", request.header.msgh_id, 43151);
    struct port_reply reply = {
        .header = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0) | MACH_MSGH_BITS_COMPLEX,
            .msgh_size = sizeof(reply),
            .msgh_remote_port = request.header.msgh_remote_port,
            .msgh_id = 43152,
        },
        .body = { .msgh_descriptor_count = 1 },
        .port = {
            .name = alternate,
            .disposition = MACH_MSG_TYPE_COPY_SEND,
            .type = MACH_MSG_PORT_DESCRIPTOR,
        },
    };
    check("provide alternate bootstrap", mach_msg(&reply.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
        sizeof(reply), 0, MACH_PORT_NULL, 2000, MACH_PORT_NULL), KERN_SUCCESS);
}

static void replace(char *self)
{
    mach_port_t initial = get_bootstrap();
    mach_port_t alternate = request_port(initial);
    check("valid alternate port", MACH_PORT_VALID(alternate), 1);

    posix_spawnattr_t attr;
    check("init spawn attributes", posix_spawnattr_init(&attr), 0);
    check("set replace flag", posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC), 0);
    check("set bootstrap attr", posix_spawnattr_setspecialport_np(&attr, alternate,
        TASK_BOOTSTRAP_PORT), 0);
    check("set registered ports", set_ports(&attr, alternate, MACH_PORT_NULL, alternate), 0);
    set_dataless_policy set_policy = (set_dataless_policy)dlsym(RTLD_DEFAULT,
        "posix_spawnattr_setdataless_iopolicy_np");
    if (set_policy == NULL) {
        fprintf(stderr, "missing dataless setter\n");
        exit(6);
    }
    check("set dataless attr", set_policy(&attr, IOPOL_MATERIALIZE_DATALESS_FILES_OFF), 0);
    char *args[] = { self, "replacement", NULL, NULL };
    check("missing executable", posix_spawn(NULL, "/no-such-executable-43150",
        NULL, &attr, args, environ), ENOENT);
    check("original bootstrap after missing executable", get_bootstrap(), initial);

    const size_t oversized_length = 4 * 1024 * 1024;
    char *oversized = malloc(oversized_length);
    if (oversized == NULL)
        exit(3);
    memset(oversized, 'x', oversized_length - 1);
    oversized[oversized_length - 1] = '\0';
    args[2] = oversized;
    check("exec failure after checkout", posix_spawn(NULL, self, NULL, &attr, args, environ), E2BIG);
    check("original bootstrap after exec failure", get_bootstrap(), initial);
    check_registered_ports(0);
    check("old policy after exec failure", getiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES,
        IOPOL_SCOPE_PROCESS), IOPOL_MATERIALIZE_DATALESS_FILES_ON);
    free(oversized);
    args[2] = NULL;

    int ret = posix_spawn(NULL, self, NULL, &attr, args, environ);
    fprintf(stderr, "replacement returned %d\n", ret);
    exit(4);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        const int replacement = strcmp(argv[1], "replacement") == 0;
        const mach_port_t port = check_registered_ports(1);
        check("bootstrap port changed only for replacement", port == get_bootstrap(), replacement);
        check("policy in spawned image", getiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES,
            IOPOL_SCOPE_PROCESS), replacement ? IOPOL_MATERIALIZE_DATALESS_FILES_OFF :
            IOPOL_MATERIALIZE_DATALESS_FILES_ON);
        mach_msg_header_t header = {
            .msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
            .msgh_size = sizeof(header),
            .msgh_remote_port = port,
            .msgh_id = replacement ? 43150 : 43153,
        };
        check("send from replaced image", mach_msg(&header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
            sizeof(header), 0, MACH_PORT_NULL, 2000, MACH_PORT_NULL), KERN_SUCCESS);
        return 0;
    }
    if (argv[0][0] != '/') {
        fprintf(stderr, "Invoke with an absolute executable path\n");
        return 2;
    }
    alarm(20);
    check("enable dataless in parent", setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES,
        IOPOL_SCOPE_PROCESS, IOPOL_MATERIALIZE_DATALESS_FILES_ON), 0);
    mach_port_t initial = receive_port();
    mach_port_t alternate = receive_port();
    check("set old bootstrap", task_set_bootstrap_port(mach_task_self(), initial), KERN_SUCCESS);
    check("start with empty registered ports", mach_ports_register(mach_task_self(), NULL, 0), KERN_SUCCESS);
    pid_t pid = fork();
    if (pid < 0)
        return 5;
    if (pid == 0)
        replace(argv[0]);
    provide_port(initial, alternate);
    struct {
        mach_msg_header_t header;
        mach_msg_max_trailer_t trailer;
    } message;
    kern_return_t result = mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        0, sizeof(message), alternate, 6000, MACH_PORT_NULL);
    int status;
    check("wait child", waitpid(pid, &status, 0), pid);
    printf("replacement message=%#x child_status=%d\n", result, status);
    check("child exit", status, 0);
    check("get replacement message", result, KERN_SUCCESS);
    check("message id", message.header.msgh_id, 43150);

    posix_spawnattr_t attr;
    check("init forked spawn attributes", posix_spawnattr_init(&attr), 0);
    mach_port_t receive_only;
    check("allocate receive-only right", mach_port_allocate(mach_task_self(),
        MACH_PORT_RIGHT_RECEIVE, &receive_only), KERN_SUCCESS);
    char *args[] = { argv[0], "forked", NULL };
    check("encode invalid registered right", set_ports(&attr, alternate, receive_only, alternate), 0);
    check("reject invalid registered right", posix_spawn(&pid, argv[0], NULL, &attr, args, environ), EINVAL);
    posix_spawnattr_destroy(&attr);

    check("reinit forked spawn attributes", posix_spawnattr_init(&attr), 0);
    check("encode valid registered rights", set_ports(&attr, alternate, MACH_PORT_NULL, alternate), 0);
    check("spawn with registered rights", posix_spawn(&pid, argv[0], NULL, &attr, args, environ), 0);
    posix_spawnattr_destroy(&attr);
    check("receive from forked spawn", mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
        0, sizeof(message), alternate, 6000, MACH_PORT_NULL), KERN_SUCCESS);
    check("forked spawn message ID", message.header.msgh_id, 43153);
    check("wait forked spawn", waitpid(pid, &status, 0), pid);
    check("forked spawn exit", status, 0);
    check_registered_ports(0);
    check("parent bootstrap unchanged", get_bootstrap(), initial);
    check("parent policy unchanged", getiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES,
        IOPOL_SCOPE_PROCESS), IOPOL_MATERIALIZE_DATALESS_FILES_ON);
    return 0;
}
