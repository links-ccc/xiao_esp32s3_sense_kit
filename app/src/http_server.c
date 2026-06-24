/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "badge_app.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/mem_stats.h>
#include <zephyr/sys/sys_heap.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(badge_http, CONFIG_EMILY_KIT_LOG_LEVEL);

#define RESPONSE_MAX 12288U
#define ROUTE_MAX 256U

#if defined(CONFIG_SYS_HEAP_RUNTIME_STATS) && (K_HEAP_MEM_POOL_SIZE > 0)
extern struct k_heap _system_heap;
#endif

struct http_request {
	char method[8];
	char path[ROUTE_MAX];
	char query[ROUTE_MAX];
	char token[64];
	char body[CONFIG_APP_HTTP_REQUEST_MAX];
	size_t body_len;
};

static struct badge_store *server_store;
static struct badge_capture *server_capture;
static struct k_thread http_thread;
static K_THREAD_STACK_DEFINE(http_stack, CONFIG_APP_HTTP_STACK_SIZE);
static char response_buf[RESPONSE_MAX];

static const char index_html[] =
	"<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
	"<title>Emily Badge</title><style>"
	"body{font-family:system-ui,-apple-system,BlinkMacSystemFont,sans-serif;margin:20px;max-width:960px}"
	"button{margin:4px;padding:8px 12px}code{background:#eee;padding:2px 4px}"
	".event{border-top:1px solid #ddd;padding:10px 0}.muted{color:#666}"
	"img{max-width:320px;display:block;margin-top:8px}audio{display:block;margin-top:8px;width:320px}"
	"</style></head><body><h1>Emily Badge</h1>"
	"<p class=muted>SoftAP API token: <code>emily-dev</code></p>"
	"<div><button onclick=statusNow()>Status</button><button onclick=startRec()>Start</button>"
	"<button onclick=stopRec()>Stop</button><button onclick=photo()>Photo</button>"
	"<button onclick=loadEvents()>Refresh</button></div><pre id=status></pre><div id=events></div>"
	"<script>"
	"const token='emily-dev';"
	"async function api(p,o){let r=await fetch(p+(p.includes('?')?'&':'?')+'token='+token,o);"
	"let t=await r.text();try{return JSON.parse(t)}catch(e){return {status:r.status,text:t}}}"
	"async function statusNow(){status.textContent=JSON.stringify(await api('/api/v1/status'),null,2)}"
	"async function startRec(){status.textContent=JSON.stringify(await api('/api/v1/record/start',{method:'POST'}),null,2)}"
	"async function stopRec(){status.textContent=JSON.stringify(await api('/api/v1/record/stop',{method:'POST'}),null,2);loadEvents()}"
	"async function photo(){status.textContent=JSON.stringify(await api('/api/v1/photo/capture',{method:'POST'}),null,2);loadEvents()}"
	"async function ack(id,bytes){await api('/api/v1/ack',{method:'POST',body:JSON.stringify({event_id:id,client_id:'web',bytes_received:bytes,remote_ref:'web'})});loadEvents()}"
	"async function loadEvents(){let d=await api('/api/v1/events?status=all');events.innerHTML='';"
	"(d.events||[]).forEach(e=>{let div=document.createElement('div');div.className='event';"
	"let u=e.file_url||('/api/v1/file?event_id='+encodeURIComponent(e.event_id));let bytes=e.size_bytes||e.bytes;"
	"let mime=e.mime||e.content_type||'';"
	"let media=e.type=='photo'&&mime=='image/jpeg'?`<img src='${u}'>`:e.type=='audio'?`<audio controls src='${u}'></audio>`:'';"
	"div.innerHTML=`<b>${e.type}</b> ${e.event_id} ${e.status} ${bytes} bytes "
	"<a href='${u}'>download</a> <button onclick=\"ack('${e.event_id}',${bytes})\">Ack</button>${media}`;"
	"events.appendChild(div)})}statusNow();loadEvents();"
	"</script></body></html>";

static int send_all(int fd, const void *data, size_t len)
{
	const uint8_t *p = data;

	while (len > 0U) {
		ssize_t sent = zsock_send(fd, p, len, 0);

		if (sent < 0) {
			return -errno;
		}
		if (sent == 0) {
			return -EIO;
		}

		p += sent;
		len -= (size_t)sent;
	}

	return 0;
}

static const char *reason_phrase(int status)
{
	switch (status) {
	case 200:
		return "OK";
	case 201:
		return "Created";
	case 202:
		return "Accepted";
	case 400:
		return "Bad Request";
	case 401:
		return "Unauthorized";
	case 404:
		return "Not Found";
	case 409:
		return "Conflict";
	case 413:
		return "Payload Too Large";
	case 500:
		return "Internal Server Error";
	case 503:
		return "Service Unavailable";
	default:
		return "Error";
	}
}

static int send_header(int fd, int status, const char *content_type,
		       size_t len)
{
	char hdr[256];
	int n = snprintk(hdr, sizeof(hdr),
			 "HTTP/1.1 %d %s\r\n"
			 "Connection: close\r\n"
			 "Access-Control-Allow-Origin: *\r\n"
			 "Content-Type: %s\r\n"
			 "Content-Length: %u\r\n\r\n",
			 status, reason_phrase(status), content_type,
			 (uint32_t)len);

	if (n < 0 || (size_t)n >= sizeof(hdr)) {
		return -ENAMETOOLONG;
	}

	return send_all(fd, hdr, (size_t)n);
}

static int send_body(int fd, int status, const char *content_type,
		     const char *body)
{
	size_t len = strlen(body);
	int ret = send_header(fd, status, content_type, len);

	if (ret < 0) {
		return ret;
	}

	return send_all(fd, body, len);
}

static int send_json_error(int fd, int status, int err, const char *message)
{
	char body[160];
	int n = snprintk(body, sizeof(body),
			 "{\"ok\":false,\"error\":%d,\"message\":\"%s\"}\n",
			 err, message);

	if (n < 0 || (size_t)n >= sizeof(body)) {
		return -ENAMETOOLONG;
	}

	return send_body(fd, status, "application/json", body);
}

static int send_json_error_v2(int fd, int status, int err, const char *code,
			      const char *message)
{
	char body[224];
	int n = snprintk(body, sizeof(body),
			 "{\"ok\":false,\"schema\":\"badge.error.v1\","
			 "\"error\":%d,\"code\":\"%s\",\"message\":\"%s\"}\n",
			 err, code, message);

	if (n < 0 || (size_t)n >= sizeof(body)) {
		return -ENAMETOOLONG;
	}

	return send_body(fd, status, "application/json", body);
}

static int content_length_from_headers(const char *req)
{
	const char *p = strstr(req, "\nContent-Length:");
	char *end = NULL;
	unsigned long len;

	if (p == NULL) {
		p = strstr(req, "\ncontent-length:");
	}
	if (p == NULL) {
		return 0;
	}

	p = strchr(p, ':');
	if (p == NULL) {
		return 0;
	}

	len = strtoul(p + 1, &end, 10);
	if (end == p + 1) {
		return 0;
	}

	return (int)len;
}

static bool header_get(const char *req, const char *key, char *out,
		       size_t out_len)
{
	const size_t key_len = strlen(key);
	const char *line = req;

	if (req == NULL || key == NULL || out == NULL || out_len == 0U) {
		return false;
	}

	while (line != NULL && *line != '\0') {
		const char *next = strstr(line, "\r\n");
		size_t line_len = next == NULL ? strlen(line) : (size_t)(next - line);
		size_t value_len;
		const char *value;

		if (line_len == 0U) {
			break;
		}

		if (line_len > key_len + 1U &&
		    strncasecmp(line, key, key_len) == 0 &&
		    line[key_len] == ':') {
			value = line + key_len + 1U;
			while (*value == ' ' || *value == '\t') {
				value++;
			}
			value_len = line_len - (size_t)(value - line);
			if (value_len >= out_len) {
				value_len = out_len - 1U;
			}
			memcpy(out, value, value_len);
			out[value_len] = '\0';
			return true;
		}

		line = next == NULL ? NULL : next + 2;
	}

	return false;
}

static int read_request(int fd, struct http_request *out)
{
	static char req_buf[CONFIG_APP_HTTP_REQUEST_MAX + 1U];
	size_t used = 0U;
	char *header_end = NULL;
	int content_len = 0;
	int first_line_len;
	char url[ROUTE_MAX];

	memset(out, 0, sizeof(*out));
	memset(req_buf, 0, sizeof(req_buf));

	while (used < CONFIG_APP_HTTP_REQUEST_MAX) {
		ssize_t got = zsock_recv(fd, &req_buf[used],
					 CONFIG_APP_HTTP_REQUEST_MAX - used, 0);

		if (got < 0) {
			return -errno;
		}
		if (got == 0) {
			return -ECONNRESET;
		}

		used += (size_t)got;
		req_buf[used] = '\0';
		header_end = strstr(req_buf, "\r\n\r\n");
		if (header_end != NULL) {
			content_len = content_length_from_headers(req_buf);
			if (content_len < 0) {
				return -EINVAL;
			}
			size_t header_bytes = (size_t)(header_end + 4 - req_buf);
			if (header_bytes + (size_t)content_len >
			    CONFIG_APP_HTTP_REQUEST_MAX) {
				return -EMSGSIZE;
			}
			if (used >= header_bytes + (size_t)content_len) {
				break;
			}
		}
	}

	if (header_end == NULL) {
		return -EINVAL;
	}

	first_line_len = sscanf(req_buf, "%7s %255s", out->method, url);
	if (first_line_len != 2) {
		return -EINVAL;
	}

	(void)header_get(req_buf, "X-Badge-Token", out->token,
			 sizeof(out->token));

	char *query = strchr(url, '?');
	if (query != NULL) {
		*query++ = '\0';
		strncpy(out->query, query, sizeof(out->query));
		out->query[sizeof(out->query) - 1U] = '\0';
	}

	strncpy(out->path, url, sizeof(out->path));
	out->path[sizeof(out->path) - 1U] = '\0';

	if (content_len > 0) {
		const char *body = header_end + 4;

		memcpy(out->body, body, (size_t)content_len);
		out->body[content_len] = '\0';
		out->body_len = (size_t)content_len;
	}

	return 0;
}

static bool query_get(const char *src, const char *key, char *out,
		      size_t out_len)
{
	size_t key_len = strlen(key);
	const char *p = src;

	if (src == NULL || out == NULL || out_len == 0U) {
		return false;
	}

	while (*p != '\0') {
		if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
			const char *v = p + key_len + 1U;
			size_t n = 0U;

			while (v[n] != '\0' && v[n] != '&' && n + 1U < out_len) {
				out[n] = v[n] == '+' ? ' ' : v[n];
				n++;
			}
			out[n] = '\0';
			return true;
		}
		p = strchr(p, '&');
		if (p == NULL) {
			break;
		}
		p++;
	}

	return false;
}

static bool json_get_string(const char *line, const char *key, char *out,
			    size_t out_len)
{
	char needle[40];
	char *p;
	size_t n = 0U;

	if (snprintk(needle, sizeof(needle), "\"%s\"", key) >= sizeof(needle)) {
		return false;
	}

	p = strstr(line, needle);
	if (p == NULL) {
		return false;
	}
	p = strchr(p + strlen(needle), ':');
	if (p == NULL) {
		return false;
	}
	p = strchr(p, '"');
	if (p == NULL) {
		return false;
	}
	p++;

	while (p[n] != '\0' && p[n] != '"' && n + 1U < out_len) {
		out[n] = p[n];
		n++;
	}
	out[n] = '\0';
	return p[n] == '"';
}

static bool json_get_u32(const char *line, const char *key, uint32_t *out)
{
	char needle[40];
	char *p;
	char *end = NULL;
	unsigned long value;

	if (snprintk(needle, sizeof(needle), "\"%s\"", key) >= sizeof(needle)) {
		return false;
	}

	p = strstr(line, needle);
	if (p == NULL) {
		return false;
	}
	p = strchr(p + strlen(needle), ':');
	if (p == NULL) {
		return false;
	}
	value = strtoul(p + 1, &end, 10);
	if (end == p + 1) {
		return false;
	}

	*out = (uint32_t)value;
	return true;
}

static bool request_auth_ok(const struct http_request *req)
{
	char token[64];

	if (strlen(CONFIG_APP_DEV_TOKEN) == 0U) {
		return true;
	}

	if (query_get(req->query, "token", token, sizeof(token)) &&
	    strcmp(token, CONFIG_APP_DEV_TOKEN) == 0) {
		return true;
	}

	if (strcmp(req->token, CONFIG_APP_DEV_TOKEN) == 0) {
		return true;
	}

	return false;
}

static const char *logical_path(const char *path)
{
	if (path != NULL && strncmp(path, "/SD:", 4) == 0) {
		return path + 4;
	}

	return path == NULL ? "" : path;
}

static uint32_t free_heap_bytes(void)
{
#if defined(CONFIG_SYS_HEAP_RUNTIME_STATS) && (K_HEAP_MEM_POOL_SIZE > 0)
	struct sys_memory_stats stats;

	if (sys_heap_runtime_stats_get(&_system_heap.heap, &stats) == 0) {
		return (uint32_t)MIN(stats.free_bytes, (size_t)UINT32_MAX);
	}
#endif

	return 0U;
}

static uint32_t free_psram_bytes(void)
{
#if defined(CONFIG_ESP_SPIRAM) && defined(CONFIG_ESP_SPIRAM_HEAP_SIZE)
	return CONFIG_ESP_SPIRAM_HEAP_SIZE;
#else
	return 0U;
#endif
}

static void fill_status(struct badge_status *status)
{
	memset(status, 0, sizeof(*status));
	badge_capture_fill_status(server_capture, status);
	badge_wifi_fill_status(status);
	status->storage_ready = server_store->ready;
	status->event_count = server_store->count;
	status->pending_count = badge_store_count_status(server_store, false);
	status->uploaded_count = badge_store_count_status(server_store, true);
	status->free_heap = free_heap_bytes();
	status->free_psram = free_psram_bytes();
}

static int event_json_v1(const struct badge_event *event, char *buf, size_t len)
{
	int n = snprintk(buf, len,
			 "{\"ok\":true,\"event\":{\"seq\":%u,"
			 "\"event_id\":\"%s\",\"type\":\"%s\","
			 "\"status\":\"%s\",\"bytes\":%u,"
			 "\"duration_ms\":%u,\"crc32\":\"%08x\","
			 "\"url\":\"/api/file?event_id=%s\"}}\n",
			 event->seq, event->id, event->type,
			 event->uploaded ? "uploaded" : "pending", event->bytes,
			 event->duration_ms, event->crc32, event->id);

	return n < 0 || (size_t)n >= len ? -ENAMETOOLONG : 0;
}

static int event_json_v2(const struct badge_event *event, char *buf, size_t len)
{
	int n = snprintk(buf, len,
			 "{\"ok\":true,\"schema\":\"badge.event.response.v1\","
			 "\"device_id\":\"%s\",\"event\":{\"seq\":%u,"
			 "\"event_id\":\"%s\",\"type\":\"%s\","
			 "\"status\":\"%s\",\"created_ms\":%lld,"
			 "\"file_path\":\"%s\",\"mime\":\"%s\","
			 "\"size_bytes\":%u,\"duration_ms\":%u,"
			 "\"file_url\":\"/api/v1/file?event_id=%s\"}}\n",
			 CONFIG_APP_DEVICE_ID, event->seq, event->id, event->type,
			 event->uploaded ? "uploaded" : "pending",
			 event->created_ms, logical_path(event->path),
			 event->content_type, event->bytes, event->duration_ms,
			 event->id);

	return n < 0 || (size_t)n >= len ? -ENAMETOOLONG : 0;
}

static int route_device(int fd)
{
	int n = snprintk(
		response_buf, sizeof(response_buf),
		"{\"schema\":\"badge.device.v1\","
		"\"device_id\":\"%s\",\"device_name\":\"%s\","
		"\"firmware\":\"%s\",\"hardware\":\"%s\","
		"\"capabilities\":{\"audio_recording\":true,"
		"\"photo_capture\":true,\"sd_storage\":true,"
		"\"http_file_streaming\":true,\"ack_status\":true},"
		"\"api\":{\"version\":\"v1\",\"base_path\":\"/api/v1\"}}\n",
		CONFIG_APP_DEVICE_ID, CONFIG_APP_BADGE_NAME,
		CONFIG_APP_FIRMWARE_VERSION, CONFIG_APP_HARDWARE_NAME);

	if (n < 0 || (size_t)n >= sizeof(response_buf)) {
		return send_json_error_v2(fd, 500, -ENAMETOOLONG,
					  "response_too_large",
					  "device response too large");
	}

	return send_body(fd, 200, "application/json", response_buf);
}

static int route_status(int fd, bool v2)
{
	struct badge_status status = {0};
	int ret;

	fill_status(&status);

	ret = v2 ? badge_store_status_v2_json(server_store, &status,
					      response_buf,
					      sizeof(response_buf)) :
		   badge_store_status_json(server_store, &status, response_buf,
					   sizeof(response_buf));
	if (ret < 0) {
		return v2 ? send_json_error_v2(fd, 500, ret,
					       "response_too_large",
					       "status too large") :
			    send_json_error(fd, 500, ret, "status too large");
	}

	return send_body(fd, 200, "application/json", response_buf);
}

static int route_events(int fd, const struct http_request *req, bool v2)
{
	char status[16] = "all";
	char after[16] = {0};
	uint32_t after_seq = 0U;
	int ret;

	(void)query_get(req->query, "status", status, sizeof(status));
	if (query_get(req->query, "after_seq", after, sizeof(after))) {
		after_seq = (uint32_t)strtoul(after, NULL, 10);
	}

	ret = v2 ? badge_store_events_v2_json(server_store, status, after_seq,
					      response_buf,
					      sizeof(response_buf)) :
		   badge_store_events_json(server_store, status, after_seq,
					   response_buf, sizeof(response_buf));
	if (ret < 0) {
		return v2 ? send_json_error_v2(fd, 500, ret,
					       "response_too_large",
					       "events too large") :
			    send_json_error(fd, 500, ret, "events too large");
	}

	return send_body(fd, 200, "application/json", response_buf);
}

static int route_file(int fd, const struct http_request *req, bool v2)
{
	char event_id[BADGE_EVENT_ID_MAX];
	struct badge_event event;
	const struct badge_event *found;
	struct fs_dirent stat;
	struct fs_file_t file;
	uint8_t chunk[CONFIG_APP_HTTP_IO_CHUNK];
	int ret;

	if (!query_get(req->query, "event_id", event_id, sizeof(event_id))) {
		return v2 ? send_json_error_v2(fd, 400, -EINVAL, "bad_request",
					       "missing event_id") :
			    send_json_error(fd, 400, -EINVAL, "missing event_id");
	}

	k_mutex_lock(&server_store->lock, K_FOREVER);
	found = badge_store_find(server_store, event_id);
	if (found == NULL) {
		k_mutex_unlock(&server_store->lock);
		return v2 ? send_json_error_v2(fd, 404, -ENOENT,
					       "event_not_found",
					       "event not found") :
			    send_json_error(fd, 404, -ENOENT,
					    "event not found");
	}
	event = *found;
	k_mutex_unlock(&server_store->lock);

	ret = fs_stat(event.path, &stat);
	if (ret < 0) {
		return v2 ? send_json_error_v2(fd, 404, ret, "file_missing",
					       "file not found") :
			    send_json_error(fd, 404, ret, "file not found");
	}

	ret = send_header(fd, 200, event.content_type, stat.size);
	if (ret < 0) {
		return ret;
	}

	fs_file_t_init(&file);
	ret = fs_open(&file, event.path, FS_O_READ);
	if (ret < 0) {
		return ret;
	}

	while (true) {
		ssize_t got = fs_read(&file, chunk, sizeof(chunk));

		if (got < 0) {
			ret = (int)got;
			break;
		}
		if (got == 0) {
			break;
		}

		ret = send_all(fd, chunk, (size_t)got);
		if (ret < 0) {
			break;
		}
	}

	fs_close(&file);
	return ret;
}

static int route_capture_photo(int fd, const struct http_request *req, bool v2)
{
	char response[512];
	struct badge_event event;
	int ret;

	if (!request_auth_ok(req)) {
		return v2 ? send_json_error_v2(fd, 401, -EACCES,
					       "unauthorized", "bad token") :
			    send_json_error(fd, 401, -EACCES, "bad token");
	}

	ret = badge_capture_photo(server_capture, &event);
	if (ret < 0) {
		if (v2) {
			return send_json_error_v2(fd, ret == -EBUSY ? 409 : 500,
						  ret,
						  ret == -EBUSY ?
							  "device_busy" :
							  "camera_not_ready",
						  "photo capture failed");
		}
		return send_json_error(fd, ret == -EBUSY ? 409 : 503, ret,
				       "photo capture failed");
	}

	ret = v2 ? event_json_v2(&event, response, sizeof(response)) :
		   event_json_v1(&event, response, sizeof(response));
	if (ret < 0) {
		return v2 ? send_json_error_v2(fd, 500, ret,
					       "response_too_large",
					       "response too large") :
			    send_json_error(fd, 500, ret, "response too large");
	}

	return send_body(fd, 201, "application/json", response);
}

static int route_record_start(int fd, const struct http_request *req, bool v2)
{
	int ret;

	if (!request_auth_ok(req)) {
		return v2 ? send_json_error_v2(fd, 401, -EACCES,
					       "unauthorized", "bad token") :
			    send_json_error(fd, 401, -EACCES, "bad token");
	}

	ret = badge_record_start(server_capture);
	if (ret < 0 && ret != -EALREADY) {
		if (v2) {
			return send_json_error_v2(fd, ret == -EBUSY ? 409 : 500,
						  ret,
						  ret == -EBUSY ?
							  "device_busy" :
							  "mic_not_ready",
						  "record start failed");
		}
		return send_json_error(fd, ret == -EBUSY ? 409 : 503, ret,
				       "record start failed");
	}

	if (v2) {
		return send_body(fd, ret == -EALREADY ? 202 : 201,
				 "application/json",
				 "{\"ok\":true,\"schema\":\"badge.record.v1\","
				 "\"device_id\":\"" CONFIG_APP_DEVICE_ID
				 "\",\"state\":\"recording\"}\n");
	}

	return send_body(fd, ret == -EALREADY ? 202 : 201, "application/json",
			 "{\"ok\":true,\"state\":\"recording\"}\n");
}

static int route_record_stop(int fd, const struct http_request *req, bool v2)
{
	char response[512];
	struct badge_event event;
	int ret;

	if (!request_auth_ok(req)) {
		return v2 ? send_json_error_v2(fd, 401, -EACCES,
					       "unauthorized", "bad token") :
			    send_json_error(fd, 401, -EACCES, "bad token");
	}

	ret = badge_record_stop(server_capture, &event);
	if (ret < 0) {
		if (v2) {
			return send_json_error_v2(fd,
						  ret == -EALREADY ? 409 : 500,
						  ret,
						  ret == -EALREADY ?
							  "device_busy" :
							  "sd_not_ready",
						  "record stop failed");
		}
		return send_json_error(fd, ret == -EALREADY ? 409 : 503, ret,
				       "record stop failed");
	}

	ret = v2 ? event_json_v2(&event, response, sizeof(response)) :
		   event_json_v1(&event, response, sizeof(response));
	if (ret < 0) {
		return v2 ? send_json_error_v2(fd, 500, ret,
					       "response_too_large",
					       "response too large") :
			    send_json_error(fd, 500, ret, "response too large");
	}

	return send_body(fd, 201, "application/json", response);
}

static int route_ack(int fd, const struct http_request *req, bool v2)
{
	char event_id[BADGE_EVENT_ID_MAX] = {0};
	char client_id[32] = "sync";
	char remote_ref[BADGE_REMOTE_REF_MAX] = "";
	char bytes_str[16] = {0};
	char ack_status[16] = "uploaded";
	uint32_t bytes = 0U;
	int ret;

	if (!request_auth_ok(req)) {
		return v2 ? send_json_error_v2(fd, 401, -EACCES,
					       "unauthorized", "bad token") :
			    send_json_error(fd, 401, -EACCES, "bad token");
	}

	(void)query_get(req->query, "event_id", event_id, sizeof(event_id));
	(void)query_get(req->query, "client_id", client_id, sizeof(client_id));
	(void)query_get(req->query, "remote_ref", remote_ref,
			sizeof(remote_ref));
	if (query_get(req->query, "bytes_received", bytes_str,
		      sizeof(bytes_str)) ||
	    query_get(req->query, "bytes", bytes_str, sizeof(bytes_str))) {
		bytes = (uint32_t)strtoul(bytes_str, NULL, 10);
	}

	if (req->body_len > 0U) {
		(void)json_get_string(req->body, "event_id", event_id,
				      sizeof(event_id));
		(void)json_get_string(req->body, "client_id", client_id,
				      sizeof(client_id));
		(void)json_get_string(req->body, "remote_ref", remote_ref,
				      sizeof(remote_ref));
		(void)json_get_string(req->body, "status", ack_status,
				      sizeof(ack_status));
		(void)json_get_u32(req->body, "bytes_received", &bytes);
	}

	if (event_id[0] == '\0' || bytes == 0U) {
		return v2 ? send_json_error_v2(
				    fd, 400, -EINVAL, "bad_request",
				    "event_id and bytes_received required") :
			    send_json_error(fd, 400, -EINVAL,
					    "event_id and bytes_received required");
	}
	if (strcmp(ack_status, "uploaded") != 0) {
		return v2 ? send_json_error_v2(fd, 400, -EINVAL,
					       "bad_request",
					       "ack status must be uploaded") :
			    send_json_error(fd, 400, -EINVAL,
					    "ack status must be uploaded");
	}

	ret = badge_store_ack(server_store, event_id, client_id, bytes,
			      remote_ref);
	if (ret < 0) {
		if (v2) {
			return send_json_error_v2(fd, ret == -ENOENT ? 404 : 400,
						  ret,
						  ret == -ENOENT ?
							  "event_not_found" :
							  "size_mismatch",
						  "ack rejected");
		}
		return send_json_error(fd, ret == -ENOENT ? 404 : 400, ret,
				       "ack rejected");
	}

	if (v2) {
		char body[160];
		int n = snprintk(body, sizeof(body),
				 "{\"ok\":true,\"schema\":\"badge.ack.v1\","
				 "\"event_id\":\"%s\",\"status\":\"uploaded\"}\n",
				 event_id);

		if (n < 0 || (size_t)n >= sizeof(body)) {
			return send_json_error_v2(fd, 500, -ENAMETOOLONG,
						  "response_too_large",
						  "ack response too large");
		}
		return send_body(fd, 200, "application/json", body);
	}

	return send_body(fd, 200, "application/json",
			 "{\"ok\":true,\"status\":\"uploaded\"}\n");
}

static int handle_request(int fd, const struct http_request *req)
{
	if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/") == 0) {
		return send_body(fd, 200, "text/html; charset=utf-8", index_html);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/v1/device") == 0) {
		return route_device(fd);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/v1/status") == 0) {
		return route_status(fd, true);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/v1/events") == 0) {
		return route_events(fd, req, true);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/v1/file") == 0) {
		return route_file(fd, req, true);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/v1/photo/capture") == 0) {
		return route_capture_photo(fd, req, true);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/v1/record/start") == 0) {
		return route_record_start(fd, req, true);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/v1/record/stop") == 0) {
		return route_record_stop(fd, req, true);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/v1/ack") == 0) {
		return route_ack(fd, req, true);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/status") == 0) {
		return route_status(fd, false);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/events") == 0) {
		return route_events(fd, req, false);
	}
	if (strcmp(req->method, "GET") == 0 &&
	    strcmp(req->path, "/api/file") == 0) {
		return route_file(fd, req, false);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/capture/photo") == 0) {
		return route_capture_photo(fd, req, false);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/record/start") == 0) {
		return route_record_start(fd, req, false);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/record/stop") == 0) {
		return route_record_stop(fd, req, false);
	}
	if (strcmp(req->method, "POST") == 0 &&
	    strcmp(req->path, "/api/ack") == 0) {
		return route_ack(fd, req, false);
	}

	return send_json_error(fd, 404, -ENOENT, "route not found");
}

static void http_thread_entry(void *p1, void *p2, void *p3)
{
	int serv;
	struct sockaddr_in bind_addr = {0};

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	serv = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (serv < 0) {
		LOG_ERR("socket failed (%d)", errno);
		return;
	}

	bind_addr.sin_family = AF_INET;
	bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
	bind_addr.sin_port = htons(CONFIG_APP_HTTP_PORT);

	if (zsock_bind(serv, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
		LOG_ERR("bind failed (%d)", errno);
		zsock_close(serv);
		return;
	}

	if (zsock_listen(serv, 3) < 0) {
		LOG_ERR("listen failed (%d)", errno);
		zsock_close(serv);
		return;
	}

	LOG_INF("HTTP server listening on port %d", CONFIG_APP_HTTP_PORT);

	while (true) {
		struct sockaddr_in client_addr;
		socklen_t client_len = sizeof(client_addr);
		struct http_request req;
		int client;
		int ret;

		client = zsock_accept(serv, (struct sockaddr *)&client_addr,
				      &client_len);
		if (client < 0) {
			k_msleep(100);
			continue;
		}

		ret = read_request(client, &req);
		if (ret < 0) {
			(void)send_json_error(client,
					      ret == -EMSGSIZE ? 413 : 400, ret,
					      "bad request");
		} else {
			ret = handle_request(client, &req);
			if (ret < 0) {
				LOG_WRN("request %s %s failed (%d)", req.method,
					req.path, ret);
			}
		}

		zsock_close(client);
	}
}

int badge_http_server_start(struct badge_store *store, struct badge_capture *cap)
{
	if (store == NULL || cap == NULL) {
		return -EINVAL;
	}

	server_store = store;
	server_capture = cap;
	k_thread_create(&http_thread, http_stack, K_THREAD_STACK_SIZEOF(http_stack),
			http_thread_entry, NULL, NULL, NULL, 8, 0, K_NO_WAIT);
	k_thread_name_set(&http_thread, "badge_http");
	return 0;
}
