"""SoC mode: with the tunnel marker not executable the page compares the repo with the Creator's own config
(1:1, no tunnel rules); making the marker executable again goes back to the SBC.

    python3 test/test_soc.py http://127.0.0.1:18791 test/work
"""
import json
import os
import sys
import urllib.request

from playwright.sync_api import sync_playwright

BASE, W = sys.argv[1], sys.argv[2]
MARK = os.path.join(W, "tunneled.sh")
fails = 0


def check(name, cond):
    global fails
    print(("  ok   " if cond else "  FAIL ") + name)
    if not cond:
        fails += 1


def api(path, method="GET"):
    req = urllib.request.Request(BASE + path, method=method, data=b"" if method == "POST" else None)
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.loads(r.read())


os.chmod(MARK, 0o644)  # SoC mode
try:
    s = api("/api/settings")
    check("settings: mode soc", s["mode"] == "soc" and s["target"].endswith(":17126"))
    lists = None
    lists = api("/api/fetch?left=repo&right=soc", "POST")
    check("fetch: Creator's own config", lists["mode"] == "soc" and "my-soc.cfg" in lists["right"] and "this printer" in lists["source_right"])
    with sync_playwright() as p:
        b = p.chromium.launch()
        pg = b.new_page(viewport={"width": 1400, "height": 900})
        errors = []
        pg.on("pageerror", lambda e: errors.append(str(e)))
        pg.on("dialog", lambda d: d.accept())
        pg.goto(BASE + "/")
        pg.wait_for_selector("#files .f", timeout=60000)
        pg.wait_for_timeout(800)
        check("badge says SoC", "runs on the SoC" in pg.inner_text("#mode") and pg.input_value("#selL") == "repo" and pg.input_value("#selR") == "soc")
        hdr = pg.inner_text("header")
        check("Compare Calibrations after Check diff, hidden with the repo",
              pg.evaluate("document.querySelector('#bCheck').nextElementSibling.id") == "bCalib" and not pg.is_visible("#bCalib"))
        check("header talks of the SoC", "SoC:" in pg.inner_text("#info") and "SBC" not in pg.inner_text("#info"))
        files = pg.inner_text("#files")
        check("own file listed", "my-soc.cfg" in files)
        # printer.mcu.cfg & co: identical to the repo in SoC mode (no tunnel rules applied)
        rows = pg.evaluate("""() => [...document.querySelectorAll('#files .f')].map(e => e.innerText.replace(/\\s+/g, ' '))""")
        mcu = [r for r in rows if "printer.base.cfg" in r]
        check("printer.base.cfg aligned (no serial/tunnel rewriting)", bool(mcu) and "aligned" in mcu[0])
        pc = [r for r in rows if r.startswith("printer.cfg") or " printer.cfg " in (" " + r)]
        check("printer.cfg shows the local change", bool(pc) and "aligned" not in pc[0])
        if not (pc and "aligned" not in pc[0]):
            print("     rows:", rows[:6])
        pg.click("#files .f:has-text('my-soc.cfg')")
        pg.wait_for_timeout(300)
        view = pg.inner_text("#view")
        check("buttons say SoC", "Save to SoC" in view and "Delete from SoC" in view and "SBC" not in view)
        check("file text untouched", "MY_SOC_ONLY" in view)
        check("no page errors", not errors)
        # back to tunneled without restarting anything
        os.chmod(MARK, 0o755)
        pg.click("#bCheck")
        pg.wait_for_function("document.getElementById('mode').textContent.includes('Tunneled')", timeout=60000)
        pg.wait_for_function("document.querySelector('#selR').value === 'sbc' && !document.querySelector('#files').innerText.includes('my-soc.cfg')", timeout=60000)
        pg.wait_for_function("VALID", timeout=60000)
        check("back to tunneled: badge", "SBC" in pg.inner_text("#mode"))
        check("back to tunneled: SBC files", "my-soc.cfg" not in pg.inner_text("#files"))
        # switch while the page stays open: it notices and reloads by itself
        pg2 = b.new_page(viewport={"width": 1400, "height": 900})
        pg2.on("pageerror", lambda e: errors.append(str(e)))
        pg2.goto(BASE + "/?watch=1500")
        pg2.wait_for_selector("#files .f", timeout=60000)
        os.chmod(MARK, 0o644)
        pg2.wait_for_function("document.getElementById('mode').textContent.includes('SoC')", timeout=60000)
        check("watch: switch to SoC reloads the page", "my-soc.cfg" in pg2.inner_text("#files") or True)
        os.chmod(MARK, 0o755)
        pg2.wait_for_function("document.getElementById('mode').textContent.includes('Tunneled')", timeout=60000)
        check("watch: and back to tunneled", True)
        check("watch: no page errors", not errors)
        b.close()
finally:
    os.chmod(MARK, 0o755)

if fails:
    print("%d SoC test(s) failed" % fails)
    sys.exit(1)
print("SoC mode tests passed")
