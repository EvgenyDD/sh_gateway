#include "can_driver.h"
#include <string.h>

extern uint32_t can_tx_msg;

#define _INAK_TIMEOUT ((uint32_t)0x00FFFFFF)

static bool can2_use = false;

void can_drv_init(bool init_can2)
{
	can2_use = init_can2;
	RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
	RCC_APB1PeriphClockCmd(RCC_APB1Periph_CAN1, ENABLE);

	GPIO_PinAFConfig(GPIOA, GPIO_PinSource11, GPIO_AF_CAN1);
	GPIO_PinAFConfig(GPIOA, GPIO_PinSource12, GPIO_AF_CAN1);

	if(can2_use)
	{
		RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOB, ENABLE);
		RCC_APB1PeriphClockCmd(RCC_APB1Periph_CAN2, ENABLE);

		GPIO_PinAFConfig(GPIOB, GPIO_PinSource5, GPIO_AF_CAN2);
		GPIO_PinAFConfig(GPIOB, GPIO_PinSource6, GPIO_AF_CAN2);
	}

	/* Configure CAN RX and TX pins */
	GPIO_InitTypeDef GPIO_InitStruct = {0};
	GPIO_InitStruct.GPIO_Pin = GPIO_Pin_11 | GPIO_Pin_12;
	GPIO_InitStruct.GPIO_Mode = GPIO_Mode_AF;
	GPIO_InitStruct.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStruct.GPIO_OType = GPIO_OType_PP;
	GPIO_InitStruct.GPIO_PuPd = GPIO_PuPd_UP;
	GPIO_Init(GPIOA, &GPIO_InitStruct);

	if(can2_use)
	{
		GPIO_InitStruct.GPIO_Pin = GPIO_Pin_5 | GPIO_Pin_6;
		GPIO_Init(GPIOB, &GPIO_InitStruct);
	}
}

static void _can_drv_leave_init_mode(CAN_TypeDef *dev)
{
	uint32_t reg = dev->BTR;
	reg &= ~CAN_BTR_SILM;
	reg &= ~CAN_BTR_LBKM;
	dev->BTR = reg;
	dev->MCR &= (uint32_t)~CAN_MCR_INRQ;
	volatile uint32_t cnt = _INAK_TIMEOUT;
	while((dev->MSR & CAN_MSR_INAK) != 0U && --cnt)
		;
}

static void _can_drv_enter_init_mode(CAN_TypeDef *dev)
{
	dev->MCR |= CAN_MCR_INRQ;
	volatile uint32_t cnt = _INAK_TIMEOUT;
	while((dev->MSR & CAN_MSR_INAK) == 0U && --cnt)
		;
}

static void _can_drv_start(CAN_TypeDef *dev)
{
	dev->IER |= CAN_IER_LECIE | CAN_IER_BOFIE | CAN_IER_EPVIE | CAN_IER_EWGIE;

	dev->MCR &= (uint32_t)~CAN_MCR_NART;  // disable no auto-retransmit
	dev->MCR |= CAN_MCR_ABOM;			  // enable bus off recovery
	dev->MCR |= CAN_MCR_AWUM;			  // enable sleep recovery
	dev->MCR |= CAN_MCR_TXFP;			  // transmit order chronologically
	dev->MCR &= (uint32_t)~CAN_MCR_SLEEP; // disable sleep mode

	if(dev == CAN1)
	{
		SET_BIT(CAN1->FMR, CAN_FMR_FINIT);

		CAN1->FA1R = 0; // deactivate all filters
		// default: CAN2SB = 14 (0..13 for CAN1, 14..27 for CAN2)
		CAN1->FMR = (14 << 8);	  // CAN2 start bank
		CAN1->FM1R = 0;			  // all filters in mask mode
		CAN1->FS1R = 0x0fffffffu; // all filters in single 32bit mode
		CAN1->FFA1R = 0x0u;		  // assign all filters to FIFO0

		for(int i = 0; i < CAN_FILT_NUM; i++)
		{
			CAN1->sFilterRegister[i].FR1 = 0;
			CAN1->sFilterRegister[i].FR2 = 0;
		}

		CLEAR_BIT(CAN1->FMR, CAN_FMR_FINIT);
	}
}

static int32_t _can_drv_check_set_bitrate(CAN_TypeDef *dev, int32_t bit_rate, bool is_set)
{
	int32_t res = 0;

	do
	{
		int32_t tqs, brp;
		for(brp = 1; brp < 0x400; brp++)
		{
			tqs = F_OSC_CAN / brp / bit_rate;
			if(tqs >= 5 && tqs <= 16 && (F_OSC_CAN / brp / tqs == bit_rate)) break;
		}
		if(brp >= 0x400) break;

		int32_t tseg1, tseg2;
		tseg1 = tseg2 = (tqs - 1) / 2;
		if(tqs - (1 + tseg1 + tseg2) == 1)
		{
			tseg1++;
		}

		if(tseg2 > 8)
		{
			tseg1 += tseg2 - 8;
			tseg2 = 8;
		}

		if(is_set)
		{
			uint32_t reg = dev->BTR;
			reg &= ~(0x3ffU | (0x7fU << 16U));
			reg |= (uint32_t)(brp - 1) | ((uint32_t)(tseg1 - 1) << 16U) | ((uint32_t)(tseg2 - 1) << 20U);
			dev->BTR = reg;
		}

		res = bit_rate;
	} while(0);

	return res;
}

static void _can_drv_reset_module(CAN_TypeDef *dev)
{
	SET_BIT(dev->MCR, CAN_MCR_RESET);
	while(dev->MCR & CAN_MCR_RESET)
		;
}

// Filter configuration is performed via CAN1
// CAN1: filt 0–13, CAN2: filt 14–27
static void _can_drv_set_rx_filter(uint32_t filter, uint32_t id, uint32_t mask)
{
	SET_BIT(CAN1->FMR, CAN_FMR_FINIT);
	CLEAR_BIT(CAN1->FA1R, 1U << filter);
	CAN1->sFilterRegister[filter].FR1 = id;
	CAN1->sFilterRegister[filter].FR2 = mask;
	CLEAR_BIT(CAN1->FM1R, 1U << filter);
	CLEAR_BIT(CAN1->FFA1R, 1U << filter);
	SET_BIT(CAN1->FA1R, 1U << filter);
	CLEAR_BIT(CAN1->FMR, CAN_FMR_FINIT);
}

bool can_drv_check_rx_overrun(CAN_TypeDef *dev)
{
	if(dev->RF0R & CAN_RF0R_FOVR0)
	{
		dev->RF0R |= CAN_RF0R_FOVR0;
		return true;
	}

	return false;
}

bool can_drv_check_bus_off(CAN_TypeDef *dev) { return dev->ESR & CAN_ESR_BOFF; }
bool can_drv_is_rx_pending(CAN_TypeDef *dev) { return ((dev->RF0R & CAN_RF0R_FMP0) > 0); }
uint8_t can_drv_get_rx_error_counter(CAN_TypeDef *dev) { return CAN_GetReceiveErrorCounter(dev); }
uint8_t can_drv_get_tx_error_counter(CAN_TypeDef *dev) { return CAN_GetLSBTransmitErrorCounter(dev); }
int can_drv_get_rx_filter_index(CAN_TypeDef *dev) { return (dev->sFIFOMailBox[0].RDTR >> 8) & 0xff; }
uint32_t can_drv_get_rx_ident(CAN_TypeDef *dev) { return dev->sFIFOMailBox[0].RIR; }
int can_drv_get_rx_dlc(CAN_TypeDef *dev) { return dev->sFIFOMailBox[0].RDTR & 0xff; }

inline static void memcpy_volatile(volatile void *dst, const volatile void *src, size_t size)
{
	for(uint32_t i = 0; i < size; i++)
	{
		*((volatile uint8_t *)dst + i) = *((const volatile uint8_t *)src + i);
	}
}

void can_drv_get_rx_data(CAN_TypeDef *dev, uint8_t *data)
{
	memcpy_volatile(data, &dev->sFIFOMailBox[0].RDLR, 8);
}

void can_drv_release_rx_message(CAN_TypeDef *dev) { dev->RF0R = CAN_RF0R_RFOM0; }

bool can_drv_tx(CAN_TypeDef *dev, uint32_t ident, uint8_t dlc, uint8_t *d)
{
	can_tx_msg++;
	uint32_t txmb;
	if((dev->TSR & CAN_TSR_TME0) == CAN_TSR_TME0)
	{
		txmb = 0U;
	}
	else if((dev->TSR & CAN_TSR_TME1) == CAN_TSR_TME1)
	{
		txmb = 1U;
	}
	else if((dev->TSR & CAN_TSR_TME2) == CAN_TSR_TME2)
	{
		txmb = 2U;
	}
	else
	{
		return false;
	}

	dev->sTxMailBox[txmb].TIR &= CAN_TI0R_TXRQ;
	dev->sTxMailBox[txmb].TIR = ident;

	dev->sTxMailBox[txmb].TDTR &= 0xFFFFFFF0U;
	dev->sTxMailBox[txmb].TDTR |= dlc;

	dev->sTxMailBox[txmb].TDLR = (((uint32_t)d[3] << 24U) |
								  ((uint32_t)d[2] << 16U) |
								  ((uint32_t)d[1] << 8U) |
								  ((uint32_t)d[0]));
	dev->sTxMailBox[txmb].TDHR = (((uint32_t)d[7] << 24U) |
								  ((uint32_t)d[6] << 16U) |
								  ((uint32_t)d[5] << 8U) |
								  ((uint32_t)d[4]));

	dev->sTxMailBox[txmb].TIR |= CAN_TI0R_TXRQ;

	return true;
}

bool can_drv_is_transmitting(CAN_TypeDef *dev)
{
	return (dev->TSR & (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2)) !=
		   (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2);
}

uint32_t can_drv_is_message_sent(CAN_TypeDef *dev)
{
	if(dev->TSR & CAN_TSR_RQCP0) return dev->TSR & CAN_TSR_RQCP0;
	if(dev->TSR & CAN_TSR_RQCP1) return dev->TSR & CAN_TSR_RQCP1;
	if(dev->TSR & CAN_TSR_RQCP2) return dev->TSR & CAN_TSR_RQCP2;
	return 0;
}

void can_drv_release_tx_message(CAN_TypeDef *dev, uint32_t mask) { dev->TSR |= mask; }

static void _can_drv_tx_abort(CAN_TypeDef *dev)
{
	dev->TSR |= CAN_TSR_ABRQ0 | CAN_TSR_ABRQ1 | CAN_TSR_ABRQ2;
	volatile uint32_t cnt = _INAK_TIMEOUT;
	while((dev->TSR & (CAN_TSR_ABRQ0 | CAN_TSR_ABRQ1 | CAN_TSR_ABRQ2)) && --cnt)
		;
}

void can_drv_leave_init_mode(CAN_TypeDef *dev)
{
	_can_drv_leave_init_mode(CAN1);
	if(can2_use) _can_drv_leave_init_mode(CAN2);
}
void can_drv_enter_init_mode(CAN_TypeDef *dev)
{
	_can_drv_enter_init_mode(CAN1);
	if(can2_use) _can_drv_enter_init_mode(CAN2);
}
void can_drv_start(CAN_TypeDef *dev)
{
	_can_drv_start(CAN1);
	if(can2_use) _can_drv_start(CAN2);
}
int32_t can_drv_check_set_bitrate(CAN_TypeDef *dev, int32_t bit_rate, bool is_set)
{
	int sts = _can_drv_check_set_bitrate(CAN1, bit_rate, is_set);
	int sts2 = 0;
	if(can2_use) sts2 = _can_drv_check_set_bitrate(CAN2, bit_rate, is_set);
	return sts ? sts : sts2;
}
void can_drv_reset_module(CAN_TypeDef *dev)
{
	_can_drv_reset_module(CAN1);
	if(can2_use) _can_drv_reset_module(CAN2);
}
void can_drv_set_rx_filter(CAN_TypeDef *dev, uint32_t filter, uint32_t id, uint32_t mask)
{
	_can_drv_set_rx_filter(0, 0, 0);
	if(can2_use) _can_drv_set_rx_filter(CAN2_FILT_OFFSET, 0, 0);
}

void can_drv_tx_abort(CAN_TypeDef *dev)
{
	_can_drv_tx_abort(CAN1);
	if(can2_use) _can_drv_tx_abort(CAN2);
}