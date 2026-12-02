#ifndef CO_CACHE_H__
#define CO_CACHE_H__

#include <stdint.h>

void co_cache_poll(uint32_t diff_ms);
const uint8_t *co_cache_get(uint8_t can_id);

#endif // CO_CACHE_H__