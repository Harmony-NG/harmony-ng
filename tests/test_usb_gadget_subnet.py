#!/usr/bin/env python3
"""Tests for build/kernel6/usb_gadget.sh subnet conflict avoidance (#1496)."""

from __future__ import annotations

import pathlib
import stat
import subprocess
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = REPO / "build" / "kernel6" / "usb_gadget.sh"


class UsbGadgetSubnetTests(unittest.TestCase):
    def _run_avoid(self, gadget_ip: str, lan_ip: str, lan_mask: str = "255.255.255.0",
                   other_ifaces: dict[str, tuple[str, str]] | None = None) -> tuple[str, str]:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            net_dir = root / "sys_net"
            (net_dir / "gadget0").mkdir(parents=True)
            ifaces = {"gadget0": (gadget_ip, "255.255.255.0")}
            for k, v in (other_ifaces or {}).items():
                (net_dir / k).mkdir(parents=True)
                ifaces[k] = v

            bin_dir = root / "bin"
            bin_dir.mkdir()
            calls = root / "calls.log"
            conf = root / "udhcpd.conf"
            state = root / "ifaces"
            state.write_text("\n".join(f"{k} {ip} {m}" for k, (ip, m) in ifaces.items()) + "\n")

            ifconfig = bin_dir / "ifconfig"
            ifconfig.write_text(
                f"""#!/bin/sh
if [ "$#" -eq 1 ]; then
    awk -v i="$1" '$1==i {{printf "          inet addr:%s  Mask:%s\\n", $2, $3}}' "{state}"
    exit 0
fi
echo "ifconfig $*" >> "{calls}"
"""
            )
            ifconfig.chmod(ifconfig.stat().st_mode | stat.S_IXUSR)

            for name in ("udhcpd", "kill"):
                stub = bin_dir / name
                stub.write_text(f'#!/bin/sh\necho "{name} $*" >> "{calls}"\nexit 0\n')
                stub.chmod(stub.stat().st_mode | stat.S_IXUSR)

            script = root / "usb_gadget.sh"
            text = SCRIPT.read_text()
            text = text.replace("/sys/class/net", str(net_dir))
            text = text.replace("/tmp/udhcpd.conf", str(conf))
            text = text.replace("/tmp/udhcpd.leases", str(root / "udhcpd.leases"))
            text = text.replace("/var/run/udhcpd.gadget0.pid", str(root / "udhcpd.pid"))
            script.write_text(text)

            r = subprocess.run(
                ["sh", str(script), "avoid-conflict", lan_ip, lan_mask],
                env={"PATH": f"{bin_dir}:/usr/bin:/bin"},
                capture_output=True,
                text=True,
            )
            self.assertEqual(r.returncode, 0, msg=r.stderr)
            return calls.read_text() if calls.exists() else "", conf.read_text() if conf.exists() else ""

    def test_no_overlap_leaves_gadget0_alone(self):
        calls, conf = self._run_avoid("192.168.7.1", "192.168.1.50", "255.255.255.0")
        self.assertEqual(calls, "")
        self.assertEqual(conf, "")

    def test_overlap_192_168_7_moves_to_192_168_250(self):
        calls, conf = self._run_avoid("192.168.7.1", "192.168.7.42", "255.255.255.0")
        self.assertIn("ifconfig gadget0 192.168.250.1 netmask 255.255.255.0 up", calls)
        self.assertIn("start 192.168.250.2", conf)
        self.assertIn("end 192.168.250.2", conf)

    def test_overlap_wider_mask_skips_conflicting_fallback(self):
        calls, conf = self._run_avoid("192.168.7.1", "192.168.10.5", "255.255.0.0")
        self.assertIn("ifconfig gadget0 172.31.254.1 netmask 255.255.255.0 up", calls)
        self.assertIn("start 172.31.254.2", conf)

    def test_udhcpc_calls_avoid_conflict_before_default_route(self):
        text = (REPO / "build" / "kernel6" / "udhcpc.sh").read_text()
        self.assertLess(text.index("avoid-conflict"), text.index("route add default gw"))


if __name__ == "__main__":
    unittest.main()
