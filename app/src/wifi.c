/*
 * Copyright (c) 2026
 * SPDX-License-Identifier: Apache-2.0
 */

#include "badge_app.h"

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/dhcpv4.h>
#include <zephyr/net/dhcpv4_server.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/wifi_mgmt.h>

LOG_MODULE_REGISTER(badge_wifi, CONFIG_EMILY_KIT_LOG_LEVEL);

#define MACSTR "%02X:%02X:%02X:%02X:%02X:%02X"
#define WIFI_EVENT_MASK \
	(NET_EVENT_WIFI_SCAN_RESULT | NET_EVENT_WIFI_SCAN_DONE | \
	 NET_EVENT_WIFI_CONNECT_RESULT | NET_EVENT_WIFI_DISCONNECT_RESULT | \
	 NET_EVENT_WIFI_AP_ENABLE_RESULT | NET_EVENT_WIFI_AP_DISABLE_RESULT | \
	 NET_EVENT_WIFI_AP_STA_CONNECTED | NET_EVENT_WIFI_AP_STA_DISCONNECTED)

static struct net_if *ap_iface;
static struct net_if *sta_iface;
static struct net_mgmt_event_callback wifi_cb;
static struct net_mgmt_event_callback ipv4_cb;
static K_SEM_DEFINE(scan_done_sem, 0, 1);
static K_SEM_DEFINE(sta_ipv4_sem, 0, 1);
static bool ap_ready;
static bool sta_ready;
static bool sta_got_ip;
static bool sta_target_seen;
static bool sta_target_bssid_set;
static uint8_t sta_target_channel;
static uint8_t sta_target_bssid[WIFI_MAC_ADDR_LEN];
static uint8_t scan_result_count;
static uint32_t ap_clients;
static char active_ip[NET_IPV4_ADDR_LEN] = CONFIG_APP_SOFTAP_IP_ADDRESS;

static void remember_dhcp_addr(struct net_if *iface, struct net_if_addr *if_addr,
			       void *user_data)
{
	bool *found = user_data;

	if (*found || if_addr->addr_type != NET_ADDR_DHCP) {
		return;
	}

	(void)net_addr_ntop(AF_INET, &if_addr->address.in_addr, active_ip,
			    sizeof(active_ip));
	*found = true;
}

static void wifi_event_handler(struct net_mgmt_event_callback *cb,
			       uint64_t mgmt_event, struct net_if *iface)
{
	switch (mgmt_event) {
	case NET_EVENT_WIFI_SCAN_RESULT: {
		const struct wifi_scan_result *entry = cb->info;
		char ssid[WIFI_SSID_MAX_LEN + 1];

		if (entry == NULL || entry->ssid_length >= sizeof(ssid)) {
			break;
		}
		memcpy(ssid, entry->ssid, entry->ssid_length);
		ssid[entry->ssid_length] = '\0';
		scan_result_count++;
		if (strcmp(ssid, CONFIG_APP_STA_SSID) == 0) {
			sta_target_seen = true;
			sta_target_channel = entry->channel;
			if (entry->mac_length == WIFI_MAC_ADDR_LEN) {
				memcpy(sta_target_bssid, entry->mac, WIFI_MAC_ADDR_LEN);
				sta_target_bssid_set = true;
			}
			LOG_INF("STA scan found target ssid=%s channel=%u rssi=%d security=%d",
				ssid, entry->channel, entry->rssi, entry->security);
		}
		break;
	}
	case NET_EVENT_WIFI_SCAN_DONE:
		LOG_INF("STA scan done results=%u target_seen=%d", scan_result_count,
			sta_target_seen);
		k_sem_give(&scan_done_sem);
		break;
	case NET_EVENT_WIFI_CONNECT_RESULT: {
		const struct wifi_status *status = cb->info;

		if (iface != sta_iface) {
			break;
		}
		sta_ready = status == NULL || status->status == 0;
		if (sta_ready) {
			LOG_INF("STA connected ssid=%s", CONFIG_APP_STA_SSID);
			net_dhcpv4_start(sta_iface);
		} else {
			LOG_WRN("STA connect failed status=%d",
				status == NULL ? 0 : status->status);
		}
		break;
	}
	case NET_EVENT_WIFI_DISCONNECT_RESULT:
		if (iface == sta_iface) {
			sta_ready = false;
			sta_got_ip = false;
			LOG_WRN("STA disconnected");
		}
		break;
	case NET_EVENT_WIFI_AP_ENABLE_RESULT:
		ap_ready = true;
		strncpy(active_ip, CONFIG_APP_SOFTAP_IP_ADDRESS,
			sizeof(active_ip));
		active_ip[sizeof(active_ip) - 1U] = '\0';
		LOG_INF("SoftAP enabled ssid=%s ip=%s", CONFIG_APP_SOFTAP_SSID,
			CONFIG_APP_SOFTAP_IP_ADDRESS);
		break;
	case NET_EVENT_WIFI_AP_DISABLE_RESULT:
		ap_ready = false;
		LOG_INF("SoftAP disabled");
		break;
	case NET_EVENT_WIFI_AP_STA_CONNECTED: {
		const struct wifi_ap_sta_info *sta = cb->info;

		ap_clients++;
		if (sta != NULL) {
			LOG_INF("station joined " MACSTR, sta->mac[0], sta->mac[1],
				sta->mac[2], sta->mac[3], sta->mac[4],
				sta->mac[5]);
		}
		break;
	}
	case NET_EVENT_WIFI_AP_STA_DISCONNECTED:
		if (ap_clients > 0U) {
			ap_clients--;
		}
		LOG_INF("station left");
		break;
	default:
		break;
	}
}

static void ipv4_event_handler(struct net_mgmt_event_callback *cb,
			       uint64_t mgmt_event, struct net_if *iface)
{
	bool found = false;

	ARG_UNUSED(cb);

	if (mgmt_event != NET_EVENT_IPV4_ADDR_ADD || iface != sta_iface) {
		return;
	}

	net_if_ipv4_addr_foreach(sta_iface, remember_dhcp_addr, &found);
	if (found) {
		sta_got_ip = true;
		LOG_INF("STA IPv4 address=%s", active_ip);
		k_sem_give(&sta_ipv4_sem);
	}
}

static void scan_for_sta_target(void)
{
	int ret;

	if (sta_iface == NULL || strlen(CONFIG_APP_STA_SSID) == 0U) {
		return;
	}

	sta_target_seen = false;
	sta_target_bssid_set = false;
	sta_target_channel = WIFI_CHANNEL_ANY;
	memset(sta_target_bssid, 0, sizeof(sta_target_bssid));
	scan_result_count = 0U;
	k_sem_reset(&scan_done_sem);

	ret = net_mgmt(NET_REQUEST_WIFI_SCAN, sta_iface, NULL, 0);
	if (ret < 0) {
		LOG_WRN("STA scan request failed (%d)", ret);
		return;
	}

	ret = k_sem_take(&scan_done_sem, K_SECONDS(12));
	if (ret < 0) {
		LOG_WRN("STA scan timed out");
	}
}

static int configure_ap_ipv4(void)
{
	static struct net_in_addr addr;
	static struct net_in_addr netmask;
	struct net_in_addr pool_start;
	int ret;

	ret = net_addr_pton(NET_AF_INET, CONFIG_APP_SOFTAP_IP_ADDRESS, &addr);
	if (ret < 0) {
		return ret;
	}
	ret = net_addr_pton(NET_AF_INET, CONFIG_APP_SOFTAP_NETMASK, &netmask);
	if (ret < 0) {
		return ret;
	}

	net_if_ipv4_set_gw(ap_iface, &addr);
	if (net_if_ipv4_addr_add(ap_iface, &addr, NET_ADDR_MANUAL, 0) == NULL) {
		return -EIO;
	}
	if (!net_if_ipv4_set_netmask_by_addr(ap_iface, &addr, &netmask)) {
		return -EIO;
	}

	pool_start = addr;
	pool_start.s4_addr[3] += 10U;
	ret = net_dhcpv4_server_start(ap_iface, &pool_start);
	if (ret < 0 && ret != -EALREADY) {
		return ret;
	}

	return 0;
}

static int start_softap(void)
{
	static struct wifi_connect_req_params ap_config;
	int ret;

	if (ap_iface == NULL) {
		return -ENODEV;
	}

	ret = configure_ap_ipv4();
	if (ret < 0) {
		LOG_ERR("SoftAP IPv4 setup failed (%d)", ret);
		return ret;
	}

	memset(&ap_config, 0, sizeof(ap_config));
	ap_config.ssid = (const uint8_t *)CONFIG_APP_SOFTAP_SSID;
	ap_config.ssid_length = strlen(CONFIG_APP_SOFTAP_SSID);
	ap_config.psk = (const uint8_t *)CONFIG_APP_SOFTAP_PSK;
	ap_config.psk_length = strlen(CONFIG_APP_SOFTAP_PSK);
	ap_config.channel = CONFIG_APP_SOFTAP_CHANNEL;
	ap_config.band = WIFI_FREQ_BAND_2_4_GHZ;
	ap_config.security = ap_config.psk_length == 0U ? WIFI_SECURITY_TYPE_NONE :
							WIFI_SECURITY_TYPE_PSK;
	ap_config.mfp = WIFI_MFP_OPTIONAL;

	ret = net_mgmt(NET_REQUEST_WIFI_AP_ENABLE, ap_iface, &ap_config,
		       sizeof(ap_config));
	if (ret < 0) {
		LOG_ERR("SoftAP enable failed (%d)", ret);
		return ret;
	}

	return 0;
}

static int start_sta(void)
{
	static struct wifi_connect_req_params sta_config;
	int ret;

	if (sta_iface == NULL || strlen(CONFIG_APP_STA_SSID) == 0U) {
		return -ENODEV;
	}

	memset(&sta_config, 0, sizeof(sta_config));
	sta_config.ssid = (const uint8_t *)CONFIG_APP_STA_SSID;
	sta_config.ssid_length = strlen(CONFIG_APP_STA_SSID);
	sta_config.psk = (const uint8_t *)CONFIG_APP_STA_PSK;
	sta_config.psk_length = strlen(CONFIG_APP_STA_PSK);
	sta_config.security = sta_config.psk_length == 0U ? WIFI_SECURITY_TYPE_NONE :
							 WIFI_SECURITY_TYPE_PSK;
	sta_config.channel = WIFI_CHANNEL_ANY;
	sta_config.band = WIFI_FREQ_BAND_2_4_GHZ;
	sta_config.mfp = WIFI_MFP_OPTIONAL;
	sta_config.timeout = CONFIG_APP_STA_CONNECT_TIMEOUT_SECONDS;

	scan_for_sta_target();
	if (sta_target_seen) {
		sta_config.channel = sta_target_channel;
		if (sta_target_bssid_set) {
			memcpy(sta_config.bssid, sta_target_bssid,
			       sizeof(sta_config.bssid));
		}
		LOG_INF("STA using scan target channel=%u bssid_set=%d",
			sta_config.channel, sta_target_bssid_set);
	}

	LOG_INF("connecting STA ssid=%s", CONFIG_APP_STA_SSID);
	ret = net_mgmt(NET_REQUEST_WIFI_CONNECT, sta_iface, &sta_config,
		       sizeof(sta_config));
	if (ret < 0) {
		LOG_ERR("STA connect request failed (%d)", ret);
		return ret;
	}

	ret = k_sem_take(&sta_ipv4_sem,
			 K_SECONDS(CONFIG_APP_STA_CONNECT_TIMEOUT_SECONDS));
	if (ret < 0 || !sta_got_ip) {
		LOG_WRN("STA did not get IPv4 address before timeout");
		(void)net_mgmt(NET_REQUEST_WIFI_DISCONNECT, sta_iface, NULL, 0);
		return -ETIMEDOUT;
	}

	return 0;
}

int badge_wifi_start(void)
{
	int ret = -ENODEV;

	net_mgmt_init_event_callback(
		&wifi_cb, wifi_event_handler, WIFI_EVENT_MASK);
	net_mgmt_add_event_callback(&wifi_cb);
	net_mgmt_init_event_callback(
		&ipv4_cb, ipv4_event_handler, NET_EVENT_IPV4_ADDR_ADD);
	net_mgmt_add_event_callback(&ipv4_cb);

	ap_iface = net_if_get_wifi_sap();
	sta_iface = net_if_get_wifi_sta();
	if (ap_iface == NULL) {
		ap_iface = net_if_get_default();
	}
	if (sta_iface == NULL) {
		sta_iface = net_if_get_default();
	}

	if (strlen(CONFIG_APP_STA_SSID) > 0U) {
		ret = start_sta();
		if (ret == 0) {
			LOG_INF("STA ready ip=%s", active_ip);
			return 0;
		}
		LOG_WRN("STA unavailable (%d)", ret);
	}

#if defined(CONFIG_APP_SOFTAP_FALLBACK)
	LOG_INF("starting SoftAP fallback");
	return start_softap();
#else
	return ret;
#endif
}

void badge_wifi_fill_status(struct badge_status *status)
{
	if (status == NULL) {
		return;
	}

	status->wifi_sta_ready = sta_ready && sta_got_ip;
	status->wifi_ap_ready = ap_ready;
	status->wifi_clients = ap_clients;
	status->wifi_rssi = 0;
	status->ip_addr = active_ip;
}
