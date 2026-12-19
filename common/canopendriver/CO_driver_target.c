#include "301/CO_driver.h"
#include "can_driver.h"

void CO_CANsetConfigurationMode(void *can_ptr)
{
	can_drv_enter_init_mode((CAN_TypeDef *)can_ptr);
}

void CO_CANsetNormalMode(CO_CANmodule_t *can_module)
{
	can_drv_leave_init_mode((CAN_TypeDef *)can_module->can_ptr);
	can_module->CANnormal = true;
}

CO_ReturnError_t CO_CANmodule_init(
	CO_CANmodule_t *can_module,
	void *can_ptr,
	CO_CANrx_t rxArray[],
	uint16_t rxSize,
	CO_CANtx_t txArray[],
	uint16_t txSize,
	uint16_t can_bitrate,
	bool use_can2)
{
	if(can_module == NULL || rxArray == NULL || txArray == NULL) return CO_ERROR_ILLEGAL_ARGUMENT;

	can_module->use_can2 = use_can2;
	can_module->can_ptr = can_ptr;
	can_module->rxArray = rxArray;
	can_module->rxSize = rxSize;
	can_module->txArray = txArray;
	can_module->txSize = txSize;
	can_module->CANerrorStatus = 0;
	can_module->CANnormal = false;
	// can_module->useCANrxFilters = (rxSize <= CAN_FILT_NUM) ? true : false;
	can_module->useCANrxFilters = false;
	can_module->bufferInhibitFlag = false;
	can_module->firstCANtxMessage = true;
	can_module->CANtxCount = 0U;
	can_module->errOld = 0U;

	for(uint16_t i = 0U; i < rxSize; i++)
	{
		rxArray[i].ident = 0U;
		rxArray[i].mask = 0xFFFFU;
		rxArray[i].object = NULL;
		rxArray[i].CANrx_callback = NULL;
	}
	for(uint16_t i = 0U; i < txSize; i++)
	{
		txArray[i].bufferFull = false;
	}

	can_drv_start((CAN_TypeDef *)can_ptr);

	can_drv_enter_init_mode((CAN_TypeDef *)can_ptr);

	/* Configure CAN timing */
	if(can_bitrate < 10 || can_bitrate > 1000) return CO_ERROR_ILLEGAL_ARGUMENT;
	if(can_drv_check_set_bitrate((CAN_TypeDef *)can_ptr, can_bitrate * 1000, true) != can_bitrate * 1000) return CO_ERROR_ILLEGAL_BAUDRATE;

	/* Configure CAN module hardware filters */
	if(can_module->useCANrxFilters == false)
	{
		can_drv_set_rx_filter((CAN_TypeDef *)can_ptr, 0, 0, 0); // set filter0 as allpass
	}

	return CO_ERROR_NO;
}

void CO_CANmodule_disable(CO_CANmodule_t *can_module)
{
	if(can_module != NULL)
	{
		can_drv_reset_module((CAN_TypeDef *)can_module->can_ptr);
	}
}

CO_ReturnError_t CO_CANrxBufferInit(
	CO_CANmodule_t *can_module,
	uint16_t index,
	uint16_t ident,
	uint16_t mask,
	bool_t rtr,
	void *object,
	void (*CANrx_callback)(void *object, void *message))
{
	CO_ReturnError_t ret = CO_ERROR_NO;
	CAN_TypeDef *dev = (CAN_TypeDef *)can_module->can_ptr;

	if((can_module != NULL) && (object != NULL) && (CANrx_callback != NULL) && (index < can_module->rxSize))
	{
		/* buffer, which will be configured */
		CO_CANrx_t *buffer = &can_module->rxArray[index];

		/* Configure object variables */
		buffer->object = object;
		buffer->CANrx_callback = CANrx_callback;

		buffer->ident = ((uint32_t)(ident & 0x07FFU)) << 21;
		if(rtr)
		{
			buffer->ident |= CAN_RI0R_RTR;
		}
		// IDE (0x4) & RTR (0x2) have to match
		buffer->mask = (((uint32_t)(mask & 0x07FFU)) << 21) |
					   CAN_RI0R_RTR |
					   CAN_RI0R_IDE;

		/* Set CAN hardware module filter and mask. */
		if(can_module->useCANrxFilters)
		{
			can_drv_set_rx_filter(dev, index, buffer->ident, buffer->mask);
		}
	}
	else
	{
		ret = CO_ERROR_ILLEGAL_ARGUMENT;
	}

	return ret;
}

CO_CANtx_t *CO_CANtxBufferInit(
	CO_CANmodule_t *can_module,
	uint16_t index,
	uint16_t ident,
	bool_t rtr,
	uint8_t noOfBytes,
	bool_t syncFlag)
{
	CO_CANtx_t *buffer = NULL;

	if((can_module != NULL) && (index < can_module->txSize))
	{
		/* get specific buffer */
		buffer = &can_module->txArray[index];

		buffer->ident = (((uint32_t)(ident & 0x07FFU)) << 21) |
						(rtr ? CAN_TI0R_RTR : 0);
		buffer->DLC = noOfBytes & 0xFU;
		buffer->bufferFull = false;
		buffer->syncFlag = syncFlag;
	}

	return buffer;
}

int co_drv_send_ex(void *dev, uint32_t ident, uint8_t *data, uint32_t dlc)
{
	volatile uint32_t prev_primask;
	CO_LOCK_CAN_SEND(can_module);
	int sts = can_drv_tx(dev, ident << 21, dlc, data);
	CO_UNLOCK_CAN_SEND(can_module);

	return sts;
}

CO_ReturnError_t CO_CANsend(CO_CANmodule_t *can_module, CO_CANtx_t *buffer)
{
	CO_ReturnError_t err = CO_ERROR_NO;

	if(buffer->bufferFull)
	{
		if(!can_module->firstCANtxMessage)
		{
			can_module->CANerrorStatus |= CO_CAN_ERRTX_OVERFLOW;
		}
		err = CO_ERROR_TX_OVERFLOW;
	}

	volatile uint32_t prev_primask;
	CO_LOCK_CAN_SEND(can_module);

	bool can1_free = (CAN1->TSR & (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2)) != 0;
	bool can2_free = !can_module->use_can2 || ((CAN2->TSR & (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2)) != 0);

	if(can_module->CANtxCount == 0 && can1_free && can2_free)
	{
		can_drv_tx(CAN1, buffer->ident, buffer->DLC, buffer->data);
		if(can_module->use_can2)
		{
			can_drv_tx(CAN2, buffer->ident, buffer->DLC, buffer->data);
		}
		can_module->bufferInhibitFlag = buffer->syncFlag;
	}
	else
	{
		buffer->bufferFull = true;
		can_module->CANtxCount++;
	}
	CO_UNLOCK_CAN_SEND(can_module);

	return err;
}

void CO_CANclearPendingSyncPDOs(CO_CANmodule_t *can_module)
{
	uint32_t tpdoDeleted = 0U;
	CAN_TypeDef *dev = (CAN_TypeDef *)can_module->can_ptr;

	volatile uint32_t prev_primask;
	CO_LOCK_CAN_SEND(can_module);
	/* Abort message from CAN module, if there is synchronous TPDO. Take special care with this functionality. */
	if(can_drv_is_transmitting(dev) && can_module->bufferInhibitFlag)
	{
		/* clear TXREQ */
		can_drv_tx_abort(dev);
		can_module->bufferInhibitFlag = false; /* clear TXREQ */
		tpdoDeleted = 1U;
	}

	if(can_module->CANtxCount != 0U) // delete also pending synchronous TPDOs in TX buffers
	{
		CO_CANtx_t *buffer = &can_module->txArray[0];
		for(uint16_t i = can_module->txSize; i > 0U; i--)
		{
			if(buffer->bufferFull)
			{
				if(buffer->syncFlag)
				{
					buffer->bufferFull = false;
					can_module->CANtxCount--;
					tpdoDeleted = 2U;
				}
			}
			buffer++;
		}
	}
	CO_UNLOCK_CAN_SEND(can_module);

	if(tpdoDeleted != 0U)
	{
		can_module->CANerrorStatus |= CO_CAN_ERRTX_PDO_LATE;
	}
}

static void handle_errors(CO_CANmodule_t *can_module, CAN_TypeDef *dev)
{
	uint8_t p = dev == CAN1 ? 0 : 1;

	can_module->diag[p].is_bus_off = can_drv_check_bus_off(dev) ? 1 : 0;
	can_module->diag[p].rx_err_cnt = can_drv_get_rx_error_counter(dev);
	can_module->diag[p].tx_err_cnt = can_drv_get_tx_error_counter(dev);

	if(can_module->diag[p].is_bus_off) can_module->diag[p].bus_off_err_cnt++;

	uint32_t err = ((uint32_t)can_module->diag[p].tx_err_cnt << 16) |
				   ((uint32_t)can_module->diag[p].rx_err_cnt << 8) |
				   (uint32_t)can_module->diag[p].is_bus_off;

	if(dev == CAN1)
	{
		if(can_module->errOld != err)
		{
			uint16_t status = can_module->CANerrorStatus;
			can_module->errOld = err;

			if(can_module->diag[p].tx_err_cnt == 0xFF)
			{
				status |= CO_CAN_ERRTX_BUS_OFF;
			}
			else
			{
				/* recalculate CANerrorStatus, first clear some flags */
				status &= 0xFFFF ^ (CO_CAN_ERRTX_BUS_OFF |
									CO_CAN_ERRRX_WARNING | CO_CAN_ERRRX_PASSIVE |
									CO_CAN_ERRTX_WARNING | CO_CAN_ERRTX_PASSIVE);
				if(can_module->diag[p].rx_err_cnt >= 128)
				{
					status |= CO_CAN_ERRRX_WARNING | CO_CAN_ERRRX_PASSIVE;
				}
				else if(can_module->diag[p].rx_err_cnt >= 96)
				{
					status |= CO_CAN_ERRRX_WARNING;
				}

				if(can_module->diag[p].tx_err_cnt >= 128)
				{
					status |= CO_CAN_ERRTX_WARNING | CO_CAN_ERRTX_PASSIVE;
				}
				else if(can_module->diag[p].tx_err_cnt >= 96)
				{
					status |= CO_CAN_ERRTX_WARNING;
				}

				/* if not tx passive clear also overflow */
				if((status & CO_CAN_ERRTX_PASSIVE) == 0) status &= 0xFFFF ^ CO_CAN_ERRTX_OVERFLOW;
			}

			if(can_module->diag[p].is_bus_off) status |= CO_CAN_ERRRX_OVERFLOW;

			can_module->CANerrorStatus = status;
		}
	}
}

void CO_CANmodule_process(CO_CANmodule_t *can_module)
{
	handle_errors(can_module, CAN1);
	handle_errors(can_module, CAN2);
}

inline static void memcpy_volatile(volatile void *dst, const volatile void *src, size_t size)
{
	for(uint32_t i = 0; i < size; i++)
	{
		*((volatile uint8_t *)dst + i) = *((const volatile uint8_t *)src + i);
	}
}

static void rx_process(CO_CANmodule_t *can_module, CAN_TypeDef *dev)
{
	uint8_t p = dev == CAN1 ? 0 : 1;
	if(can_drv_is_rx_pending(dev)) // receive interrupt
	{
		bool_t msgMatched = false;

		if(can_drv_check_rx_overrun(dev))
		{
			can_module->diag[p].rx_overrun_cnt++;
			return;
		}

		int index = can_drv_get_rx_filter_index(dev); /* get index of the received message here. Or something similar */

		can_msg_t rcv_msg2 = {.DLC = can_drv_get_rx_dlc(dev), .ts = 0};
		uint32_t rir = can_drv_get_rx_ident(dev);
		rcv_msg2.RTR = (rir & (1 << 1)) ? 1 : 0;
		rcv_msg2.IDE = (rir & (1 << 2)) ? 1 : 0;
		rcv_msg2.IDE ? (rcv_msg2.id.ext = (rir >> 3)) : (rcv_msg2.id.std = (rir >> 21));

		CO_CANrx_t rcv_msg = {
			.ident = can_drv_get_rx_ident(dev),
			.DLC = can_drv_get_rx_dlc(dev)};
		uint32_t rdlr = dev->sFIFOMailBox[0].RDLR;
		uint32_t rdhr = dev->sFIFOMailBox[0].RDHR;
		memcpy_volatile(rcv_msg.data, &rdlr, 4);
		memcpy_volatile(&rcv_msg.data[4], &rdhr, 4);
		memcpy_volatile(rcv_msg2.data, &rdlr, 4);
		memcpy_volatile(&rcv_msg2.data[4], &rdhr, 4);
		// can_drv_get_rx_data(dev, rcv_msg.data);
		// can_drv_get_rx_data(dev, rcv_msg2.data);
		can_drv_release_rx_message(dev);

		can_drv_rxed(&rcv_msg2);

		if(can_module->useCANrxFilters)
		{
			// CAN module filters are used. Message with known 11-bit identifier has been received
			if(index < can_module->rxSize)
			{
				if(((rcv_msg.ident ^ can_module->rxArray[index].ident) & can_module->rxArray[index].mask) == 0U)
				{
					msgMatched = true;
				}
			}
		}
		else
		{
			// CAN module filters are not used, message with any standard 11-bit identifier
			// has been received. Search rxArray form can_module for the same CAN-ID
			for(index = can_module->rxSize - 1; index >= 0; index--)
			{
				if(((rcv_msg.ident ^ can_module->rxArray[index].ident) & can_module->rxArray[index].mask) == 0U)
				{
					msgMatched = true;
					break;
				}
			}
		}

		if(msgMatched && (can_module->rxArray[index].CANrx_callback != NULL))
		{
			can_module->rxArray[index].CANrx_callback(can_module->rxArray[index].object, (void *)&rcv_msg);
		}
	}
}

void can_rx_process(CO_CANmodule_t *can_module)
{
	rx_process(can_module, CAN1);
	if(can_module->use_can2) rx_process(can_module, CAN2);
}

void can_tx_process(CO_CANmodule_t *can_module)
{
	uint32_t mask1 = can_drv_is_message_sent(CAN1);
	if(mask1) can_drv_release_tx_message(CAN1, mask1);

	uint32_t mask2 = can_module->use_can2 ? can_drv_is_message_sent(CAN2) : 0;
	if(mask2) can_drv_release_tx_message(CAN2, mask2);

	if(mask1 || mask2)
	{
		can_module->firstCANtxMessage = false;
		can_module->bufferInhibitFlag = false;
	}

	if(can_module->CANtxCount > 0U)
	{
		bool can1_ready = ((CAN1->TSR & (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2)) != 0) || (can_module->diag[0].tx_err_cnt == 0xFF);
		bool can2_ready = !can_module->use_can2 || ((CAN2->TSR & (CAN_TSR_TME0 | CAN_TSR_TME1 | CAN_TSR_TME2)) != 0) || (can_module->diag[1].tx_err_cnt == 0xFF);

		if(can1_ready && can2_ready)
		{
			volatile uint32_t prev_primask;
			CO_LOCK_CAN_SEND(can_module);
			CO_CANtx_t *buffer = &can_module->txArray[0];
			uint16_t i;
			for(i = can_module->txSize; i > 0U; i--)
			{
				if(buffer->bufferFull)
				{
					buffer->bufferFull = false;
					can_module->CANtxCount--;
					can_module->bufferInhibitFlag = buffer->syncFlag;

					can_drv_tx(CAN1, buffer->ident, buffer->DLC, buffer->data);
					if(can_module->use_can2) can_drv_tx(CAN2, buffer->ident, buffer->DLC, buffer->data);
					break;
				}
				buffer++;
			}
			if(i == 0) can_module->CANtxCount = 0;
			CO_UNLOCK_CAN_SEND(can_module);
		}
	}
}