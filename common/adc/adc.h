#ifndef ANALOG_H__
#define ANALOG_H__

#include <stdint.h>
typedef struct
{
	float vin, vout, ir, i_sns, t_mcu, vbat, poe_sns[3];
} adc_val_t;

void adc_init(void);
void adc_track(uint32_t diff_ms);

extern adc_val_t adc_val;

#endif // ANALOG_H__