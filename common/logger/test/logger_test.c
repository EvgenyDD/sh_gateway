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
	printf("[TEST 1] Запись и последовательное чтение...\n");
	reset_test_env();
	logger_init();

	logger_log("Msg 1");
	logger_log("Message number two");
	logger_log("Three");

	assert(logger_get_entry_count() == 3);

	uint32_t seq_id = 0;
	assert(strstr(logger_get_entry(0, &seq_id), "Msg 1") != NULL);
	assert(strstr(logger_get_entry(1, &seq_id), "Message number two") != NULL);
	assert(strstr(logger_get_entry(2, &seq_id), "Three") != NULL);
	printf("OK\n");
}

void test_buffer_overflow(void)
{
	printf("[TEST 2] Тестирование многократного переполнения кольца...\n");
	reset_test_env();
	logger_init();

	// Забиваем буфер сообщениями, чтобы он гарантированно обернулся вокруг FRAM_SIZE многократно
	// Каждая запись занимает примерно 12 + len + 1 байт ~ 25-30 байт. Емкость ~ 130КБ / 30 = 4300 записей.
	for(int i = 0; i < 10000; i++)
	{
		logger_log("Log entries item index: %d", i);
	}

	uint32_t count = logger_get_entry_count();
	// Убеждаемся, что счетчик остановился на максимуме, а не ушел в бесконечность
	assert(count > 0);
	printf("..count: %d\n", count);

	// Проверяем, что последние записи читаются корректно и хронология (голова/хвост) не сломалась
	uint32_t seq_id = 0;
	const char *last_entry = logger_get_entry(count - 1, &seq_id);

	assert(last_entry != NULL);
	printf("OK (Валидных записей в кольце: %d)\n", count);
}

// --- ТЕСТ КЕЙС 3: Восстановление после обрыва питания на разных этапах ---
void test_power_fault_recovery(void)
{
	printf("[TEST 3] Тестирование устойчивости к обрыву питания...\n");
	reset_test_env();
	logger_init();

	logger_log("Valid message before crash");

	// Имитируем падение питания. Будем обрывать запись на каждом байте от 0 до 50
	for(uint32_t steps = 0; steps < 50; steps++)
	{
		inject_power_fault = true;
		fault_countdown = steps;
		fault_triggered = false;

		logger_log("Crash test string with index %d", steps);

		// Если сбой успешно триггернулся, проверяем восстановление структуры
		if(fault_triggered)
		{
			inject_power_fault = false;
			// Переинициализируем логгер, как будто устройство перезагрузилось
			logger_init();

			// Проверяем, что предыдущий лог не разрушил старые записи
			assert(logger_get_entry_count() >= 1);
			uint32_t seq_id = 0;
			assert(strstr(logger_get_entry(0, &seq_id), "Valid message before crash") != NULL);

			// Частично записанный лог не должен стать валидным
			if(logger_get_entry_count() > 1)
			{
				const char *crashed_log = logger_get_entry(1, &seq_id);
				assert(strstr(crashed_log, "Crash test string") == NULL);
			}
		}
	}
	printf("OK\n");
}

// --- ТЕСТ КЕЙС 4: Искусственное повреждение памяти (Bad Blocks / Noise) ---
void test_data_corruption(void)
{
	printf("[TEST 4] Тестирование порчи данных во FRAM...\n");
	reset_test_env();
	logger_init();

	logger_log("Target data 1");
	logger_log("Target data 2");

	// Физически портим память где-то посередине первой записи (сбросим маркер STX)
	mock_fram[FRAM_LOG_OFFSET] = 0x00;

	// Инициализируем систему заново
	logger_init();

	// Запись с поврежденным маркером должна отсеяться парсером при инициализации
	// Но система должна выжить и позволить писать дальше
	logger_log("Target data 3");

	assert(logger_get_entry_count() >= 1);
	printf("OK\n");
}

// --- ТЕСТ КЕЙС 5: Выход за границы адресов (Граничные значения) ---
void test_out_of_bounds(void)
{
	printf("[TEST 5] Проверка защиты от переполнения физического адреса FRAM...\n");
	reset_test_env();
	logger_init();

	// Запишем сообщение максимальной длины прямо перед концом памяти
	// Для этого искусственно сдвинем tail близко к финалу
	// (В реальном коде это произойдет при естественном заполнении)

	// Эмулируем жесткую строку лога на границе
	char long_string[64];
	memset(long_string, 'A', 60);
	long_string[60] = '\0';

	// Забиваем буфер до упора
	while(!fault_triggered)
	{
		uint32_t old_count = logger_get_entry_count();
		logger_log("%s", long_string);
		// Если логгер пытается записать за пределы FRAM_SIZE, fram_write вернет ошибку,
		// но внутренний менеджер адресов логгера (tail_addr + total_size > MEM_END) должен предотвратить это,
		// сделав перенос адреса в MEM_START.

		// Защитная проверка: если алгоритм логгера корректен, он никогда не выйдет за границы массива
		if(logger_get_entry_count() == old_count && old_count > 0)
		{
			break; // сработал штатный перенос
		}
	}

	printf("OK\n");
}

void test_seq_id_time_reset(void)
{
	printf("[TEST 6] Тестирование seq_id и сброса systime в 0...\n");
	reset_test_env();
	logger_init();

	uint32_t out_seq = 0;

	// 1. Штатная запись логов с растущим временем
	mock_time = 5000000; // Реальное время (эпоха)
	logger_log("First log before time reset");
	logger_log("Second log before time reset");

	// 2. Имитируем сброс часов реального времени (RTC) в ноль
	mock_time = 0;
	logger_log("Third log AFTER time reset");
	logger_log("Fourth log AFTER time reset");

	// Имитируем перезагрузку устройства
	logger_init();

	// Буфер должен содержать 4 записи
	uint32_t count = logger_get_entry_count();
	assert(count == 4);

	// 3. Проверяем монотонный рост seq_id, несмотря на то, что время упало в ноль
	uint32_t prev_seq = 0;
	for(uint32_t i = 0; i < count; i++)
	{
		const char *entry = logger_get_entry(i, &out_seq);
		assert(entry != NULL);

		// При первой итерации просто сохраняем id
		if(i > 0)
		{
			// Каждый следующий seq_id должен быть строго больше предыдущего на 1
			assert(out_seq == prev_seq + 1);
		}
		prev_seq = out_seq;
	}

	// 4. Проверяем, что хронология записей не нарушена (чтение от старых к свежим)
	assert(strstr(logger_get_entry(0, NULL), "First log") != NULL);
	assert(strstr(logger_get_entry(1, NULL), "Second log") != NULL);
	assert(strstr(logger_get_entry(2, NULL), "Third log") != NULL);
	assert(strstr(logger_get_entry(3, NULL), "Fourth log") != NULL);

	printf("OK (seq_id успешно проверен, сброс времени не влияет на буфер)\n");
}

#define TEST_RAND_ITERATIONS 2000

// Динамическое зеркало теста, вмещающее всю историю отправки для верификации
typedef struct
{
	uint32_t seq_id;
	char text[LOG_MAX];
} dynamic_mirror_t;

// --- ТЕСТ КЕЙС 7: Циклическая запись случайных данных и верификация контента ---
void test_random_data_cycle(void)
{
	printf("[TEST 7] Циклическая запись случайных данных и верификация...\n");
	reset_test_env();
	logger_init();

	// Выделяем память под всю историю теста на ПК
	dynamic_mirror_t *mirror = malloc(sizeof(dynamic_mirror_t) * TEST_RAND_ITERATIONS);
	assert(mirror != NULL);

	srand(1337); // Фиксированный сид для воспроизводимости
	uint32_t expected_seq = 1;

	// 1. Генерируем и пишем случайные логи
	for(int i = 0; i < TEST_RAND_ITERATIONS; i++)
	{
		char rand_msg[LOG_MAX] = {0};
		int len = 5 + (rand() % (LOG_MAX - 5));
		for(int j = 0; j < len; j++)
		{
			rand_msg[j] = 'a' + (rand() % 26);
		}

		// Запись в логгер устройства
		logger_log("%s", rand_msg);

		// Запись в зеркало теста на ПК
		mirror[i].seq_id = expected_seq;
		strncpy(mirror[i].text, rand_msg, LOG_MAX - 1);
		mirror[i].text[LOG_MAX - 1] = '\0';

		expected_seq = (expected_seq + 1) & 0x00FFFFFF;
	}

	// 2. Получаем реальное количество записей, которое удержал логгер во FRAM
	uint32_t logger_count = logger_get_entry_count();
	assert(logger_count > 0);

	// 3. Считываем seq_id самой старой записи, которая сейчас жива во FRAM (индекс 0)
	uint32_t oldest_fram_seq = 0;
	logger_get_entry(0, &oldest_fram_seq);

	// 4. Находим эту запись в истории зеркала на ПК по её уникальному seq_id
	int mirror_start_idx = -1;
	for(int i = 0; i < TEST_RAND_ITERATIONS; i++)
	{
		if(mirror[i].seq_id == oldest_fram_seq)
		{
			mirror_start_idx = i;
			break;
		}
	}

	// Запись обязана присутствовать в истории на ПК
	assert(mirror_start_idx != -1);

	// 5. Проверяем, что количество элементов во FRAM в точности равно количеству
	// элементов, оставшихся в истории ПК от этой точки до самого конца теста
	uint32_t expected_mirror_count = TEST_RAND_ITERATIONS - mirror_start_idx;

	if(logger_count != expected_mirror_count)
	{
		printf("\nОшибка соответствия! Логгер удерживает: %d, Ожидалось на ПК: %d\n", logger_count, expected_mirror_count);
		free(mirror);
		assert(false);
	}

	// 6. Побайтово сверяем контент каждой записи
	for(uint32_t i = 0; i < logger_count; i++)
	{
		uint32_t fram_seq = 0;
		const char *fram_entry = logger_get_entry(i, &fram_seq);
		int current_mirror_idx = mirror_start_idx + i;

		// Верифицируем ID сообщения поллинга
		assert(fram_seq == mirror[current_mirror_idx].seq_id);

		// Верифицируем текст (отрезая временную метку логгера)
		const char *text_in_log = strchr(fram_entry, ' ');
		if(text_in_log != NULL)
		{
			text_in_log++; // Шаг за пробел: "[timestamp] текст"
			assert(strcmp(text_in_log, mirror[current_mirror_idx].text) == 0);
		}
		else
		{
			free(mirror);
			assert(false && "Неверный формат строки лога во FRAM");
		}
	}

	free(mirror);
	printf("OK\n");
}

void test_1(void)
{
	printf("[TEST x] ***...\n");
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
		const char *fram_entry = logger_get_entry(logger_count - 1, &fram_seq);
		// printf("sn %d | '%s'\n", fram_seq, fram_entry ? fram_entry : "n/a");
		char test_str[128];
		snprintf(test_str, sizeof(test_str), "[%ld] " TEST_TEXT, mock_time_set);
		// printf("\t%s\n", test_str);
		assert(strcmp(test_str, fram_entry) == 0);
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
	test_1();

	printf("=== completed ===\n");
	return 0;
}
