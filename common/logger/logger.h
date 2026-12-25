#ifndef LOGGER_H__
#define LOGGER_H__

#include <stdint.h>

int logger_init(void);
void logger_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
int logger_erase(void);
uint32_t logger_get_entry_count(void);
const char *logger_get_entry(uint32_t n, uint32_t *seq_id, uint64_t *ts);

#endif // LOGGER_H__