/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "emily_sample_common.h"

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/net/dhcpv4_server.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/sys/printk.h>

#define AP_SSID "EmilyTest"
#define AP_PSK "emily12345"
#define AP_IP "192.168.4.1"
#define AP_NETMASK "255.255.255.0"
#define HTTP_PORT 8080
#define TEST_FILE_BYTES (100U * 1024U * 1024U)
#define CHUNK_BYTES 1400U

#define NET_EVENT_WIFI_MASK \
	(NET_EVENT_WIFI_AP_ENABLE_RESULT | NET_EVENT_WIFI_AP_DISABLE_RESULT | \
	 NET_EVENT_WIFI_AP_STA_CONNECTED | NET_EVENT_WIFI_AP_STA_DISCONNECTED)

static struct net_if *ap_iface;
static struct net_mgmt_event_callback wifi_cb;
static uint32_t expected_crc;
static char expected_sha256_hex[65];

static void fill_payload(uint8_t *buf, size_t len, uint32_t offset)
{
	for (size_t i = 0; i < len; i++) {
		uint32_t x = offset + i;

		buf[i] = (uint8_t)((x * 31U) ^ (x >> 7) ^ 0x5aU);
	}
}

struct sha256_ctx {
	uint32_t state[8];
	uint64_t bit_len;
	uint8_t data[64];
	size_t data_len;
};

static const uint32_t sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static uint32_t rotr32(uint32_t value, uint32_t bits)
{
	return (value >> bits) | (value << (32U - bits));
}

static void sha256_transform(struct sha256_ctx *ctx, const uint8_t block[64])
{
	uint32_t m[64];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;

	for (size_t i = 0; i < 16U; i++) {
		size_t j = i * 4U;

		m[i] = ((uint32_t)block[j] << 24) |
		       ((uint32_t)block[j + 1U] << 16) |
		       ((uint32_t)block[j + 2U] << 8) |
		       (uint32_t)block[j + 3U];
	}

	for (size_t i = 16U; i < 64U; i++) {
		uint32_t s0 = rotr32(m[i - 15U], 7U) ^
			      rotr32(m[i - 15U], 18U) ^ (m[i - 15U] >> 3);
		uint32_t s1 = rotr32(m[i - 2U], 17U) ^
			      rotr32(m[i - 2U], 19U) ^ (m[i - 2U] >> 10);

		m[i] = m[i - 16U] + s0 + m[i - 7U] + s1;
	}

	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];

	for (size_t i = 0; i < 64U; i++) {
		uint32_t s1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^
			      rotr32(e, 25U);
		uint32_t ch = (e & f) ^ (~e & g);
		uint32_t temp1 = h + s1 + ch + sha256_k[i] + m[i];
		uint32_t s0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^
			      rotr32(a, 22U);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t temp2 = s0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

static void sha256_init(struct sha256_ctx *ctx)
{
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->bit_len = 0U;
	ctx->data_len = 0U;
}

static void sha256_update(struct sha256_ctx *ctx, const uint8_t *data,
			  size_t len)
{
	while (len > 0U) {
		size_t room = sizeof(ctx->data) - ctx->data_len;
		size_t take = MIN(room, len);

		memcpy(&ctx->data[ctx->data_len], data, take);
		ctx->data_len += take;
		data += take;
		len -= take;

		if (ctx->data_len == sizeof(ctx->data)) {
			sha256_transform(ctx, ctx->data);
			ctx->bit_len += 512U;
			ctx->data_len = 0U;
		}
	}
}

static void sha256_final(struct sha256_ctx *ctx, uint8_t hash[32])
{
	ctx->bit_len += ctx->data_len * 8U;
	ctx->data[ctx->data_len++] = 0x80U;

	if (ctx->data_len > 56U) {
		memset(&ctx->data[ctx->data_len], 0,
		       sizeof(ctx->data) - ctx->data_len);
		sha256_transform(ctx, ctx->data);
		ctx->data_len = 0U;
	}

	memset(&ctx->data[ctx->data_len], 0, 56U - ctx->data_len);
	for (size_t i = 0; i < 8U; i++) {
		ctx->data[63U - i] = (uint8_t)(ctx->bit_len >> (i * 8U));
	}
	sha256_transform(ctx, ctx->data);

	for (size_t i = 0; i < 8U; i++) {
		hash[i * 4U] = (uint8_t)(ctx->state[i] >> 24);
		hash[i * 4U + 1U] = (uint8_t)(ctx->state[i] >> 16);
		hash[i * 4U + 2U] = (uint8_t)(ctx->state[i] >> 8);
		hash[i * 4U + 3U] = (uint8_t)ctx->state[i];
	}
}

static void sha256_to_hex(const uint8_t hash[32], char hex[65])
{
	static const char digits[] = "0123456789abcdef";

	for (size_t i = 0; i < 32U; i++) {
		hex[i * 2U] = digits[hash[i] >> 4];
		hex[i * 2U + 1U] = digits[hash[i] & 0x0fU];
	}
	hex[64] = '\0';
}

static void compute_expected_hashes(void)
{
	static uint8_t buf[CHUNK_BYTES];
	struct sha256_ctx sha;
	uint8_t hash[32];
	uint32_t crc = 0U;
	uint32_t sent = 0U;

	sha256_init(&sha);

	while (sent < TEST_FILE_BYTES) {
		size_t n = MIN((uint32_t)sizeof(buf), TEST_FILE_BYTES - sent);

		fill_payload(buf, n, sent);
		crc = emily_crc32_update(crc, buf, n);
		sha256_update(&sha, buf, n);
		sent += n;
	}

	sha256_final(&sha, hash);
	sha256_to_hex(hash, expected_sha256_hex);
	expected_crc = crc;
}

static int send_all(int fd, const void *data, size_t len)
{
	const uint8_t *p = data;

	while (len > 0U) {
		ssize_t ret = zsock_send(fd, p, len, 0);

		if (ret < 0) {
			return -errno;
		}
		if (ret == 0) {
			return -EIO;
		}

		p += ret;
		len -= (size_t)ret;
	}

	return 0;
}

static void wifi_event_handler(struct net_mgmt_event_callback *cb,
			       uint64_t mgmt_event, struct net_if *iface)
{
	ARG_UNUSED(cb);
	ARG_UNUSED(iface);

	switch (mgmt_event) {
	case NET_EVENT_WIFI_AP_ENABLE_RESULT:
		printk("SoftAP enabled: ssid=%s ip=%s\n", AP_SSID, AP_IP);
		break;
	case NET_EVENT_WIFI_AP_DISABLE_RESULT:
		printk("SoftAP disabled\n");
		break;
	case NET_EVENT_WIFI_AP_STA_CONNECTED:
		printk("SoftAP station connected\n");
		break;
	case NET_EVENT_WIFI_AP_STA_DISCONNECTED:
		printk("SoftAP station disconnected\n");
		break;
	default:
		break;
	}
}

static int enable_dhcpv4_server(void)
{
	static struct net_in_addr addr;
	static struct net_in_addr netmask;

	if (net_addr_pton(AF_INET, AP_IP, &addr) != 0) {
		return -EINVAL;
	}
	if (net_addr_pton(AF_INET, AP_NETMASK, &netmask) != 0) {
		return -EINVAL;
	}

	net_if_ipv4_set_gw(ap_iface, &addr);
	if (net_if_ipv4_addr_add(ap_iface, &addr, NET_ADDR_MANUAL, 0) == NULL) {
		return -EADDRINUSE;
	}
	if (!net_if_ipv4_set_netmask_by_addr(ap_iface, &addr, &netmask)) {
		return -EINVAL;
	}

	addr.s4_addr[3] += 10U;
	return net_dhcpv4_server_start(ap_iface, &addr);
}

static int enable_ap(void)
{
	struct wifi_connect_req_params ap_config = {
		.ssid = (const uint8_t *)AP_SSID,
		.ssid_length = sizeof(AP_SSID) - 1U,
		.psk = (const uint8_t *)AP_PSK,
		.psk_length = sizeof(AP_PSK) - 1U,
		.channel = WIFI_CHANNEL_ANY,
		.band = WIFI_FREQ_BAND_2_4_GHZ,
		.security = WIFI_SECURITY_TYPE_PSK,
	};
	int ret;

	ap_iface = net_if_get_wifi_sap();
	if (ap_iface == NULL) {
		ap_iface = net_if_get_default();
	}
	if (ap_iface == NULL) {
		return -ENODEV;
	}

	ret = enable_dhcpv4_server();
	if (ret < 0) {
		return ret;
	}

	return net_mgmt(NET_REQUEST_WIFI_AP_ENABLE, ap_iface, &ap_config,
			sizeof(ap_config));
}

static void serve_hash(int client)
{
	char body[192];
	char header[192];
	int body_len = snprintk(body, sizeof(body),
				"size=%u\nsha256=%s\ncrc32=%08x\n",
				TEST_FILE_BYTES, expected_sha256_hex, expected_crc);
	int header_len = snprintk(header, sizeof(header),
				  "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
				  body_len);

	(void)send_all(client, header, header_len);
	(void)send_all(client, body, body_len);
}

static void serve_file(int client)
{
	static uint8_t buf[CHUNK_BYTES];
	struct sha256_ctx sha;
	uint8_t hash[32];
	char sha_hex[65];
	char header[192];
	uint32_t sent = 0U;
	uint32_t crc = 0U;
	int ret;
	int header_len = snprintk(header, sizeof(header),
				  "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
				  TEST_FILE_BYTES);

	ret = send_all(client, header, header_len);
	sha256_init(&sha);
	while (ret == 0 && sent < TEST_FILE_BYTES) {
		size_t n = MIN((uint32_t)sizeof(buf), TEST_FILE_BYTES - sent);

		fill_payload(buf, n, sent);
		crc = emily_crc32_update(crc, buf, n);
		sha256_update(&sha, buf, n);
		ret = send_all(client, buf, n);
		sent += n;

		if ((sent % (10U * 1024U * 1024U)) < n) {
			printk("served %u/%u bytes crc=%08x\n", sent,
		       TEST_FILE_BYTES, crc);
		}
	}

	sha256_final(&sha, hash);
	sha256_to_hex(hash, sha_hex);
	printk("download finished ret=%d bytes=%u sha256=%s expected=%s crc32=%08x expected=%08x\n",
	       ret, sent, sha_hex, expected_sha256_hex, crc, expected_crc);
}

static void serve_404(int client)
{
	const char msg[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";

	(void)send_all(client, msg, sizeof(msg) - 1U);
}

static void http_server(void)
{
	int server = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	struct sockaddr_in addr = {
		.sin_family = AF_INET,
		.sin_port = htons(HTTP_PORT),
		.sin_addr.s_addr = INADDR_ANY,
	};

	if (server < 0) {
		printk("socket failed errno=%d\n", errno);
		return;
	}

	if (zsock_bind(server, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		printk("bind failed errno=%d\n", errno);
		return;
	}

	if (zsock_listen(server, 2) < 0) {
		printk("listen failed errno=%d\n", errno);
		return;
	}

	printk("HTTP server ready: http://%s:%d/100mb.bin\n", AP_IP, HTTP_PORT);
	printk("Expected: http://%s:%d/hash.txt sha256=%s crc32=%08x\n",
	       AP_IP, HTTP_PORT, expected_sha256_hex, expected_crc);

	while (true) {
		char req[256];
		int client = zsock_accept(server, NULL, NULL);

		if (client < 0) {
			printk("accept failed errno=%d\n", errno);
			continue;
		}

		ssize_t len = zsock_recv(client, req, sizeof(req) - 1U, 0);
		if (len > 0) {
			req[len] = '\0';
			if (strstr(req, "GET /100mb.bin ") != NULL) {
				serve_file(client);
			} else if (strstr(req, "GET /hash.txt ") != NULL) {
				serve_hash(client);
			} else {
				serve_404(client);
			}
		}

		(void)zsock_close(client);
	}
}

int main(void)
{
	int ret;

	emily_banner("04 SoftAP hash download");
	printk("Preparing deterministic 100 MB SHA-256/CRC32...\n");
	compute_expected_hashes();
	printk("expected sha256=%s crc32=%08x\n", expected_sha256_hex,
	       expected_crc);

	net_mgmt_init_event_callback(&wifi_cb, wifi_event_handler,
				     NET_EVENT_WIFI_MASK);
	net_mgmt_add_event_callback(&wifi_cb);

	k_sleep(K_SECONDS(5));

	ret = enable_ap();
	emily_result("enable SoftAP", ret);
	if (ret < 0) {
		return 0;
	}

	http_server();
	return 0;
}
