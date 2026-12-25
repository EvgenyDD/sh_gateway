#include "logger.h"
#include "fram.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern uint64_t systime_get_td(void);

#define LOG_MAX 64

#define MEM_START FRAM_LOG_OFFSET
#define MEM_END FRAM_SIZE
#define MEM_CAPACITY (MEM_END - MEM_START)

#define MARKER_STX 0x02
#define MARKER_ETX 0x03
#define STATUS_INVALID 0x01
#define STATUS_VALID 0x04

static const char b64_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

#pragma pack(push, 1)
typedef struct
{
	uint8_t start_marker;
	uint8_t status;
	uint16_t text_len;
	char seq_id[4];
	char timestamp[8];
} log_header_t;
#pragma pack(pop)

static struct
{
	uint32_t head_addr;
	uint32_t tail_addr;
	uint32_t count;
	uint32_t next_seq_id;
} log_ring = {0};

// --- Base64 ---
static void seq_to_base64_real(uint32_t seq, char *out_b64)
{
	uint8_t b0 = (seq >> 16) & 0xFF;
	uint8_t b1 = (seq >> 8) & 0xFF;
	uint8_t b2 = seq & 0xFF;

	out_b64[0] = b64_chars[b0 >> 2];
	out_b64[1] = b64_chars[((b0 & 0x03) << 4) | (b1 >> 4)];
	out_b64[2] = b64_chars[((b1 & 0x0F) << 2) | (b2 >> 6)];
	out_b64[3] = b64_chars[b2 & 0x3F];
}

static uint32_t base64_to_seq_real(const char *in_b64)
{
	uint8_t v[4];
	for(int i = 0; i < 4; i++)
	{
		const char *p = strchr(b64_chars, in_b64[i]);
		v[i] = p ? (uint8_t)(p - b64_chars) : 0;
	}
	uint32_t seq = 0;
	seq |= ((uint32_t)v[0] << 18);
	seq |= ((uint32_t)v[1] << 12);
	seq |= ((uint32_t)v[2] << 6);
	seq |= v[3];
	return seq;
}

static void ts_to_base64(uint64_t ts, char *out_b64)
{
	uint8_t bytes[6];
	for(int i = 5; i >= 0; i--)
	{
		bytes[i] = ts & 0xFF;
		ts >>= 8;
	}
	out_b64[0] = b64_chars[(bytes[0] >> 2) & 0x3F];
	out_b64[1] = b64_chars[((bytes[0] & 0x03) << 4) | ((bytes[1] >> 4) & 0x0F)];
	out_b64[2] = b64_chars[((bytes[1] & 0x0F) << 2) | ((bytes[2] >> 6) & 0x03)];
	out_b64[3] = b64_chars[bytes[2] & 0x3F];
	out_b64[4] = b64_chars[(bytes[3] >> 2) & 0x3F];
	out_b64[5] = b64_chars[((bytes[3] & 0x03) << 4) | ((bytes[4] >> 4) & 0x0F)];
	out_b64[6] = b64_chars[((bytes[4] & 0x0F) << 2) | ((bytes[5] >> 6) & 0x03)];
	out_b64[7] = b64_chars[bytes[5] & 0x3F];
}

static uint64_t base64_to_ts(const char *in_b64)
{
	uint8_t vals[8];
	for(int i = 0; i < 8; i++)
	{
		const char *p = strchr(b64_chars, in_b64[i]);
		vals[i] = p ? (uint8_t)(p - b64_chars) : 0;
	}
	uint8_t bytes[6];
	bytes[0] = (vals[0] << 2) | (vals[1] >> 4);
	bytes[1] = (vals[1] << 4) | (vals[2] >> 2);
	bytes[2] = (vals[2] << 6) | vals[3];
	bytes[3] = (vals[4] << 2) | (vals[5] >> 4);
	bytes[4] = (vals[5] << 4) | (vals[6] >> 2);
	bytes[5] = (vals[6] << 6) | vals[7];

	uint64_t ts = 0;
	for(int i = 0; i < 6; i++)
	{
		ts = (ts << 8) | bytes[i];
	}
	return ts;
}

static int32_t seq_diff(uint32_t a, uint32_t b)
{
	int32_t diff = (int32_t)((a - b) & 0x00FFFFFF);
	if(diff & 0x00800000)
	{
		diff -= 0x01000000;
	}
	return diff;
}

// returns the address of the next record following current_addr, accounting for wrap-around to MEM_START
static uint32_t get_next_entry_addr(uint32_t current_addr)
{
	log_header_t header;
	fram_read(current_addr, (uint8_t *)&header, sizeof(log_header_t));

	uint32_t len = (header.text_len > LOG_MAX) ? LOG_MAX : header.text_len;
	uint32_t next_addr = current_addr + sizeof(log_header_t) + len + 1;

	// not even a single minimal record can fit before the end of the memory, the next one begins at MEM_START.
	if(next_addr + sizeof(log_header_t) + 1 > MEM_END)
	{
		return MEM_START;
	}

	// if the next byte does not contain a record start marker, it means there is an empty tail extending to MEM_END.
	uint8_t next_marker = 0;
	fram_read(next_addr, &next_marker, 1);
	if(next_marker != MARKER_STX)
	{
		return MEM_START;
	}

	return next_addr;
}

static void pop_head(void)
{
	if(log_ring.count == 0) return;

	uint32_t old_head = log_ring.head_addr;
	uint32_t next_head = get_next_entry_addr(old_head);

	// invalidate the marker for the deleted record so that it doesn't reappear upon logger_init
	uint8_t zero = 0x00;
	fram_write(old_head, &zero, 1);

	log_ring.head_addr = next_head;
	log_ring.count--;

	if(log_ring.count == 0)
	{
		log_ring.head_addr = MEM_START;
		log_ring.tail_addr = MEM_START;
	}
}

int logger_init(void)
{
	log_ring.head_addr = MEM_START;
	log_ring.tail_addr = MEM_START;
	log_ring.count = 0;
	log_ring.next_seq_id = 1;

	uint32_t current = MEM_START;
	bool has_entries = false;
	uint32_t min_seq_id = 0;
	uint32_t max_seq_id = 0;
	uint32_t found_valid_entries = 0;

	uint32_t min_seq_addr = MEM_START;
	uint32_t max_seq_addr = MEM_START;
	uint32_t max_seq_entry_size = 0;

	while(current + sizeof(log_header_t) + 1 <= MEM_END)
	{
		log_header_t header;
		fram_read(current, (uint8_t *)&header, sizeof(log_header_t));

		if(header.start_marker == MARKER_STX && header.text_len <= LOG_MAX)
		{
			uint32_t total_entry_size = sizeof(log_header_t) + header.text_len + 1;

			if(current + total_entry_size <= MEM_END)
			{
				uint8_t etx = 0;
				fram_read(current + total_entry_size - 1, &etx, 1);

				if(header.status == STATUS_VALID && etx == MARKER_ETX)
				{
					uint32_t current_seq = base64_to_seq_real(header.seq_id);

					if(!has_entries)
					{
						has_entries = true;
						min_seq_id = current_seq;
						max_seq_id = current_seq;
						min_seq_addr = current;
						max_seq_addr = current;
						max_seq_entry_size = total_entry_size;
					}
					else
					{
						if(seq_diff(current_seq, min_seq_id) < 0)
						{
							min_seq_id = current_seq;
							min_seq_addr = current;
						}
						if(seq_diff(current_seq, max_seq_id) >= 0)
						{
							max_seq_id = current_seq;
							max_seq_addr = current;
							max_seq_entry_size = total_entry_size;
						}
					}

					found_valid_entries++;
					current += total_entry_size;
					continue;
				}
			}
		}
		current++;
	}

	log_ring.count = found_valid_entries;

	if(has_entries)
	{
		log_ring.head_addr = min_seq_addr;
		log_ring.tail_addr = max_seq_addr + max_seq_entry_size;
		log_ring.next_seq_id = (max_seq_id + 1) & 0x00FFFFFF;

		if(log_ring.tail_addr + sizeof(log_header_t) + 1 > MEM_END)
		{
			log_ring.tail_addr = MEM_START;
		}
	}

	return 0;
}

void logger_log(const char *format, ...)
{
	char text_buf[LOG_MAX];
	va_list va;
	va_start(va, format);
	int text_len = vsnprintf(text_buf, sizeof(text_buf), format, va);
	va_end(va);

	if(text_len < 0) return;
	if(text_len >= LOG_MAX) text_len = LOG_MAX - 1;

	uint32_t total_size = sizeof(log_header_t) + (uint32_t)text_len + 1;
	if(total_size > MEM_CAPACITY) return;

	if(log_ring.tail_addr + total_size > MEM_END) // if the record does not fit before MEM_END, move tail_addr to MEM_START.
	{
		// delete all old entries that were located in the tail section, from tail_addr to MEM_END
		while(log_ring.count > 0 && log_ring.head_addr >= log_ring.tail_addr)
		{
			pop_head();
		}

		// zero out the remaining memory at the end so that get_next_entry_addr and logger_init don't find an STX there.
		uint32_t rem = MEM_END - log_ring.tail_addr;
		uint8_t zero = 0x00;
		for(uint32_t i = 0; i < rem; i++)
		{
			fram_write(log_ring.tail_addr + i, &zero, 1);
		}

		log_ring.tail_addr = MEM_START;
	}

	// remove old entries if a new entry in the range [tail_addr, tail_addr + total_size) overlaps with head_addr
	while(log_ring.count > 0)
	{
		if(log_ring.head_addr >= log_ring.tail_addr &&
		   log_ring.head_addr < log_ring.tail_addr + total_size)
		{
			pop_head();
		}
		else
		{
			break;
		}
	}

	log_header_t header;
	header.start_marker = MARKER_STX;
	header.status = STATUS_INVALID;
	header.text_len = (uint16_t)text_len;
	seq_to_base64_real(log_ring.next_seq_id, header.seq_id);

	uint64_t ts = systime_get_td() & 0xFFFFFFFFFFFFULL;
	ts_to_base64(ts, header.timestamp);

	uint32_t write_addr = log_ring.tail_addr;
	fram_write(write_addr, (uint8_t *)&header, sizeof(log_header_t));
	fram_write(write_addr + sizeof(log_header_t), (uint8_t *)text_buf, (uint32_t)text_len);

	uint8_t etx = MARKER_ETX;
	fram_write(write_addr + sizeof(log_header_t) + (uint32_t)text_len, &etx, 1);

	uint8_t status_valid = STATUS_VALID;
	fram_write(write_addr + offsetof(log_header_t, status), &status_valid, 1);

	log_ring.tail_addr = write_addr + total_size;
	if(log_ring.tail_addr + sizeof(log_header_t) + 1 > MEM_END)
	{
		log_ring.tail_addr = MEM_START;
	}

	log_ring.count++;
	log_ring.next_seq_id = (log_ring.next_seq_id + 1) & 0x00FFFFFF;
}

uint32_t logger_get_entry_count(void) { return log_ring.count; }

int logger_erase(void)
{
#define ERASE_CHUNK_SIZE 256
	uint8_t zero_buf[ERASE_CHUNK_SIZE] = {0};
	uint32_t addr = MEM_START;
	uint32_t remaining = MEM_END - MEM_START;

	while(remaining > 0)
	{
		uint32_t chunk = (remaining > ERASE_CHUNK_SIZE) ? ERASE_CHUNK_SIZE : remaining;
		int res = fram_write(addr, zero_buf, chunk);
		if(res != 0)
		{
			return res;
		}
		addr += chunk;
		remaining -= chunk;
	}

	log_ring.head_addr = MEM_START;
	log_ring.tail_addr = MEM_START;
	log_ring.count = 0;
	log_ring.next_seq_id = 1;
	return 0;
}

static char out_buffer[32 + LOG_MAX + 1];

const char *logger_get_entry(uint32_t n, uint32_t *seq_id, uint64_t *ts)
{
	if(n >= log_ring.count) return NULL;

	uint32_t current_addr = log_ring.head_addr;
	for(uint32_t i = 0; i < n; i++)
	{
		current_addr = get_next_entry_addr(current_addr);
	}

	log_header_t target_header;
	fram_read(current_addr, (uint8_t *)&target_header, sizeof(log_header_t));

	char text_payload[LOG_MAX + 1] = {0};
	uint32_t target_len = (target_header.text_len > LOG_MAX) ? LOG_MAX : target_header.text_len;
	fram_read(current_addr + sizeof(log_header_t), (uint8_t *)text_payload, target_len);

	if(seq_id != NULL) *seq_id = base64_to_seq_real(target_header.seq_id);
	uint64_t timestamp = base64_to_ts(target_header.timestamp);
	snprintf(out_buffer, sizeof(out_buffer), "%s", text_payload);
	if(ts != NULL) *ts = timestamp;
	return out_buffer;
}
