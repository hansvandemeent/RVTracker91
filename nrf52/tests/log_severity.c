#include <assert.h>
#include <string.h>
#include "log_severity.h"

struct output {
	char data[256];
	size_t length;
};

static void emit(uint8_t byte, void *context)
{
	struct output *output = context;
	assert(output->length < sizeof(output->data) - 1);
	output->data[output->length++] = (char)byte;
	output->data[output->length] = '\0';
}

static void feed(struct log_severity_filter *filter, struct output *output, const char *input)
{
	while (*input) log_severity_filter_byte(filter, (uint8_t)*input++, emit, output);
}

int main(void)
{
	struct log_severity_filter filter = {0};
	struct output output = {0};
	feed(&filter, &output, "[00:00:01] <in");
	feed(&filter, &output, "f> hello <wr");
	feed(&filter, &output, "n> warning <err> error <dbg> debug\n");
	feed(&filter, &output, "unrelated <word> <<inf> test\n");
	feed(&filter, &output, "<err>without-space\n");
	assert(strcmp(output.data, "[00:00:01] hello warning error debug\n"
		      "unrelated <word> <test\nwithout-space\n") == 0);
	return 0;
}
