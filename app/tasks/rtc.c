#include "rtc.h"
#include "platform.h"

#define BKUP_REG RTC_BKP_DR4

int rtc_init(void)
{
	RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR | RCC_AHB1Periph_BKPSRAM, ENABLE);
	PWR_BackupAccessCmd(ENABLE);

	if(RTC_ReadBackupRegister(BKUP_REG) != 0x55aa)
	{
		RCC_LSEConfig(RCC_LSE_ON);
		volatile uint32_t cnt = 0;
		while(RCC_GetFlagStatus(RCC_FLAG_LSERDY) == RESET)
		{
			if(++cnt > 100000) return 1;
		}

		RCC_RTCCLKConfig(RCC_RTCCLKSource_LSE);
		RCC_RTCCLKCmd(ENABLE);

		RTC_InitTypeDef RTC_InitStructure;
		RTC_InitStructure.RTC_AsynchPrediv = 0x7F;
		RTC_InitStructure.RTC_SynchPrediv = 0xFF;
		RTC_InitStructure.RTC_HourFormat = RTC_HourFormat_24;
		RTC_Init(&RTC_InitStructure);

		RTC_TimeTypeDef RTC_TimeStructure;
		RTC_TimeStructure.RTC_H12 = 0;
		RTC_TimeStructure.RTC_Hours = 0;
		RTC_TimeStructure.RTC_Minutes = 0;
		RTC_TimeStructure.RTC_Seconds = 0;
		RTC_SetTime(RTC_Format_BIN, &RTC_TimeStructure);

		RTC_DateTypeDef RTC_DateStructure;
		RTC_DateStructure.RTC_Date = 1;
		RTC_DateStructure.RTC_Month = RTC_Month_January;
		RTC_DateStructure.RTC_WeekDay = RTC_Weekday_Thursday;
		RTC_DateStructure.RTC_Year = 0;
		RTC_SetDate(RTC_Format_BIN, &RTC_DateStructure);

		RTC_WriteBackupRegister(BKUP_REG, 0x55aa);
		return 3;
	}
	return 0;
}

void mcu_rtc_get_date(RTC_DateTypeDef *RTC_DateStructure)
{
	RTC_GetDate(RTC_Format_BIN, RTC_DateStructure);
	RTC_DateStructure->RTC_Year_True = 1970 + RTC_DateStructure->RTC_Year;
}

void mcu_rtc_get_time(RTC_TimeTypeDef *RTC_TimeStructure)
{
	RTC_GetTime(RTC_Format_BIN, RTC_TimeStructure);
}

int mcu_rtc_set_time(uint8_t hours, uint8_t minutes, uint8_t seconds)
{
	RTC_TimeTypeDef RTC_TimeStructure;
	RTC_TimeStructure.RTC_H12 = 0;
	RTC_TimeStructure.RTC_Hours = hours;
	RTC_TimeStructure.RTC_Minutes = minutes;
	RTC_TimeStructure.RTC_Seconds = seconds;
	return RTC_SetTime(RTC_Format_BIN, &RTC_TimeStructure);
}

int mcu_rtc_set_date(uint16_t year, uint8_t weekday, uint8_t month, uint8_t date)
{
	RTC_DateTypeDef RTC_DateStructure;
	RTC_DateStructure.RTC_Date = date;
	RTC_DateStructure.RTC_Month = month;
	RTC_DateStructure.RTC_WeekDay = weekday;
	RTC_DateStructure.RTC_Year = year - 1970;
	return RTC_SetDate(RTC_Format_BIN, &RTC_DateStructure);
}

void rtc_set_td(void)
{
	RTC_TimeTypeDef RTC_TimeStructure;

	RTC_TimeStructure.RTC_H12 = 0;
	RTC_TimeStructure.RTC_Hours = 0;
	RTC_TimeStructure.RTC_Minutes = 0;
	RTC_TimeStructure.RTC_Seconds = 0;
	RTC_SetTime(RTC_Format_BIN, &RTC_TimeStructure);

	RTC_DateTypeDef RTC_DateStructure;
	RTC_DateStructure.RTC_Date = 1;
	RTC_DateStructure.RTC_Month = RTC_Month_January;
	RTC_DateStructure.RTC_WeekDay = RTC_Weekday_Thursday;
	RTC_DateStructure.RTC_Year = 0; // 1970
	RTC_SetDate(RTC_Format_BIN, &RTC_DateStructure);
}

const char *mcu_rtc_weekday(uint8_t weekday)
{
	if(weekday == 1) return "MON";
	if(weekday == 2) return "TUE";
	if(weekday == 3) return "WED";
	if(weekday == 4) return "THU";
	if(weekday == 5) return "FRI";
	if(weekday == 6) return "SAT";
	if(weekday == 7) return "SUN";
	return "undef";
}

// (2000..2099) -> Unix timestamp (from 01.01.1970 00:00:00 UTC)
uint32_t dt_to_unix(const rtc_dt_t *dt)
{
	int32_t y = (int32_t)dt->year + 2000;
	int32_t m = (int32_t)dt->month;
	int32_t d = (int32_t)dt->day;

	y -= (m <= 2);
	int32_t era = y / 400;
	uint32_t yoe = (uint32_t)(y - era * 400);
	uint32_t doy = (153U * (uint32_t)(m + (m > 2 ? -3 : 9)) + 2U) / 5U + (uint32_t)d - 1U;
	uint32_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
	int32_t days = era * 146097 + (int32_t)doe - 719468;

	return (uint32_t)days * 86400U +
		   (uint32_t)dt->hour * 3600U +
		   (uint32_t)dt->min * 60U +
		   (uint32_t)dt->sec;
}

// Unix timestamp -> (2000..2099)
void unix_to_dt(uint32_t unix_sec, rtc_dt_t *dt)
{
	uint32_t days = unix_sec / 86400U;
	uint32_t rem = unix_sec % 86400U;

	dt->hour = (uint8_t)(rem / 3600U);
	rem %= 3600U;
	dt->min = (uint8_t)(rem / 60U);
	dt->sec = (uint8_t)(rem % 60U);

	dt->wday = (uint8_t)(((days + 3U) % 7U) + 1U);

	int32_t z = (int32_t)days + 719468;
	int32_t era = z / 146097;
	uint32_t doe = (uint32_t)(z - era * 146097);
	uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
	int32_t y = (int32_t)yoe + era * 400;
	uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
	uint32_t mp = (5U * doy + 2U) / 153U;

	dt->day = (uint8_t)(doy - (153U * mp + 2U) / 5U + 1U);
	dt->month = (uint8_t)(mp + (mp < 10U ? 3U : -9U));
	y += (dt->month <= 2U);

	dt->year = (y >= 2000) ? (uint8_t)(y - 2000) : 0;
}

uint64_t rtc_get_unix_ms(void) // Unix Epoch UTC
{
	RTC_TimeTypeDef rtc_time;
	RTC_DateTypeDef rtc_date;
	uint32_t ssr1, ssr2;

	do
	{
		ssr1 = RTC_GetSubSecond();
		RTC_GetTime(RTC_Format_BIN, &rtc_time);
		RTC_GetDate(RTC_Format_BIN, &rtc_date);
		ssr2 = RTC_GetSubSecond();
	} while(ssr1 != ssr2);

	rtc_dt_t dt = {
		.year = rtc_date.RTC_Year,
		.month = rtc_date.RTC_Month,
		.day = rtc_date.RTC_Date,
		.wday = rtc_date.RTC_WeekDay,
		.hour = rtc_time.RTC_Hours,
		.min = rtc_time.RTC_Minutes,
		.sec = rtc_time.RTC_Seconds};

	uint32_t unix_sec = dt_to_unix(&dt);

	uint32_t prediv_s = (RTC->PRER & 0x7FFFU);
	uint32_t ms = 0;
	if(ssr1 <= prediv_s)
	{
		ms = ((prediv_s - ssr1) * 1000U) / (prediv_s + 1U);
	}

	return (uint64_t)unix_sec * 1000ULL + (uint64_t)ms;
}

void rtc_set_from_ntp_ms(uint64_t ntp_unix_ms)
{
	uint32_t unix_sec = (uint32_t)((ntp_unix_ms + 500ULL) / 1000ULL);

	rtc_dt_t dt;
	unix_to_dt(unix_sec, &dt);

	RTC_TimeTypeDef rtc_time = {0};
	rtc_time.RTC_H12 = RTC_H12_AM;
	rtc_time.RTC_Hours = dt.hour;
	rtc_time.RTC_Minutes = dt.min;
	rtc_time.RTC_Seconds = dt.sec;

	RTC_DateTypeDef rtc_date = {0};
	rtc_date.RTC_Year = dt.year;
	rtc_date.RTC_Month = dt.month;
	rtc_date.RTC_Date = dt.day;
	rtc_date.RTC_WeekDay = dt.wday;

	RTC_SetTime(RTC_Format_BIN, &rtc_time);
	RTC_SetDate(RTC_Format_BIN, &rtc_date);
}
