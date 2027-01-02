#!/bin/sh
# /cache/kernel6/usb_gadget.sh up|down: the Hub's USB device side on the Linux 6.18 system
# (configfs), in place of the stock usbhid on gadgetfs.
#
#   interface 0  HID, 64-byte IN and OUT reports: the device the PC tools look for (046D:C129,
#                the stock identity), relayed to hub_util usbwifi by hub_util usbhid
#   interface 1+ CDC NCM: network to the PC (gadget0, the Hub is 192.168.7.1; rc.sh)
#
# down unbinds it from the controller and removes it (up creates it again): an unbound NCM
# function kept its network interface, so gadget0 stayed in host mode.
#
# start  the whole device side: USB role gadget, up, usb0 renamed gadget0 (network_manager.sh
#        takes usb* for an Ethernet adapter) as 192.168.7.1 with a DHCP server giving the PC
#        192.168.7.2, and hub_util usbhid (rc.sh at boot; network_manager.sh when host mode
#        found no Ethernet adapter)
# stop   all of it down (start_usb_eth.sh, before host mode)
G=/sys/kernel/config/usb_gadget/hub
UDC=ci_hdrc.0
ROLE=/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role

# Pure-octet IPv4 subnet overlap check (safe in 32-bit BusyBox ash; avoids signed overflow)
subnets_overlap() {
    local ip1="$1" m1="$2" ip2="$3" m2="$4"
    local old_ifs="$IFS" a1 a2 a3 a4 b1 b2 b3 b4 c1 c2 c3 c4 d1 d2 d3 d4
    IFS=.
    set -- $ip1; a1=$1 a2=$2 a3=$3 a4=$4
    set -- $m1;  b1=$1 b2=$2 b3=$3 b4=$4
    set -- $ip2; c1=$1 c2=$2 c3=$3 c4=$4
    set -- $m2;  d1=$1 d2=$2 d3=$3 d4=$4
    IFS="$old_ifs"
    [ -n "$a4" ] && [ -n "$b4" ] && [ -n "$c4" ] && [ -n "$d4" ] || return 1
    [ $((a1 & b1 & d1)) -eq $((c1 & b1 & d1)) ] &&
    [ $((a2 & b2 & d2)) -eq $((c2 & b2 & d2)) ] &&
    [ $((a3 & b3 & d3)) -eq $((c3 & b3 & d3)) ] &&
    [ $((a4 & b4 & d4)) -eq $((c4 & b4 & d4)) ]
}

# Pick the first /24 prefix that does not overlap the given LAN (optional) or any active non-gadget0 IPv4 interface
pick_gadget_prefix() {
    local lan_ip="${1:-}" lan_mask="${2:-255.255.255.0}" pfx hit iface info ip mask
    for pfx in 192.168.7 192.168.250 172.31.254 10.254.7; do
        hit=0
        if [ -n "$lan_ip" ] && subnets_overlap "${pfx}.1" "255.255.255.0" "$lan_ip" "$lan_mask"; then
            hit=1
        fi
        if [ $hit -eq 0 ] && [ -d /sys/class/net ]; then
            for iface in /sys/class/net/*; do
                iface="${iface##*/}"
                [ "$iface" = "lo" ] || [ "$iface" = "gadget0" ] || [ "$iface" = "usb0" ] && continue
                info=$(ifconfig "$iface" 2>/dev/null) || continue
                ip=$(printf '%s\n' "$info" | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | sed -n 1p)
                mask=$(printf '%s\n' "$info" | sed -n 's/.*Mask:\([0-9.]*\).*/\1/p' | sed -n 1p)
                [ -n "$ip" ] || continue
                if subnets_overlap "${pfx}.1" "255.255.255.0" "$ip" "${mask:-255.255.255.0}"; then
                    hit=1
                    break
                fi
            done
        fi
        if [ $hit -eq 0 ]; then
            echo "$pfx"
            return 0
        fi
    done
    echo "192.168.250"
}

configure_gadget_net() {
    local pfx="$1"
    ifconfig gadget0 "${pfx}.1" netmask 255.255.255.0 up || return 1
    printf 'start %s.2\nend %s.2\ninterface gadget0\nlease_file /tmp/udhcpd.leases\npidfile /var/run/udhcpd.gadget0.pid\noption subnet 255.255.255.0\n' "$pfx" "$pfx" > /tmp/udhcpd.conf
    touch /tmp/udhcpd.leases
    kill "$(cat /var/run/udhcpd.gadget0.pid 2>/dev/null)" 2>/dev/null || true
    udhcpd /tmp/udhcpd.conf
}

case "$1" in
start)
    echo gadget > $ROLE 2>/dev/null || echo "usb_gadget: cannot set the USB role to gadget" >&2
    sh "$0" up || exit 1
    i=0
    while [ ! -e /sys/class/net/usb0 ] && [ ! -e /sys/class/net/gadget0 ] && [ $i -lt 15 ]; do sleep 0.2; i=$((i + 1)); done
    [ -e /sys/class/net/usb0 ] && ip link set usb0 name gadget0
    pfx=$(pick_gadget_prefix)
    [ "$pfx" != "192.168.7" ] && echo "usb_gadget: 192.168.7.0/24 conflicts with LAN, using ${pfx}.1/24" >&2
    configure_gadget_net "$pfx" || exit 1
    for u in ${HUB_UTIL:-} /usr/lib/kernel6/bin/hub_util /data/harmony/bin/hub_util; do
        [ -x $u ] || continue
        kill "$(cat /var/run/usbhid.pid 2>/dev/null)" 2>/dev/null
        $u usbhid > /tmp/usbhid.log 2>&1 &
        echo $! > /var/run/usbhid.pid
        break
    done
    echo device > /tmp/harmony_usb_port_mode
    ;;
avoid-conflict)
    lan_ip="$2"
    lan_mask="${3:-255.255.255.0}"
    [ -n "$lan_ip" ] && [ -e /sys/class/net/gadget0 ] || exit 0
    ginfo=$(ifconfig gadget0 2>/dev/null) || exit 0
    gip=$(printf '%s\n' "$ginfo" | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p' | sed -n 1p)
    gmask=$(printf '%s\n' "$ginfo" | sed -n 's/.*Mask:\([0-9.]*\).*/\1/p' | sed -n 1p)
    [ -n "$gip" ] || exit 0
    subnets_overlap "$gip" "${gmask:-255.255.255.0}" "$lan_ip" "$lan_mask" || exit 0
    pfx=$(pick_gadget_prefix "$lan_ip" "$lan_mask")
    [ "${pfx}.1" = "$gip" ] && exit 0
    echo "usb_gadget: gadget0 $gip overlaps ${lan_ip}/${lan_mask}, moving to ${pfx}.1/24" >&2
    configure_gadget_net "$pfx"
    ;;
stop)
    kill "$(cat /var/run/udhcpd.gadget0.pid 2>/dev/null)" "$(cat /var/run/usbhid.pid 2>/dev/null)" 2>/dev/null
    killall -9 hub_usbwifi 2>/dev/null || true
    sh "$0" down
    ;;
up)
    modprobe usb_f_hid && modprobe usb_f_ncm || exit 1
    grep -q ' /sys/kernel/config ' /proc/mounts || mount -t configfs none /sys/kernel/config || exit 1
    if [ ! -d $G ]; then
        mkdir -p $G && cd $G || exit 1
        echo 0x046d > idVendor
        echo 0xc129 > idProduct
        echo 0x1097 > bcdDevice
        echo 0x0200 > bcdUSB
        # composite with an NCM interface association
        echo 0xef > bDeviceClass
        echo 0x02 > bDeviceSubClass
        echo 0x01 > bDeviceProtocol
        mkdir -p strings/0x409
        echo Logitech > strings/0x409/manufacturer
        echo "Harmony Hub" > strings/0x409/product

        mkdir -p functions/hid.wifi
        echo 0 > functions/hid.wifi/protocol
        echo 0 > functions/hid.wifi/subclass
        echo 64 > functions/hid.wifi/report_length
        # vendor page FF00, 64-byte input report and 64-byte output report, no report ids
        printf '\006\000\377\011\001\241\001\025\000\046\377\000\165\010\225\100\011\001\201\002\225\100\011\001\221\002\300' \
            > functions/hid.wifi/report_desc

        mkdir -p functions/ncm.net
        # fixed addresses (from the Wi-Fi MAC, locally administered), so the PC keeps one
        # network adapter for the Hub
        # (kept in /tmp when WIFI_DISABLED=1 unloaded the driver of ath0)
        mac=$(cat /sys/class/net/ath0/address 2>/dev/null || cat /tmp/harmony_ath0_mac 2>/dev/null)
        if [ -n "$mac" ]; then
            rest=${mac#??}
            echo "02$rest" > functions/ncm.net/dev_addr
            echo "06$rest" > functions/ncm.net/host_addr
        fi

        mkdir -p configs/c.1/strings/0x409
        echo 500 > configs/c.1/MaxPower
        echo 0x80 > configs/c.1/bmAttributes
        ln -s functions/hid.wifi configs/c.1/
        ln -s functions/ncm.net configs/c.1/
    fi
    echo $UDC > $G/UDC
    ;;
down)
    [ -d $G ] || exit 0
    echo "" > $G/UDC 2>/dev/null
    # configfs: links, then configs, functions and strings, then the gadget
    rm -f $G/configs/c.1/hid.wifi $G/configs/c.1/ncm.net
    rmdir $G/configs/c.1/strings/0x409 $G/configs/c.1 $G/functions/hid.wifi $G/functions/ncm.net \
        $G/strings/0x409 $G 2>/dev/null
    rmmod usb_f_ncm usb_f_hid u_ether libcomposite 2>/dev/null || true
    ;;
*)
    echo "usage: $0 start|stop|up|down" >&2
    exit 2
    ;;
esac
