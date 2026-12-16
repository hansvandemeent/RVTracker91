#ifndef CONFIG_WIRE_H_
#define CONFIG_WIRE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Maximum lengths include the terminating NUL. Wire strings are hex encoded. */
#define CFG_APN_SIZE 64
#define CFG_WEBHOOK_URL_SIZE 384
#define CFG_FENCE_SIZE 48
#define CFG_LINE_SIZE 1024

struct device_config {
	char apn[CFG_APN_SIZE];
	char webhook_url[CFG_WEBHOOK_URL_SIZE];
	char fence[CFG_FENCE_SIZE];
};

static inline bool cfg_valid_hostname(const char *value)
{
	if (!*value) return false;
	for (; *value; value++) {
		if ((*value >= 'a' && *value <= 'z') || (*value >= 'A' && *value <= 'Z') ||
		    (*value >= '0' && *value <= '9') || *value == '-' || *value == '.') continue;
		return false;
	}
	return true;
}

/* Accepts https://host[:port]/path with a printable, space-free path. */
static inline bool cfg_valid_webhook_url(const char *url)
{
	if (strncmp(url, "https://", 8) != 0) return false;
	const char *host = url + 8;
	const char *slash = strchr(host, '/');
	if (!slash || slash == host) return false;
	const char *colon = memchr(host, ':', (size_t)(slash - host));
	size_t host_length = colon ? (size_t)(colon - host) : (size_t)(slash - host);
	char name[64];
	if (!host_length || host_length >= sizeof(name)) return false;
	memcpy(name, host, host_length);
	name[host_length] = '\0';
	if (!cfg_valid_hostname(name)) return false;
	if (colon) {
		uint32_t port = 0;
		for (const char *p = colon + 1; p < slash; p++) {
			if (*p < '0' || *p > '9') return false;
			port = port * 10U + (uint32_t)(*p - '0');
			if (port == 0 || port > 65535U) return false;
		}
	}
	for (const char *p = slash; *p; p++) if (*p <= ' ' || *p >= 0x7f) return false;
	return true;
}

static inline int cfg_hex_value(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

/* Only printable ASCII is accepted; this excludes embedded NUL and delimiters. */
static inline bool cfg_hex_decode(char *dst, size_t capacity, const char *src)
{
	size_t i = 0;
	if (!capacity) return false;

	while (*src) {
		int hi = cfg_hex_value(*src++);
		if (!*src) return false;
		int lo = cfg_hex_value(*src++);
		if (hi < 0 || lo < 0 || i + 1 >= capacity) return false;
		unsigned int c = (unsigned int)((hi << 4) | lo);
		if (c < 0x20 || c > 0x7e) return false;
		dst[i++] = (char)c;
	}
	dst[i] = '\0';
	return true;
}

static inline bool cfg_hex_encode(char *dst, size_t capacity, const char *src)
{
	static const char digits[] = "0123456789abcdef";
	size_t i = 0;

	while (*src) {
		unsigned char c = (unsigned char)*src++;
		if (c < 0x20 || c > 0x7e || i + 2 >= capacity) return false;
		dst[i++] = digits[c >> 4];
		dst[i++] = digits[c & 15];
	}
	if (i >= capacity) return false;
	dst[i] = '\0';
	return true;
}

/* Parses a fence radius in metres: a positive whole number up to 10000000.
 * Output pointer may be NULL to only validate the text. */
static inline bool cfg_parse_fence(const char *text, double *radius)
{
	double rad = 0.0;
	const char *p = text;

	if (*p < '0' || *p > '9') return false;
	while (*p >= '0' && *p <= '9') rad = rad * 10.0 + (*p++ - '0');
	if (*p || rad <= 0.0 || rad > 10000000.0) return false;
	if (radius) *radius = rad;
	return true;
}

/* Parses the previous "lat,lon,radius" format with decimal degrees and a
 * positive radius in metres; used only to migrate settings stored by older
 * firmware. Output pointers may be NULL to only validate the text. */
static inline bool cfg_parse_fence_legacy(const char *text, double *latitude,
					  double *longitude, double *radius)
{
	double lat, lon, rad;

	const char *p = text;
	bool negative = false;
	if (*p == '+' || *p == '-') {
		negative = *p == '-';
		p++;
	}
	if (*p < '0' || *p > '9') return false;
	lat = 0;
	while (*p >= '0' && *p <= '9') lat = lat * 10.0 + (*p++ - '0');
	if (*p == '.') {
		double scale = 0.1;
		p++;
		if (*p < '0' || *p > '9') return false;
		while (*p >= '0' && *p <= '9') {
			lat += (*p++ - '0') * scale;
			scale /= 10.0;
		}
	}
	if (negative) lat = -lat;
	if (*p != ',' || lat < -90.0 || lat > 90.0) return false;
	p++;

	negative = false;
	if (*p == '+' || *p == '-') {
		negative = *p == '-';
		p++;
	}
	if (*p < '0' || *p > '9') return false;
	lon = 0;
	while (*p >= '0' && *p <= '9') lon = lon * 10.0 + (*p++ - '0');
	if (*p == '.') {
		double scale = 0.1;
		p++;
		if (*p < '0' || *p > '9') return false;
		while (*p >= '0' && *p <= '9') {
			lon += (*p++ - '0') * scale;
			scale /= 10.0;
		}
	}
	if (negative) lon = -lon;
	if (*p != ',' || lon < -180.0 || lon > 180.0) return false;
	p++;

	if (*p < '0' || *p > '9') return false;
	rad = 0;
	while (*p >= '0' && *p <= '9') rad = rad * 10.0 + (*p++ - '0');
	if (*p || rad <= 0.0 || rad > 10000000.0) return false;

	if (latitude) *latitude = lat;
	if (longitude) *longitude = lon;
	if (radius) *radius = rad;
	return true;
}

/* Splits in place, preserving empty fields, and rejects excess fields. */
static inline bool cfg_split(char *text, char **fields, size_t count)
{
	size_t n = 0;
	fields[n++] = text;
	for (char *p = text; *p; ++p) {
		if (*p == '|') {
			*p = '\0';
			if (n == count) return false;
			fields[n++] = p + 1;
		}
	}
	return n == count;
}

static inline bool cfg_parse_u32(const char *s, uint32_t *out)
{
	uint32_t value = 0;
	if (!*s) return false;
	while (*s) {
		if (*s < '0' || *s > '9') return false;
		uint32_t digit = (uint32_t)(*s++ - '0');
		if (value > (UINT32_MAX - digit) / 10U) return false;
		value = value * 10U + digit;
	}
	*out = value;
	return true;
}

#endif
