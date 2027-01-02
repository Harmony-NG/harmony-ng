#!/usr/bin/env python3
"""bt_pskeys.sh gives the Bluetooth chip the address derived from the Wi-Fi MAC, also when Wi-Fi is
turned off (WIFI_DISABLED=1): the driver is unloaded and ath0 is gone, so the MAC that
network_manager.sh kept in /tmp/harmony_ath0_mac is used. Without it, the chip would start with
another address and every paired host would lose the Hub.
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "payload" / "scripts" / "bt_pskeys.sh"


class BtPskeysMac(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        for d in ("tmp", "sys/class/net", "data/harmony/bin", "lib/firmware", "stub"):
            (self.root / d).mkdir(parents=True)
        (self.root / "lib/firmware/csr8811-a06.psr").write_text("&0x01fe = 0x6590\n")
        self.stub("bccmd", 'case "$*" in *buildname*) echo "csr8811 A06" ;; esac; exit 0')
        self.stub("killall", "exit 1")
        self.stub("sleep", f"echo $1 >> {self.root}/sleeps")
        hub_btstack = self.root / "data/harmony/bin/hub_btstack"
        hub_btstack.write_text("#!/bin/sh\nexit 0\n")
        hub_btstack.chmod(0o755)
        text = SCRIPT.read_text()
        for path in ("/tmp/", "/sys/class/net/", "/data/harmony/", "/lib/firmware/"):
            text = text.replace(path, f"{self.root}{path}")
        self.script = self.root / "bt_pskeys.sh"
        self.script.write_text(text)

    def stub(self, name, body):
        path = self.root / "stub" / name
        path.write_text(f"#!/bin/sh\n{body}\n")
        path.chmod(0o755)

    def run_script(self):
        res = subprocess.run(["sh", str(self.script)], capture_output=True, text=True, timeout=30,
                             env=dict(os.environ, PATH=f"{self.root}/stub:/usr/bin:/bin"))
        self.assertEqual(res.returncode, 0, res.stderr)
        sleeps = self.root / "sleeps"
        return (self.root / "tmp/pskeys.psr").read_text(), len(sleeps.read_text().split()) if sleeps.exists() else 0

    def test_address_from_ath0(self):
        (self.root / "sys/class/net/ath0").mkdir()
        (self.root / "sys/class/net/ath0/address").write_text("00:04:20:aa:bb:cc\n")
        keys, _ = self.run_script()
        self.assertIn("&0x0001 = 0xaa 0xbbcc 0x20 0x0004", keys)

    def test_address_kept_when_the_wifi_driver_is_unloaded(self):
        (self.root / "tmp/harmony_ath0_mac").write_text("00:04:20:aa:bb:cc\n")
        keys, sleeps = self.run_script()
        self.assertIn("&0x0001 = 0xaa 0xbbcc 0x20 0x0004", keys)
        self.assertEqual(sleeps, 1, "no wait for an ath0 that does not come back, only the one after psload")


if __name__ == "__main__":
    unittest.main()
