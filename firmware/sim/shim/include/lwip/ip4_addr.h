#pragma once
#include <stdint.h>

typedef struct {
    uint32_t addr;  // network byte order
} ip4_addr_t;

char *ip4addr_ntoa_r(const ip4_addr_t *addr, char *buf, int buflen);
