/* SPDX-License-Identifier: GPL-3.0-only */

#include "../libsyscall/wrappers/skywalk/channel_attributes.h"

#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define LOAD(name) \
    __typeof__(&name) name = dlsym(RTLD_DEFAULT, #name); \
    if (!name) { \
        fprintf(stderr, "%s\n", dlerror()); \
        return 1; \
    }

int main(void)
{
    LOAD(os_channel_attr_create)
    LOAD(os_channel_attr_destroy)
    LOAD(os_channel_attr_clone)
    LOAD(os_channel_attr_get)
    LOAD(os_channel_attr_set)
    LOAD(os_channel_attr_get_key)
    LOAD(os_channel_attr_set_key)

    channel_attr_t attr = os_channel_attr_create();
    assert(attr);
    uint64_t value = UINT64_MAX;
    assert(os_channel_attr_get(attr, CHANNEL_ATTR_TX_RINGS, &value) == 0 && value == 0);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_TX_RINGS, 1) == ENOTSUP);
    assert(os_channel_attr_get(attr, CHANNEL_ATTR_NO_AUTO_SYNC, &value) == 0 && value == 1);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_NO_AUTO_SYNC, 0) == ENOTSUP);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_NO_AUTO_SYNC, 5) == 0);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_TX_LOWAT_UNIT, 2) == EINVAL);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_TX_LOWAT_UNIT, 1) == 0);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_TX_LOWAT_VALUE, UINT64_MAX) == 0);
    assert(os_channel_attr_get(attr, CHANNEL_ATTR_TX_LOWAT_VALUE, &value) == 0 && value == UINT32_MAX);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_NEXUS_TYPE, 0) == EINVAL);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_FILTER, 1) == 0);
    assert(os_channel_attr_get(attr, CHANNEL_ATTR_FILTER, &value) == EINVAL);
    assert(os_channel_attr_get(attr, (channel_attr_type_t)-1, &value) == EINVAL);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_LOW_LATENCY, 8) == 0);

    const unsigned char expected[] = {0, 0xff, 0x7f};
    unsigned char key[sizeof(expected)] = {0};
    assert(os_channel_attr_set_key(attr, expected, sizeof(expected)) == 0);
    assert(os_channel_attr_set_key(attr, NULL, 1) == EINVAL);
    assert(os_channel_attr_set_key(attr, expected, UINT32_MAX) == EINVAL);

    channel_attr_t clone = os_channel_attr_clone(attr);
    assert(clone);
    assert(os_channel_attr_set_key(attr, NULL, 0) == 0);
    assert(os_channel_attr_set(attr, CHANNEL_ATTR_LOW_LATENCY, 0) == 0);
    os_channel_attr_destroy(attr);

    assert(os_channel_attr_get(clone, CHANNEL_ATTR_LOW_LATENCY, &value) == 0 && value == 1);
    uint32_t length = 0;
    assert(os_channel_attr_get_key(clone, NULL, &length) == 0 && length == sizeof(expected));
    length = 1;
    assert(os_channel_attr_get_key(clone, key, &length) == ENOMEM && length == 1);
    length = sizeof(key);
    assert(os_channel_attr_get_key(clone, key, &length) == 0 && length == sizeof(key));
    assert(memcmp(expected, key, sizeof(key)) == 0);
    os_channel_attr_destroy(clone);

    clone = os_channel_attr_clone(NULL);
    assert(clone);
    assert(os_channel_attr_get(clone, CHANNEL_ATTR_NO_AUTO_SYNC, &value) == 0 && value == 1);
    os_channel_attr_destroy(clone);
    puts("PASS: Skywalk channel attributes");
    return 0;
}
