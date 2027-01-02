#!/bin/sh
# /cache/kernel6/udhcpc.sh: lease script for BusyBox udhcpc (address, default route, DNS).
case "$1" in
    deconfig)
        ifconfig "$interface" 0.0.0.0
        rm -f "/tmp/udhcpc.${interface}.mask" 2>/dev/null || true
        ;;
    bound|renew)
        if [ "$interface" != "gadget0" ]; then
            for _ug in /usr/lib/kernel6/usb_gadget.sh /cache/kernel6/usb_gadget.sh; do
                [ -f "$_ug" ] && { sh "$_ug" avoid-conflict "$ip" "${subnet:-255.255.255.0}"; break; }
            done
        fi
        ifconfig "$interface" "$ip" netmask "${subnet:-255.255.255.0}" up
        echo "${subnet:-255.255.255.0}" > "/tmp/udhcpc.${interface}.mask" 2>/dev/null || true
        if [ -n "$router" ]; then
            while route del default dev "$interface" 2>/dev/null; do :; done
            for r in $router; do
                route add default gw "$r" dev "$interface"
            done
        fi
        # /etc/resolv.conf is on flash (the stock writable layer): rewrite it only on a change
        if [ -n "$dns" ]; then
            : > /tmp/resolv.conf
            for d in $dns; do
                echo "nameserver $d" >> /tmp/resolv.conf
            done
            cmp -s /tmp/resolv.conf /etc/resolv.conf || cp /tmp/resolv.conf /etc/resolv.conf
        fi
        echo "udhcpc: $interface $ip"
        ;;
esac
exit 0
