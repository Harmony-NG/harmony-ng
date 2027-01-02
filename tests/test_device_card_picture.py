#!/usr/bin/env python3
"""A device's card picture (docs/API.md 1.8, 3.2, 3.3; capability device_card_picture), on hub_daemon_test
in dry run:

- POST /api/custom-icons with type "card" stores card_<id>.png, GET /api/custom-icons lists it with
  type "card", and the Hub serves it with Cache-Control: no-cache, as the other uploaded pictures;
- device-save: cardPicture is stored and shown in GET /api/inventory and GET /api/devices; left out it
  is kept; "" and null remove it, and the file when no other device names it, as a replaced picture;
  a name without card_, with a path, a space, another extension or 64 characters, or a number, is
  refused with 400 and changes nothing;
- a Home Assistant device takes cardPicture too (12.3: a save of one takes the Hub's own fields);
- a cardPicture that devices.json holds with a bad name is dropped when the file is loaded;
- DELETE /api/custom-icons?type=card&id=N removes card_N.png and not the older icon name N.png;
- device-delete removes the device's card picture, but not one another device still shows.
"""

import base64
import http.client
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hub_harness import SAMPLE_CONFIG, HubHarness  # noqa: E402

PORT = 9467
PNG = b"\x89PNG\r\n\x1a\n" + b"\0" * 64
failed = 0


def check(cond, name, detail=""):
    global failed
    if cond:
        print("  PASS %s" % name)
    else:
        failed += 1
        print("  FAIL %s %s" % (name, detail))


def devices():
    with open(os.path.join(SAMPLE_CONFIG, "devices.json")) as f:
        sample = json.load(f)["devices"]
    return sample + [
        {"id": "50", "name": "Card TV", "type": "Television", "commands": []},
        {"id": "51", "name": "Card Box", "type": "MediaPlayer", "commands": []},
        {"id": "52", "name": "Shared Box", "type": "MediaPlayer", "commands": [], "cardPicture": "card_51.png"},
        {"id": "53", "name": "Bad Card", "type": "MediaPlayer", "commands": [], "cardPicture": "../x.png"},
        {"id": "54", "name": "Lights", "type": "HomeAssistant", "ha": {"key": "light.salon", "exported": True},
         "commands": [{"id": "h1", "name": "On", "ha": {"key": "on", "exported": True}}]},
    ]


def main():
    print("[-] A device's card picture: upload, device-save, device-delete")
    log = tempfile.NamedTemporaryFile(prefix="card_picture_", suffix=".log", delete=False).name
    with HubHarness(port=PORT, log_path=log, extra_config_files={"devices.json": {"devices": devices()}},
                    extra_root_files={"harmony/custom_icons/.keep": ""}) as hub:
        custom = os.path.join(hub.data_dir, "custom_icons")

        def dev(did, path="/api/inventory"):
            st, inv = hub.http_get(path)
            for d in inv.get("devices", []) if isinstance(inv, dict) else []:
                if str(d.get("id")) == did:
                    return d
            return None

        def save(did, **fields):
            body = {"deviceId": did}
            body.update(fields)
            return hub.http_post("/api/device-save", body)

        def upload(did):
            return hub.http_post("/api/custom-icons", {
                "type": "card", "id": did, "image_base64": "data:image/png;base64," + base64.b64encode(PNG).decode()})

        st, status = hub.http_get("/api/status")
        check("device_card_picture" in (status.get("capabilities", []) if isinstance(status, dict) else []),
              "the capability device_card_picture is announced", status)

        # upload
        st, r = upload("50")
        check(st == 200 and r.get("filename") == "card_50.png" and os.path.exists(os.path.join(custom, "card_50.png")),
              "an upload of type card is stored as card_<id>.png", (st, r))
        st, lst = hub.http_get("/api/custom-icons")
        entry = [e for e in lst if e.get("filename") == "card_50.png"] if isinstance(lst, list) else []
        check(entry and entry[0].get("type") == "card" and entry[0].get("id") == "50",
              "GET /api/custom-icons lists it with type card", lst)
        conn = http.client.HTTPConnection(hub.host, hub.port, timeout=10)
        conn.request("GET", "/assets/icons/card_50.png")
        resp = conn.getresponse()
        body = resp.read()
        cache = resp.getheader("Cache-Control") or ""
        conn.close()
        check(resp.status == 200 and body == PNG and "no-cache" in cache and "immutable" not in cache,
              "the Hub serves it with Cache-Control: no-cache", (resp.status, cache, len(body)))

        # device-save
        st, r = save("50", cardPicture="card_50.png")
        check(st == 200 and (dev("50") or {}).get("cardPicture") == "card_50.png",
              "device-save stores cardPicture, GET /api/inventory shows it", (st, r, dev("50")))
        check((dev("50", "/api/devices") or {}).get("cardPicture") == "card_50.png", "GET /api/devices shows it")
        st, r = save("50", name="Card TV 2")
        check(st == 200 and (dev("50") or {}).get("cardPicture") == "card_50.png",
              "a save without cardPicture keeps it", (st, r, dev("50")))
        for bad in ("../card_50.png", "card 50.png", "card_50.jpg", "card_" + "c" * 55 + ".png", "card_.png",
                    "custom_tv.png", "device_50.png", 7):
            st, r = save("50", cardPicture=bad)
            check(st == 400 and (dev("50") or {}).get("cardPicture") == "card_50.png",
                  "%r is refused with 400, the stored one stays" % (bad,), (st, r))
        st, r = save("50", cardPicture="")
        check(st == 200 and "cardPicture" not in (dev("50") or {}), "\"\" removes it", (st, r, dev("50")))
        check(not os.path.exists(os.path.join(custom, "card_50.png")),
              "the picture no device names any more is deleted", os.listdir(custom))
        upload("50")
        save("50", cardPicture="card_50.png")
        st, r = save("50", cardPicture=None)
        check(st == 200 and "cardPicture" not in (dev("50") or {}), "null removes it", (st, r, dev("50")))
        upload("50")
        save("50", cardPicture="card_50.png")
        upload("50b")
        st, r = save("50", cardPicture="card_50b.png")
        check(st == 200 and not os.path.exists(os.path.join(custom, "card_50.png")),
              "a replaced picture is deleted", (st, r, os.listdir(custom)))
        save("51", cardPicture="card_50b.png")
        save("50", cardPicture=None)
        check(os.path.exists(os.path.join(custom, "card_50b.png")),
              "a picture another device still names stays", os.listdir(custom))
        save("51", cardPicture=None)
        check(not os.path.exists(os.path.join(custom, "card_50b.png")), "and goes when the last one lets it go")

        check((dev("52") or {}).get("cardPicture") == "card_51.png", "a stored valid name is loaded", dev("52"))
        check("cardPicture" not in (dev("53") or {}), "a stored bad name is dropped on load", dev("53"))

        # a Home Assistant device
        st, r = save("54", cardPicture="card_54.png")
        check(st == 200 and (dev("54") or {}).get("cardPicture") == "card_54.png",
              "a Home Assistant device takes cardPicture", (st, r, dev("54")))
        st, r = save("54", cardPicture="../x.png")
        check(st == 400 and (dev("54") or {}).get("cardPicture") == "card_54.png",
              "and refuses a bad name with 400", (st, r))
        st, r = save("54", cardPicture=None)
        check(st == 200 and "cardPicture" not in (dev("54") or {}), "null removes it there too", (st, r))

        # DELETE by type and id: a card picture has no older "<id>.png" name, which is another icon
        with open(os.path.join(custom, "60.png"), "wb") as f:
            f.write(PNG)
        upload("60")
        conn = http.client.HTTPConnection(hub.host, hub.port, timeout=10)
        conn.request("DELETE", "/api/custom-icons?type=card&id=60")
        st = conn.getresponse().status
        conn.close()
        check(st == 200 and not os.path.exists(os.path.join(custom, "card_60.png"))
              and os.path.exists(os.path.join(custom, "60.png")),
              "DELETE type=card removes card_60.png and leaves the icon 60.png", (st, os.listdir(custom)))
        os.unlink(os.path.join(custom, "60.png"))

        # device-delete
        upload("50")
        save("50", cardPicture="card_50.png")
        st, r = hub.http_post("/api/device-delete", {"deviceId": "50"})
        check(st == 200 and not os.path.exists(os.path.join(custom, "card_50.png")),
              "device-delete removes the device's card picture", (st, r))
        upload("51")
        save("51", cardPicture="card_51.png")
        st, r = hub.http_post("/api/device-delete", {"deviceId": "51"})
        check(st == 200 and os.path.exists(os.path.join(custom, "card_51.png")),
              "a card picture another device still shows stays", (st, r))
        st, r = hub.http_post("/api/device-delete", {"deviceId": "52"})
        check(st == 200 and not os.path.exists(os.path.join(custom, "card_51.png")),
              "and goes with the last device that shows it", (st, r))

    if failed:
        print("[-] test_device_card_picture: %d failed (log %s)" % (failed, log))
        sys.exit(1)
    os.unlink(log)
    print("[+] test_device_card_picture passed")


if __name__ == "__main__":
    main()
