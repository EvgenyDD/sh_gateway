#ifndef RTC_H__
#define RTC_H__

#include "platform.h"
#include <stdint.h>

typedef struct
{
	uint8_t year;  // 0..99 (2000..2099)
	uint8_t month; // 1..12
	uint8_t day;   // 1..31
	uint8_t wday;  // 1..7
	uint8_t hour;  // 0..23
	uint8_t min;   // 0..59
	uint8_t sec;   // 0..59
} rtc_dt_t;

int rtc_init(void);
void mcu_rtc_get_date(RTC_DateTypeDef *RTC_DateStructure);
void mcu_rtc_get_time(RTC_TimeTypeDef *RTC_TimeStructure);

int mcu_rtc_set_time(uint8_t hours, uint8_t minutes, uint8_t seconds);
int mcu_rtc_set_date(uint16_t year, uint8_t weekday, uint8_t month, uint8_t date);
void rtc_set_td(void);

const char *mcu_rtc_weekday(uint8_t weekday);

uint32_t dt_to_unix(const rtc_dt_t *dt);
void unix_to_dt(uint32_t unix_sec, rtc_dt_t *dt);
uint64_t rtc_get_unix_ms(void);
void rtc_set_from_ntp_ms(uint64_t ntp_unix_ms);

#endif // RTC_H__