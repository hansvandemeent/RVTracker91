/* Webhook JSON transport over HTTPS using the modem TLS stack. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <modem/modem_key_mgmt.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/tls_credentials.h>
#include "webhook/webhook_telemetry.h"
#include "webhook/ca_roots.h"

LOG_MODULE_REGISTER(webhook_telemetry, LOG_LEVEL_INF);

#define WEBHOOK_TLS_SEC_TAG_X1 42
#define WEBHOOK_TLS_SEC_TAG_X2 43
#define WEBHOOK_RESPONSE_TIMEOUT_SECONDS 15

int webhook_telemetry_prepare(void)
{
	static const struct {
		nrf_sec_tag_t tag;
		const char *pem;
	} roots[] = {
		{ WEBHOOK_TLS_SEC_TAG_X1, ca_letsencrypt_x1 },
		{ WEBHOOK_TLS_SEC_TAG_X2, ca_amazon_root_ca1 },
	};

	for (size_t i = 0; i < ARRAY_SIZE(roots); i++) {
		bool exists = false;
		int err = modem_key_mgmt_exists(roots[i].tag,
						MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN, &exists);
		if (err) {
			LOG_ERR("Webhook CA check failed for tag %u: %d",
				(unsigned int)roots[i].tag, err);
			return err;
		}
		if (exists) {
			err = modem_key_mgmt_cmp(roots[i].tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN,
						 roots[i].pem, strlen(roots[i].pem));
			if (err == 0) {
				LOG_INF("Webhook CA tag %u verified",
					(unsigned int)roots[i].tag);
				continue;
			}
			if (err < 0) {
				LOG_ERR("Webhook CA compare failed for tag %u: %d",
					(unsigned int)roots[i].tag, err);
				return err;
			}
			LOG_WRN("Webhook CA tag %u holds a different certificate; replacing",
				(unsigned int)roots[i].tag);
		} else {
			LOG_INF("Webhook CA tag %u missing; writing",
				(unsigned int)roots[i].tag);
		}
		err = modem_key_mgmt_write(roots[i].tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN,
					   roots[i].pem, strlen(roots[i].pem));
		if (err) {
			LOG_ERR("Webhook CA write failed for tag %u: %d",
				(unsigned int)roots[i].tag, err);
			return err;
		}
		LOG_INF("Webhook CA tag %u stored", (unsigned int)roots[i].tag);
	}
	return 0;
}

/* Splits https://host[:port]/path; *path points into the source URL. */
static int parse_webhook_url(const char *url, char *host, size_t host_size,
			     uint16_t *port, const char **path)
{
	if (strncmp(url, "https://", 8) != 0) return -EINVAL;
	const char *start = url + 8;
	const char *slash = strchr(start, '/');
	if (!slash || slash == start) return -EINVAL;
	const char *colon = memchr(start, ':', (size_t)(slash - start));
	size_t host_length = colon ? (size_t)(colon - start) : (size_t)(slash - start);
	if (!host_length || host_length >= host_size) return -EINVAL;
	memcpy(host, start, host_length);
	host[host_length] = '\0';
	if (!cfg_valid_hostname(host)) return -EINVAL;
	if (colon) {
		uint32_t value = 0;
		for (const char *p = colon + 1; p < slash; p++) {
			if (*p < '0' || *p > '9') return -EINVAL;
			value = value * 10U + (uint32_t)(*p - '0');
			if (value == 0 || value > 65535U) return -EINVAL;
		}
		*port = (uint16_t)value;
	} else {
		*port = 443;
	}
	*path = slash;
	return 0;
}

static int send_all(int fd, const char *data, size_t len)
{
	while (len) {
		ssize_t n = zsock_send(fd, data, len, 0);
		if (n <= 0) return n == 0 ? -ECONNRESET : -errno;
		data += n;
		len -= n;
	}
	return 0;
}

static int post_json(const struct device_config *config, const char *body, size_t body_length)
{
	char host[64], port_text[6], request[1024], response[128];
	struct zsock_addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
	struct zsock_addrinfo *address = NULL;
	const char *path;
	uint16_t port;
	int fd = -1, err, status = 0, n;

	err = parse_webhook_url(config->webhook_url, host, sizeof(host), &port, &path);
	if (err) return err;
	n = snprintk(port_text, sizeof(port_text), "%u", port);
	if (n < 0 || n >= sizeof(port_text)) return -EMSGSIZE;
	err = zsock_getaddrinfo(host, port_text, &hints, &address);
	if (err) {
		LOG_WRN("Webhook host lookup failed: %d", err);
		return -EHOSTUNREACH;
	}
	fd = zsock_socket(address->ai_family, address->ai_socktype, IPPROTO_TLS_1_2);
	if (fd < 0) { err = -errno; LOG_WRN("Webhook socket creation failed: %d", err); goto out; }
	sec_tag_t sec_tags[] = { WEBHOOK_TLS_SEC_TAG_X1, WEBHOOK_TLS_SEC_TAG_X2 };
	if (zsock_setsockopt(fd, SOL_TLS, TLS_SEC_TAG_LIST, sec_tags, sizeof(sec_tags)) < 0) {
		err = -errno; LOG_WRN("Webhook security tag setup failed: %d", err); goto out;
	}
	if (zsock_setsockopt(fd, SOL_TLS, TLS_HOSTNAME, host, strlen(host) + 1) < 0) {
		err = -errno; LOG_WRN("Webhook hostname setup failed: %d", err); goto out;
	}
	int verify = TLS_PEER_VERIFY_REQUIRED;
	if (zsock_setsockopt(fd, SOL_TLS, TLS_PEER_VERIFY, &verify, sizeof(verify)) < 0) {
		err = -errno; LOG_WRN("Webhook verification setup failed: %d", err); goto out;
	}
	struct zsock_timeval timeout = { .tv_sec = WEBHOOK_RESPONSE_TIMEOUT_SECONDS };
	if (zsock_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0)
		LOG_WRN("Webhook receive timeout setup failed: %d", errno);
	if (zsock_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0)
		LOG_WRN("Webhook send timeout setup failed: %d", errno);
	LOG_INF("Webhook connecting to %s:%u", host, port);
	if (zsock_connect(fd, address->ai_addr, address->ai_addrlen) < 0) {
		err = -errno;
		LOG_WRN("Webhook connect failed: %d%s", err,
			err == -ECONNREFUSED ?
			" (TLS handshake rejected; check stored CA certificates)" : "");
		goto out;
	}
	n = snprintk(request, sizeof(request),
		     "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\n"
		     "Content-Length: %u\r\nConnection: close\r\n\r\n%s",
		     path, host, (unsigned int)body_length, body);
	if (n < 0 || n >= sizeof(request)) { err = -EMSGSIZE; goto out; }
	err = send_all(fd, request, n);
	if (err) { LOG_WRN("Webhook request send failed: %d", err); goto out; }
	n = zsock_recv(fd, response, sizeof(response) - 1, 0);
	if (n <= 0) {
		err = n == 0 ? -ECONNRESET : -errno;
		LOG_WRN("Webhook response receive failed: %d", err);
		goto out;
	}
	response[n] = '\0';
	(void)sscanf(response, "HTTP/%*u.%*u %d", &status);
	if (status < 200 || status > 299) {
		LOG_WRN("Webhook HTTP response: %d", status);
		err = -EACCES;
	} else {
		LOG_INF("Webhook accepted %u bytes", (unsigned int)body_length);
		err = 0;
	}
out:
	if (fd >= 0) (void)zsock_close(fd);
	zsock_freeaddrinfo(address);
	return err;
}

/* Builds {"<name>":<number>,...}; the field names identify the payload kind. */
static int build_json(char *body, size_t size,
		      const struct sensor_measurement *items, size_t count, size_t *length)
{
	int n = snprintk(body, size, "{");
	if (n < 0 || (size_t)n >= size) return -EMSGSIZE;
	size_t offset = (size_t)n;
	for (size_t i = 0; i < count; i++) {
		if (!items[i].name || items[i].decimals > 6) return -EINVAL;
		for (const char *p = items[i].name; *p; p++)
			if ((*p < 'a' || *p > 'z') && (*p < 'A' || *p > 'Z') &&
			    (*p < '0' || *p > '9') && *p != '_') return -EINVAL;
		int32_t divisor = 1;
		for (uint8_t j = 0; j < items[i].decimals; j++) divisor *= 10;
		int64_t magnitude = items[i].value_milli;
		bool negative = magnitude < 0;
		if (negative) magnitude = -magnitude;
		if (items[i].decimals == 0) {
			n = snprintk(body + offset, size - offset,
				     "%s\"%s\":%s%ld", i ? "," : "", items[i].name,
				     negative ? "-" : "", (long)magnitude);
		} else {
			n = snprintk(body + offset, size - offset,
				     "%s\"%s\":%s%ld.%0*ld", i ? "," : "", items[i].name,
				     negative ? "-" : "", (long)(magnitude / divisor),
				     items[i].decimals, (long)(magnitude % divisor));
		}
		if (n < 0 || (size_t)n >= size - offset) return -EMSGSIZE;
		offset += (size_t)n;
	}
	if (offset + 2 > size) return -EMSGSIZE;
	body[offset++] = '}';
	body[offset] = '\0';
	*length = offset;
	return 0;
}

int webhook_telemetry_send_measurements(const struct device_config *config,
					const struct sensor_measurement *measurements,
					size_t count)
{
	char body[512];
	size_t length = 0;
	int err;

	if (!config || !measurements || !count) return -EINVAL;
	err = build_json(body, sizeof(body), measurements, count, &length);
	if (err) return err;
	return post_json(config, body, length);
}

int webhook_telemetry_send_armed(const struct device_config *config, bool armed)
{
	const struct sensor_measurement state[] = {
		{ .name = "a", .value_milli = armed ? 1 : 0, .decimals = 0 },
	};
	char body[128];
	size_t length = 0;
	int err;

	if (!config) return -EINVAL;
	err = build_json(body, sizeof(body), state, ARRAY_SIZE(state), &length);
	if (err) return err;
	return post_json(config, body, length);
}

int webhook_telemetry_send_location(const struct device_config *config,
				    int32_t latitude_e6, int32_t longitude_e6)
{
	const struct sensor_measurement position[] = {
		{ .name = "lat", .value_milli = latitude_e6, .decimals = 6 },
		{ .name = "lon", .value_milli = longitude_e6, .decimals = 6 },
	};
	char body[192];
	size_t length = 0;
	int err;

	if (!config) return -EINVAL;
	err = build_json(body, sizeof(body), position, ARRAY_SIZE(position), &length);
	if (err) return err;
	return post_json(config, body, length);
}

int webhook_telemetry_send_moved(const struct device_config *config)
{
	const struct sensor_measurement moved[] = {
		{ .name = "m", .value_milli = 1, .decimals = 0 },
	};
	char body[128];
	size_t length = 0;
	int err;

	if (!config) return -EINVAL;
	err = build_json(body, sizeof(body), moved, ARRAY_SIZE(moved), &length);
	if (err) return err;
	return post_json(config, body, length);
}
