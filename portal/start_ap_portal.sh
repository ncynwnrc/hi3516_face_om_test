#!/bin/sh

AP_IF="${AP_IF:-wlan0}"
AP_IP="${AP_IP:-192.168.4.1}"
AP_SSID="${AP_SSID:-Hi3516-Setup}"
AP_PASS="${AP_PASS:-12345678}"
PORTAL_BIN="${PORTAL_BIN:-/root/hi3516_ap_portal}"
HOSTAPD_CONF="/tmp/hostapd_portal.conf"

find_cmd()
{
    for p in "$@"; do
        if [ -x "$p" ]; then
            echo "$p"
            return 0
        fi
    done
    return 1
}

load_one_ko()
{
    name="$1"
    for dir in /root /drv/ko/extdrv /drv/ko /ws73 /etc/ws73; do
        if [ -f "$dir/$name.ko" ]; then
            insmod "$dir/$name.ko" 2>/dev/null || true
            return 0
        fi
    done
    return 0
}

echo "[ap] stop station/client services..."
killall wpa_supplicant 2>/dev/null || true
killall udhcpc 2>/dev/null || true
killall hostapd 2>/dev/null || true
killall hi3516_ap_portal 2>/dev/null || true
sleep 1

echo "[ap] load ws73 modules if needed..."
load_one_ko plat_soc
load_one_ko wifi_soc
sleep 1

echo "[ap] configure interface $AP_IF..."
ifconfig "$AP_IF" up || {
    echo "[ap] ERROR: $AP_IF not found"
    exit 1
}
ifconfig "$AP_IF" "$AP_IP" netmask 255.255.255.0

HOSTAPD_BIN="$(find_cmd /root/hostapd /bin/hostapd /usr/bin/hostapd /sbin/hostapd)"
if [ -z "$HOSTAPD_BIN" ]; then
    echo "[ap] ERROR: hostapd not found"
    exit 1
fi

cat > "$HOSTAPD_CONF" <<EOF
interface=$AP_IF
driver=nl80211
ssid=$AP_SSID
hw_mode=g
channel=6
ieee80211n=1
wmm_enabled=1
auth_algs=1
ignore_broadcast_ssid=0
wpa=2
wpa_passphrase=$AP_PASS
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
EOF

echo "[ap] start hostapd: ssid=$AP_SSID pass=$AP_PASS"
"$HOSTAPD_BIN" -B "$HOSTAPD_CONF" || {
    echo "[ap] ERROR: hostapd start failed"
    exit 1
}

echo "[ap] start captive portal..."
chmod +x "$PORTAL_BIN" 2>/dev/null || true
"$PORTAL_BIN" &

echo "[ap] ready"
echo "[ap] connect WiFi SSID: $AP_SSID"
echo "[ap] password: $AP_PASS"
echo "[ap] portal: http://$AP_IP/"
