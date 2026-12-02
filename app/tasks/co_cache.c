#include "co_cache.h"
#include "CANopen.h"
#include "platform.h"
#include "sdo.h"

extern CO_t *CO;

#define PROD_ID_MAX 16

static uint8_t prod_id_cached[128][PROD_ID_MAX+1] = {0};

void co_cache_poll(uint32_t diff_ms)
{
	for(uint32_t nd = 0; nd < CO->HBcons->numberOfMonitoredNodes; nd++)
	{
		if(CO->HBcons->monitoredNodes[nd].HBstate != CO_HBconsumer_UNKNOWN)
		{
			if(prod_id_cached[CO->HBcons->monitoredNodes[nd].nodeId][0] == 0)
			{
				size_t rd = PROD_ID_MAX;
				CO_SDO_abortCode_t sts = read_SDO(CO->SDOclient,
												  CO->HBcons->monitoredNodes[nd].nodeId,
												  0x1F58,
												  0,
												  prod_id_cached[CO->HBcons->monitoredNodes[nd].nodeId],
												  PROD_ID_MAX,
												  &rd,
												  800);
				if(sts == 0 && rd <= PROD_ID_MAX)
				{
					prod_id_cached[CO->HBcons->monitoredNodes[nd].nodeId][rd] = '\0';
				}
				else
				{
					prod_id_cached[CO->HBcons->monitoredNodes[nd].nodeId][0] = '\0';
				}
			}
		}
	}
}

const uint8_t *co_cache_get(uint8_t can_id) { return prod_id_cached[can_id]; }