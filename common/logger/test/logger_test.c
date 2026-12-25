#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FRAM_SIZE 131072
#define FRAM_LOG_OFFSET 1024

static uint8_t mock_fram[FRAM_SIZE];
static bool inject_power_fault = false;
static uint32_t fault_countdown = 0;
static bool fault_triggered = false;

static uint64_t mock_time = 1000;
uint64_t systime_get_td(void) { return mock_time++; }

int fram_read(uint32_t addr, uint8_t *data, uint32_t size)
{
	if(addr + size > FRAM_SIZE) return -100;
	memcpy(data, &mock_fram[addr], size);
	return 0;
}

int fram_write(uint32_t addr, const uint8_t *data, uint32_t size)
{
	if(addr + size > FRAM_SIZE) return -100;

	for(uint32_t i = 0; i < size; i++)
	{
		if(inject_power_fault)
		{
			if(fault_countdown == 0)
			{
				fault_triggered = true;
				return -1;
			}
			fault_countdown--;
		}
		mock_fram[addr + i] = data[i];
	}
	return 0;
}

#include "logger.c"

void reset_test_env(void)
{
	memset(mock_fram, 0xFF, FRAM_SIZE); // dflt fram symbol
	inject_power_fault = false;
	fault_triggered = false;
	fault_countdown = 0;
	mock_time = 1000;
	logger_erase();
}

void test_basic_write_read(void)
{
	printf("[TEST 1] writing and sequential reading...\n");
	reset_test_env();
	logger_init();

	logger_log("Msg 1");
	logger_log("Message number two");
	logger_log("Three");

	assert(logger_get_entry_count() == 3);

	uint32_t seq_id = 0;
	uint64_t ts;
	assert(strstr(logger_get_entry(0, &seq_id, &ts), "Msg 1") != NULL);
	assert(strstr(logger_get_entry(1, &seq_id, &ts), "Message number two") != NULL);
	assert(strstr(logger_get_entry(2, &seq_id, &ts), "Three") != NULL);
	printf("OK\n");
}

void test_buffer_overflow(void)
{
	printf("[TEST 2] multiple overflows of a ring buffer...\n");
	reset_test_env();
	logger_init();

	// fill the buffer with messages to ensure it wraps around the FRAM_SIZE multiple times
	// ~ 12 + len + 1 bytes: roughly 25–30 bytes. Capacity is ~130 KB / 30 ~ 4300 entries
	for(int i = 0; i < 10000; i++)
	{
		logger_log("Log entries item index: %d", i);
	}

	uint32_t count = logger_get_entry_count();
	assert(count > 0);
	printf("..count: %d\n", count);

	uint32_t seq_id = 0;
	uint64_t ts;
	const char *last_entry = logger_get_entry(count - 1, &seq_id, &ts);

	assert(last_entry != NULL);
	printf("OK (Valid entries in the ring: %d)\n", count);
}

void test_power_fault_recovery(void)
{
	printf("[TEST 3] power-interruption testing...\n");
	reset_test_env();
	logger_init();

	logger_log("Valid message before crash");

	// simulate a power failure, interrupt write operation at each byte
	for(uint32_t steps = 0; steps < 50; steps++)
	{
		inject_power_fault = true;
		fault_countdown = steps;
		fault_triggered = false;

		logger_log("Crash test string with index %d", steps);

		// failure was successfully triggered: verify the recovery of the structure
		if(fault_triggered)
		{
			inject_power_fault = false;
			logger_init();

			assert(logger_get_entry_count() >= 1);
			uint32_t seq_id = 0;
			uint64_t ts;
			assert(strstr(logger_get_entry(0, &seq_id, &ts), "Valid message before crash") != NULL);

			if(logger_get_entry_count() > 1)
			{
				const char *crashed_log = logger_get_entry(1, &seq_id, &ts);
				assert(strstr(crashed_log, "Crash test string") == NULL);
			}
		}
	}
	printf("OK\n");
}

void test_data_corruption(void)
{
	printf("[TEST 4] data corruption in FRAM...\n");
	reset_test_env();
	logger_init();

	logger_log("Target data 1");
	logger_log("Target data 2");

	// corrupt the memory somewhere in the middle of the first record (clear the STX marker)
	mock_fram[FRAM_LOG_OFFSET] = 0x00;

	logger_init();

	logger_log("Target data 3");

	assert(logger_get_entry_count() >= 1);
	printf("OK\n");
}

void test_out_of_bounds(void)
{
	printf("[TEST 5] verification of FRAM physical address overflow protection...\n");
	reset_test_env();
	logger_init();

	// write a message of maximum length right before the end of the memory: shift the tail close to the end
	// real: this would happen as the buffer fills up naturally

	// emulate a log entry positioned at the boundary
	char long_string[64];
	memset(long_string, 'A', 60);
	long_string[60] = '\0';

	while(!fault_triggered)
	{
		uint32_t old_count = logger_get_entry_count();
		logger_log("%s", long_string);
		if(logger_get_entry_count() == old_count && old_count > 0) break;
	}

	printf("OK\n");
}

void test_seq_id_time_reset(void)
{
	printf("[TEST 6] seq_id and resetting systime...\n");
	reset_test_env();
	logger_init();

	uint32_t out_seq = 0;

	mock_time = 5000000;
	logger_log("First log before time reset");
	logger_log("Second log before time reset");

	mock_time = 0;
	logger_log("Third log AFTER time reset");
	logger_log("Fourth log AFTER time reset");

	logger_init(); // sys restart

	uint32_t count = logger_get_entry_count();
	assert(count == 4);

	uint32_t prev_seq = 0;
	uint64_t ts;
	for(uint32_t i = 0; i < count; i++)
	{
		const char *entry = logger_get_entry(i, &out_seq, &ts);
		assert(entry != NULL);

		if(i > 0) assert(out_seq == prev_seq + 1);
		prev_seq = out_seq;
	}

	assert(strstr(logger_get_entry(0, NULL, &ts), "First log") != NULL);
	assert(strstr(logger_get_entry(1, NULL, &ts), "Second log") != NULL);
	assert(strstr(logger_get_entry(2, NULL, &ts), "Third log") != NULL);
	assert(strstr(logger_get_entry(3, NULL, &ts), "Fourth log") != NULL);

	printf("OK (seq_id successfully verified; resetting the time does not affect the buffer)\n");
}

#define TEST_RAND_ITERATIONS 2000

typedef struct
{
	uint32_t seq_id;
	char text[LOG_MAX];
} dynamic_mirror_t;

void test_random_data_cycle(void)
{
	printf("[TEST 7] cyclic writing of random & verification...\n");
	reset_test_env();
	logger_init();

	dynamic_mirror_t *mirror = malloc(sizeof(dynamic_mirror_t) * TEST_RAND_ITERATIONS);
	assert(mirror != NULL);

	srand(1337);
	uint32_t expected_seq = 1;

	for(int i = 0; i < TEST_RAND_ITERATIONS; i++)
	{
		char rand_msg[LOG_MAX] = {0};
		int len = 5 + (rand() % (LOG_MAX - 5));
		for(int j = 0; j < len; j++)
		{
			rand_msg[j] = 'a' + (rand() % 26);
		}

		logger_log("%s", rand_msg);

		mirror[i].seq_id = expected_seq;
		strncpy(mirror[i].text, rand_msg, LOG_MAX - 1);
		mirror[i].text[LOG_MAX - 1] = '\0';

		expected_seq = (expected_seq + 1) & 0x00FFFFFF;
	}

	uint32_t logger_count = logger_get_entry_count();
	assert(logger_count > 0);

	uint32_t oldest_fram_seq = 0;
	uint64_t ts;
	logger_get_entry(0, &oldest_fram_seq, &ts);

	int mirror_start_idx = -1;
	for(int i = 0; i < TEST_RAND_ITERATIONS; i++)
	{
		if(mirror[i].seq_id == oldest_fram_seq)
		{
			mirror_start_idx = i;
			break;
		}
	}

	assert(mirror_start_idx != -1);

	uint32_t expected_mirror_count = TEST_RAND_ITERATIONS - mirror_start_idx;

	if(logger_count != expected_mirror_count)
	{
		printf("\nerr! logger: %d, expected: %d\n", logger_count, expected_mirror_count);
		free(mirror);
		assert(false);
	}

	for(uint32_t i = 0; i < logger_count; i++)
	{
		uint32_t fram_seq = 0;
		uint64_t ts;
		const char *fram_entry = logger_get_entry(i, &fram_seq, &ts);
		int current_mirror_idx = mirror_start_idx + i;

		assert(fram_entry != NULL);
		assert(fram_seq == mirror[current_mirror_idx].seq_id);
		assert(strcmp(fram_entry, mirror[current_mirror_idx].text) == 0);
	}

	free(mirror);
	printf("OK\n");
}

void test_correct_content(void)
{
	printf("[TEST 8] correct log contents...\n");
	reset_test_env();
	logger_init();

#define TEST_TEXT "ABCDE"
	uint64_t mock_time_set = 26912;
	for(uint32_t i = 0; i < 50000; i++)
	{
		mock_time_set++;
		mock_time = mock_time_set;
		logger_log(TEST_TEXT);
		uint32_t logger_count = logger_get_entry_count();
		assert(logger_count <= i + 1);
		uint32_t fram_seq = 0;
		uint64_t ts;
		const char *fram_entry = logger_get_entry(logger_count - 1, &fram_seq, &ts);
		assert(fram_entry != NULL);
		assert(strcmp(TEST_TEXT, fram_entry) == 0);
		assert(ts == mock_time_set);
	}
	printf("OK\n");
}

int main(void)
{
	test_basic_write_read();
	test_buffer_overflow();
	test_power_fault_recovery();
	test_data_corruption();
	test_out_of_bounds();
	test_seq_id_time_reset();
	test_random_data_cycle();
	test_correct_content();

	printf("=== completed ===\n");
	return 0;
}
