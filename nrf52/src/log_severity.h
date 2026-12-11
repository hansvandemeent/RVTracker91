#ifndef LOG_SEVERITY_H_
#define LOG_SEVERITY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Stream filter: preserve partial tags across UART read boundaries. */
struct log_severity_filter {
	uint8_t pending[5];
	size_t length;
	bool skip_space;
};

typedef void (*log_severity_emit_t)(uint8_t byte, void *context);

static inline void log_severity_filter_byte(struct log_severity_filter *filter, uint8_t byte,
					    log_severity_emit_t emit, void *context)
{
	static const char *const tags[] = { "<err>", "<wrn>", "<inf>", "<dbg>" };
	if (filter->skip_space) {
		filter->skip_space = false;
		if (byte == ' ') return;
	}
	filter->pending[filter->length++] = byte;
	while (filter->length) {
		bool prefix = false;
		for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
			if (memcmp(filter->pending, tags[i], filter->length) == 0) {
				prefix = true;
				break;
			}
		}
		if (prefix) {
			if (filter->length == sizeof(filter->pending)) {
				filter->length = 0;
				filter->skip_space = true;
			}
			return;
		}
		emit(filter->pending[0], context);
		filter->length--;
		memmove(filter->pending, filter->pending + 1, filter->length);
	}
}

#endif /* LOG_SEVERITY_H_ */
