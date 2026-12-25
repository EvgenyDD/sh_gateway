#ifndef TM1637_H__
#define TM1637_H__

#include <stdbool.h>
#include <stdint.h>

int tm1637_init(void);

int tm1637_brightness(uint8_t brightness_0_8);
int tm1637_raw(const uint8_t *data);
int tm1637_str(bool semicolon, const char *str);
int tm1637_printf(bool semicolon, const char *format, ...) __attribute__((format(printf, 2, 3)));
int tm1637_clear(void);

#endif // TM1637_H__