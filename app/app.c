#include "app.h"
#include "CANopen.h"
#include "CO_driver_app.h"
#include "CO_driver_storage.h"
#include "OD.h"
#include "adc.h"
#include "can_driver.h"
#include "comm/mqtt_app.h"
#include "comm/pdo_router.h"
#include "comm/router.h"
#include "comm/sock_cli.h"
#include "comm/sock_srv.h"
#include "config_system.h"
#include "crc.h"
#include "dev/aht21.h"
#include "dev/ds18b20.h"
#include "dev/tm1637.h"
#include "eth/netconf.h"
#include "eth/tftp_server.h"
#include "eth_con/console_udp.h"
#include "ethernetif.h"
#include "fram.h"
#include "fw_header.h"
#include "i2c_common.h"
#include "logger.h"
#include "lss_cb.h"
#include "platform.h"
#include "prof.h"
#include "ret_mem.h"
#include "spi_common.h"
#include "tasks/co_cache.h"
#include "tasks/emeter.h"
#include "tasks/load_switcher.h"
#include "tasks/mains_sense.h"
#include "tasks/pc.h"
#include "tasks/poe_switcher.h"
#include "tasks/rtc.h"

extern uint32_t test_v2, can_rx_msg;

extern uint32_t ir_min, ir_max;
bool log_test = false;

#define SYSTICK_IN_US (168000000 / 1000000)
#define SYSTICK_IN_MS (168000000 / 1000)

#define NMT_CONTROL                                                \
	(CO_NMT_STARTUP_TO_OPERATIONAL | /*CO_NMT_ERR_ON_BUSOFF_HB |*/ \
	 CO_ERR_REG_GENERIC_ERR |                                      \
	 CO_ERR_REG_COMMUNICATION)

bool g_stay_in_boot = false, g_can2_use = false;

diag_t diag = {0};

uint8_t g_cfg_ip_address[4] = {192, 168, 0, 200};
uint8_t g_cfg_ip_addr_master[4] = {0, 0, 0, 0};
uint8_t g_cfg_ip_addr_gw[4 * GW_COUNT] = {0, 0, 0, 0};
uint32_t g_cfg_mains_sns_chnl_bits = 0;
uint32_t g_cfg_poe_sw_chnl_bits = 0;
bool g_cfg_i2c_remap = false;

CO_t *CO = NULL;
uint32_t g_uid[3];

static uint8_t active_can_node_id = 1; /* Copied from CO_pending_can_node_id in the communication reset section */
uint8_t g_cfg_pending_can_node_id = 1; /* read from dip switches or nonvolatile memory, configurable by LSS slave */
uint16_t g_cfg_pending_can_baud = 500; /* read from dip switches or nonvolatile memory, configurable by LSS slave */

volatile uint64_t system_time = 0;
volatile uint32_t sys_time_u32 = 0;
static volatile int64_t rtc_offset_ms = 0;

struct
{
	uint32_t tick, td_us;
} freq = {0};
float sys_freq_1s = 0;

static sock_cli_t sock_slv_mst = {0};
static sock_cli_t sock_slv_gw[GW_COUNT] = {0};
static bool sock_cli_mst_ready = false;
static bool sock_cli_gw_ready[GW_COUNT] = {0};
static struct tcp_pcb sock_srv = {0};

static int32_t prev_systick = 0;

static CO_NMT_reset_cmd_t reset = {0};
static LSS_cb_obj_t lss_obj = {0};

config_entry_t g_device_config[] = {
	{"can_id", sizeof(g_cfg_pending_can_node_id), 0, &g_cfg_pending_can_node_id},
	{"can_baud", sizeof(g_cfg_pending_can_baud), 0, &g_cfg_pending_can_baud},
	{"hb_prod_ms", sizeof(OD_PERSIST_COMM.x1017_producerHeartbeatTime), 0, &OD_PERSIST_COMM.x1017_producerHeartbeatTime},
	{"ip", sizeof(g_cfg_ip_address), 0, &g_cfg_ip_address},
	{"ip_mst", sizeof(g_cfg_ip_addr_master), 0, &g_cfg_ip_addr_master},
	{"ip_gw", sizeof(g_cfg_ip_addr_gw), 0, &g_cfg_ip_addr_gw},
	{"mains_chnls", sizeof(g_cfg_mains_sns_chnl_bits), 0, &g_cfg_mains_sns_chnl_bits},
	{"poe_sw", sizeof(g_cfg_poe_sw_chnl_bits), 0, &g_cfg_poe_sw_chnl_bits},
	{"i2c_remap", sizeof(g_cfg_i2c_remap), 0, &g_cfg_i2c_remap},
	{"mqtt_cfg", sizeof(router.route_cfg), 0, router.route_cfg},
	{"can2", sizeof(g_can2_use), 0, &g_can2_use},
	{"ds_addr", sizeof(OD_RAM.x8102_ds18b20_cfg), 0, OD_RAM.x8102_ds18b20_cfg},
	{"ds_cnt", sizeof(OD_RAM.x8101_ds18b20_cmd.num_sensors), 0, &OD_RAM.x8101_ds18b20_cmd.num_sensors},
};
const uint32_t g_device_config_count = sizeof(g_device_config) / sizeof(g_device_config[0]);

uint64_t systime_get_td(void)
{
	__disable_irq();
	uint64_t sys = system_time;
	int64_t off = rtc_offset_ms;
	__enable_irq();
	return (uint64_t)((int64_t)sys + off);
}

void time_sync_from_ntp(uint64_t ntp_unix_ms);
void time_sync_from_ntp(uint64_t ntp_unix_ms)
{
	rtc_set_from_ntp_ms(ntp_unix_ms);
	__disable_irq();
	rtc_offset_ms = (int64_t)ntp_unix_ms - (int64_t)system_time;
	__enable_irq();
}

static void time_init_from_rtc(void)
{
	uint64_t rtc_ms = rtc_get_unix_ms();
	__disable_irq();
	rtc_offset_ms = (int64_t)rtc_ms - (int64_t)system_time;
	__enable_irq();
}

void delay_ms(volatile uint32_t delay_ms)
{
	volatile uint32_t start = 0;
	int32_t mark_prev = 0;
	prof_mark(&mark_prev);
	const uint32_t time_limit = delay_ms * SYSTICK_IN_MS;
	for(;;)
	{
		start += (uint32_t)prof_mark(&mark_prev);
		if(start >= time_limit) return;
	}
}

void delay_ms_w_can_poll(volatile uint32_t delay_ms)
{
	volatile uint32_t start = 0;
	int32_t mark_prev = 0;
	prof_mark(&mark_prev);
	const uint32_t time_limit = delay_ms * SYSTICK_IN_MS;
	for(;;)
	{
		start += (uint32_t)prof_mark(&mark_prev);
		can_rx_process(CO->CANmodule);
		can_tx_process(CO->CANmodule);
		if(start >= time_limit) return;
	}
}

static void end_loop(void)
{
	delay_ms(2000);
	platform_reset();
}

#undef BYTE_ORDER
#undef LITTLE_ENDIAN
#undef BIG_ENDIAN

#include <stdio.h>

static struct tcp_pcb *last_gtwa_pcb = NULL;

void cb_srv_sock_rx(struct tcp_pcb *tpcb, const struct pbuf *p);
void cb_srv_sock_rx(struct tcp_pcb *tpcb, const struct pbuf *p)
{
	last_gtwa_pcb = tpcb;
	/*size_t len =*/CO_GTWA_write(CO->gtwa, p->payload, p->len);
	tcp_recved(tpcb, p->len);
}

static size_t gtwa_write_response(void *object, const char *b, size_t count, uint8_t *connectionOK)
{
	if(last_gtwa_pcb)
	{
		/*int sts = */ sock_srv_send(last_gtwa_pcb, (const uint8_t *)b, count);
	}
	else
	{
		_PRINTF("GTWA: %s\n", b);
	}
	return count;
}

static void cb_co_hb_started(uint8_t node_id, uint8_t idx, void *priv) {}
static void cb_co_hb_to(uint8_t node_id, uint8_t idx, void *priv) {}
static void cb_co_hb_rst(uint8_t node_id, uint8_t idx, void *priv) {}
static void cb_co_nmt_change(uint8_t node_id, uint8_t idx, CO_NMT_internalState_t NMTstate, void *priv) {}

__attribute__((noreturn)) void main(void)
{
	RCC->AHB1ENR |= RCC_AHB1ENR_CRCEN;

	platform_get_uid(g_uid);

	prof_init();
	platform_watchdog_init();

	RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA | RCC_AHB1Periph_GPIOB | RCC_AHB1Periph_GPIOC | RCC_AHB1Periph_GPIOD | RCC_AHB1Periph_GPIOE, ENABLE);

	GPIO_InitTypeDef GPIO_InitStruct = {0};
	GPIO_InitStruct.GPIO_Pin = GPIO_Pin_4 | GPIO_Pin_5;
	GPIO_InitStruct.GPIO_Mode = GPIO_Mode_OUT;
	GPIO_InitStruct.GPIO_Speed = GPIO_Speed_50MHz;
	GPIO_InitStruct.GPIO_OType = GPIO_OType_PP;
	GPIO_Init(GPIOE, &GPIO_InitStruct);

	GPIO_InitStruct.GPIO_Pin = GPIO_Pin_0 | GPIO_Pin_1;
	GPIO_Init(GPIOB, &GPIO_InitStruct);

	GPIO_InitStruct.GPIO_Pin = GPIO_Pin_6; // PIR
	GPIO_InitStruct.GPIO_Mode = GPIO_Mode_IN;
	GPIO_InitStruct.GPIO_PuPd = GPIO_PuPd_DOWN;
	GPIO_Init(GPIOD, &GPIO_InitStruct);

	{
		CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
		DWT->CYCCNT = 0;
		DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	}

	diag.rtc_init_sts = rtc_init();

	fw_header_check_all();

	ret_mem_init();
	ret_mem_set_load_src(LOAD_SRC_APP); // let preboot know it was booted from app
	ret_mem_set_rst_cause_app(platform_handle_reset_cause());

	load_switcher_init();
	pc_init();
	adc_init();
	spi_common_init();

	if((diag.fram_init_sts = fram_init()) == 0) fram_data_read();

	diag.cfg_init_sts = config_validate();
	if(diag.cfg_init_sts == CONFIG_STS_OK) config_read_storage();

	i2c_init();
	diag.aht21_init_sts = aht21_init();

	poe_switcher_init();
	mains_sense_init();

	logger_init();

	uint32_t crc = crc32((const uint8_t *)g_uid, 12);
	ethernetif_cfg_mac()[3] = (crc >> 16) & 0xFF;
	ethernetif_cfg_mac()[4] = (crc >> 8) & 0xFF;
	ethernetif_cfg_mac()[5] = crc & 0xFF;
	LwIP_cfg_ip()[0] = g_cfg_ip_address[0];
	LwIP_cfg_ip()[1] = g_cfg_ip_address[1];
	LwIP_cfg_ip()[2] = g_cfg_ip_address[2];
	LwIP_cfg_ip()[3] = g_cfg_ip_address[3];

	LwIP_init();
	diag.console_udp_init_sts = console_udp_init();
	diag.tftpd_init_sts = tftpd_init();
	diag.sock_srv_init_sts = sock_srv_init(&sock_srv, 5000);

	if(g_cfg_ip_addr_master[0] != 0 || g_cfg_ip_addr_master[1] != 0 || g_cfg_ip_addr_master[2] != 0 || g_cfg_ip_addr_master[3] != 0)
	{
		int sts = sock_cli_init(&sock_slv_mst, g_cfg_ip_addr_master, 5000);
		if(sts == 0) sock_cli_mst_ready = true;
	}

	for(uint32_t i = 0; i < GW_COUNT; i++)
	{
		if(g_cfg_ip_addr_gw[i * 4 + 0] != 0 || g_cfg_ip_addr_gw[i * 4 + 1] != 0 || g_cfg_ip_addr_gw[i * 4 + 2] != 0 || g_cfg_ip_addr_gw[i * 4 + 3] != 0)
		{
			int sts = sock_cli_init(&sock_slv_gw[i], &g_cfg_ip_addr_gw[i * 4], 5000);
			if(sts == 0) sock_cli_gw_ready[i] = true;
		}
	}

	emeter_init(fram_data.emeter_cnt);

	can_drv_init(g_can2_use);

	CO = CO_new(NULL, (uint32_t[]){0});
	CO_driver_storage_init(OD_ENTRY_H1010_storeParameters, OD_ENTRY_H1011_restoreDefaultParameters);
	co_od_init_headers();

	for(uint32_t i = 0; i < 127; i++)
	{
		OD_PERSIST_COMM.x1016_consumerHeartbeatTime[i] = ((i + 1) << 16) | 5000;
		CO_HBconsumer_initCallbackNmtChanged(CO->HBcons, i, CO, cb_co_nmt_change);
		CO_HBconsumer_initCallbackHeartbeatStarted(CO->HBcons, i, CO, cb_co_hb_started);
		CO_HBconsumer_initCallbackTimeout(CO->HBcons, i, CO, cb_co_hb_to);
		CO_HBconsumer_initCallbackRemoteReset(CO->HBcons, i, CO, cb_co_hb_rst);
	}

	OD_PERSIST_COMM.x1018_identity.UID0 = g_uid[0];
	OD_PERSIST_COMM.x1018_identity.UID1 = g_uid[1];
	OD_PERSIST_COMM.x1018_identity.UID2 = g_uid[2];

	mqtt_app_init_client();
	load_switcher_on();
	router_init();

	tm1637_init();
	ds18b20_init(9600);

	tm1637_brightness(0);

	for(;;)
	{
		lss_obj.lss_br_set_delay_counter = 0;
		lss_obj.co = CO;
		CO->CANmodule->can_ptr = CAN1;
		reset = CO_RESET_NOT;

		while(reset != CO_RESET_APP)
		{
			CO->CANmodule->CANnormal = false;

			CO_CANsetConfigurationMode(CO->CANmodule->can_ptr);
			CO_CANmodule_disable(CO->CANmodule);
			if(CO_CANinit(CO, CO->CANmodule->can_ptr, g_cfg_pending_can_baud, g_can2_use) != CO_ERROR_NO) end_loop();

			CO_LSS_address_t lssAddress = {.identity = {.vendorID = OD_PERSIST_COMM.x1018_identity.serialNumber,
														.productCode = OD_PERSIST_COMM.x1018_identity.UID0,
														.revisionNumber = OD_PERSIST_COMM.x1018_identity.UID1,
														.serialNumber = OD_PERSIST_COMM.x1018_identity.UID2}};

			if(CO_LSSinit(CO, &lssAddress, &g_cfg_pending_can_node_id, &g_cfg_pending_can_baud) != CO_ERROR_NO) end_loop();
			lss_cb_init(&lss_obj);

			active_can_node_id = g_cfg_pending_can_node_id;
			uint32_t errInfo = 0;
			CO_ReturnError_t err = CO_CANopenInit(CO,		   /* CANopen object */
												  NULL,		   /* alternate NMT */
												  NULL,		   /* alternate em */
												  OD,		   /* Object dictionary */
												  NULL,		   /* Optional OD_statusBits */
												  NMT_CONTROL, /* CO_NMT_control_t */
												  500,		   /* firstHBTime_ms */
												  1000,		   /* SDOserverTimeoutTime_ms */
												  200,		   /* SDOclientTimeoutTime_ms */
												  false,	   /* SDOclientBlockTransfer */
												  active_can_node_id,
												  &errInfo);

			CO->em->errorStatusBits = OD_RAM.x2000_errorBits;
			if(err != CO_ERROR_NO && err != CO_ERROR_NODE_ID_UNCONFIGURED_LSS) end_loop();

			err = CO_CANopenInitPDO(CO, CO->em, OD, active_can_node_id, &errInfo);
			if(err != CO_ERROR_NO && err != CO_ERROR_NODE_ID_UNCONFIGURED_LSS) end_loop();

			CO_GTWA_initRead(CO->gtwa, gtwa_write_response, NULL);

			CO_EM_initCallbackRx(CO->em, co_emcy_rcv_cb);
			CO_CANsetNormalMode(CO->CANmodule);
			CO_driver_storage_error_report(CO->em);
			pdo_switch_en_global(true);

			reset = CO_RESET_NOT;
			prof_mark(&prev_systick);
			while(reset == CO_RESET_NOT)
			{
				// time diff
				uint32_t time_diff_systick = (uint32_t)prof_mark(&prev_systick);

				static uint32_t remain_systick_us_prev = 0, remain_systick_ms_prev = 0;
				uint32_t diff_us = (time_diff_systick + remain_systick_us_prev) / (SYSTICK_IN_US);
				remain_systick_us_prev = (time_diff_systick + remain_systick_us_prev) % SYSTICK_IN_US;

				uint32_t diff_ms = (time_diff_systick + remain_systick_ms_prev) / (SYSTICK_IN_MS);
				remain_systick_ms_prev = (time_diff_systick + remain_systick_ms_prev) % SYSTICK_IN_MS;

				platform_watchdog_reset();

				can_rx_process(CO->CANmodule);
				can_tx_process(CO->CANmodule);

				reset = CO_process(CO, true, diff_us, NULL);
				bool sync_was = CO_process_SYNC(CO, diff_us, NULL);
				CO_process_TPDO(CO, sync_was, diff_us, NULL);
				lss_cb_poll(&lss_obj, diff_us);

				static bool first_run = false;
				if(system_time != 0 && first_run == false)
				{
					first_run = true;
					time_init_from_rtc();
					logger_log("GW restart");
				}

				system_time += diff_ms;
				sys_time_u32 += diff_ms;
				LwIP_periodic_handle(diff_ms);

				freq.tick++;
				freq.td_us += diff_us;
				if(freq.td_us > 1000000)
				{
					sys_freq_1s = (float)freq.tick * 1000000.0f / (float)freq.td_us;
					memset(&freq, 0, sizeof(freq));
				}

				static uint32_t difff = 0;
				difff += diff_ms;
				if(difff > 1500) difff = 0;
				if(difff < (LwIP_is_link_up() ? 150 : 7))
				{
					GPIOE->ODR |= (1 << 4);
				}
				else
				{
					GPIOE->ODR &= (uint32_t)~(1 << 4);
				}

				if(ir_min > adc_val.ir) ir_min = adc_val.ir;
				if(ir_max < adc_val.ir) ir_max = adc_val.ir;

				{
					static uint32_t pir_on_cnt = 0;
					static bool pir_prev = 0;
					if(PIN_GET_(GPIOD, GPIO_Pin_6))
					{
						pir_on_cnt = 60000;
						if(!pir_prev) tm1637_brightness(7);
					}
					pir_prev = pir_on_cnt || PIN_GET_(GPIOD, GPIO_Pin_6);

					if(pir_on_cnt)
					{
						static RTC_TimeTypeDef t;
						if(diff_ms) mcu_rtc_get_time(&t);
						tm1637_printf((sys_time_u32 % 1000) > 500, "%02d%02d", t.RTC_Hours, t.RTC_Minutes);
						pir_on_cnt = pir_on_cnt > diff_ms ? pir_on_cnt - diff_ms : 0;
						if(pir_on_cnt == 0) tm1637_brightness(0);
					}
				}

				adc_track(diff_ms);
				pc_poll(diff_ms);
				ds18b20_poll(diff_ms);
				if(emeter_poll(diff_ms))
				{
					can_msg_t m1 = {0}, m2 = {0};
					m1.id.std = m2.id.std = active_can_node_id;
					float f32[2] = {emeter_get_power_kw() * 1000.0f, emeter_get_energy_kwh()};
					uint32_t cnt = emeter_get_cnt();
					m1.DLC = 8;
					m2.DLC = 4;
					memcpy(&m1.data[0], &f32[0], 4);
					memcpy(&m1.data[4], &f32[1], 4);
					memcpy(&m2.data[0], &cnt, 4);

					router_add_pdo(&m1, 0);
					router_add_pdo(&m2, 1);
				}
				mains_sense_poll(diff_ms);
				co_cache_poll(diff_ms);
				router_poll(diff_ms);
				mqtt_app_poll(diff_ms);

				if(log_test)
				{
					static uint32_t ltd = 0;
					ltd += diff_ms;
					if(ltd >= 100)
					{
						ltd = 0;

						const char charset[] = "abcdefghijklmnopqrstuvwxyz"
											   "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
											   "0123456789";
						int length = 8 + rand() % (32 - 8 + 1);
						size_t charset_size = sizeof(charset) - 1;
						char buffer[33];

						for(int i = 0; i < length; i++)
						{
							int key = rand() % charset_size;
							buffer[i] = charset[key];
						}
						buffer[length] = '\0';
						static uint32_t msgc = 0;
						logger_log("MSG %ld: %s", msgc++, buffer);
					}
				}

				static bool prev_mains_sw_0 = false;
				if(prev_mains_sw_0 != mains_sense_is_on(0))
				{
					if(mains_sense_is_on(0)) // rising
					{
						_PRINTF("POE switching ON #0\n");
						poe_switcher_on(0);
					}
					else
					{
						_PRINTF("POE switching OFF #0\n");
						poe_switcher_off(0);
					}
					_PRINTF("CH 0 SNS: %d -> %d\n", prev_mains_sw_0, mains_sense_is_on(0));
				}
				prev_mains_sw_0 = mains_sense_is_on(0);

				if(sock_cli_mst_ready) sock_cli_poll(&sock_slv_mst, diff_ms);
				for(uint32_t i = 0; i < GW_COUNT; i++)
				{
					if(sock_cli_gw_ready[i]) sock_cli_poll(&sock_slv_gw[i], diff_ms);
				}

				int sts = load_switcher_poll(diff_ms);
				if(sts)
				{
					_PRINTF("FAULT! Load Switcher! %d\n", sts);
				}

				pdo_switch_poll();
				poe_switcher_poll(diff_ms);
				static bool prev_poe_sw_0 = false;
				if(prev_poe_sw_0 != poe_switcher_is_on(0))
				{
					_PRINTF("!POE 0: %d -> %d\n", prev_poe_sw_0, poe_switcher_is_on(0));
				}
				prev_poe_sw_0 = poe_switcher_is_on(0);

				if(aht21.exist) aht21_poll(diff_ms);

				OD_RAM.x6000_power.energy = emeter_get_energy_kwh();
				OD_RAM.x6000_power.power = emeter_get_power_kw();
				OD_RAM.x6000_power.cnt = emeter_get_cnt();

				OD_RAM.x6201_th_sensors.temp_cpu = adc_val.t_mcu;
				OD_RAM.x6201_th_sensors.temp_aht = aht21.temp;
				OD_RAM.x6201_th_sensors.hum_aht = aht21.hum;

				OD_RAM.x6200_sys_pwr_sensors.U_in = adc_val.vin;
				OD_RAM.x6200_sys_pwr_sensors.U_out = adc_val.vout;
				OD_RAM.x6200_sys_pwr_sensors.I_load = adc_val.i_sns;
				OD_RAM.x6200_sys_pwr_sensors.ir = adc_val.ir;
			}
			pdo_switch_en_global(false);

			diag.can.cnt_rst_comm++;
		}
		diag.can.cnt_rst_app++;

		// PLATFORM_RESET:
		// 	CO_CANsetConfigurationMode(CO->CANmodule->can_ptr);
		// 	CO_delete(CO);

		// 	platform_reset();
	}
}

u32_t sys_now(void);
u32_t sys_now(void) { return sys_time_u32; }

uint32_t lwip_assert_counter = 0;

void lwip_assert(const char *s)
{
	lwip_assert_counter++;
	_PRINTF("LWIP ASSRT %s\n", s);
}

void can_drv_rxed(can_msg_t *msg)
{
	can_rx_msg++;
#define IN_RANGE(v, lo, hi) ((v) >= (lo) && v <= (hi))
	if(msg->IDE == 0 && msg->RTR == 0 && msg->DLC)
	{
		if(IN_RANGE(msg->id.std, 0x180, 0x1FF)) router_add_pdo(msg, 0);
		if(IN_RANGE(msg->id.std, 0x280, 0x2FF)) router_add_pdo(msg, 1);
		if(IN_RANGE(msg->id.std, 0x380, 0x3FF)) router_add_pdo(msg, 2);
		if(IN_RANGE(msg->id.std, 0x480, 0x4FF)) router_add_pdo(msg, 3);
	}
}
