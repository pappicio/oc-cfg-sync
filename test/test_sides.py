"""The two sides: SoC <-> SBC in tunneled mode (the Moonraker of the printer is off: its files are
read and written directly), the rules read backwards, calibrations, copy of a whole file, cleaning of backups and .conflict files.

    python3 test/test_sides.py http://127.0.0.1:18791 test/work
"""
import json
import os
import sys
import urllib.error
import urllib.request

from playwright.sync_api import sync_playwright

BASE, W = sys.argv[1], sys.argv[2]
SBC, SOC = os.path.join(W, "sbcroot"), os.path.join(W, "socbase/klipper/config")
fails = 0


def check(name, cond, more=""):
    global fails
    print(("  ok   " if cond else "  FAIL ") + name + ("" if cond else "   " + str(more)))
    fails += not cond


def api(path, data=None):
    try:
        with urllib.request.urlopen(urllib.request.Request(BASE + path, data=data), timeout=120) as r:
            b = r.read()
            return r.status, json.loads(b) if b[:1] == b"{" else b
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def read(root, rel):
    with open(os.path.join(root, rel)) as f:
        return f.read()


def write(root, rel, text):
    with open(os.path.join(root, rel), "w") as f:
        f.write(text)


SAVE = """
#*# <---------------------- SAVE_CONFIG ---------------------->
#*# DO NOT EDIT THIS BLOCK OR BELOW. The contents are auto-generated.
#*#
"""
CAL_SOC = SAVE + """#*# [extruder]
#*# control = pid
#*# pid_kp = 11.1
#*#
#*# [bed_mesh default]
#*# version = 1
#*# points =
#*# \t  0.1, 0.2
#*# \t  0.3, 0.4
"""
CAL_SBC = SAVE + """#*# [extruder]
#*# control = pid
#*# pid_kp = 22.2
#*#
#*# [probe]
#*# z_offset = 1.5
"""
body = lambda t: t.split("\n#*# <--")[0].rstrip("\n") + "\n"
p_sbc, p_soc = read(SBC, "printer.cfg"), read(SOC, "printer.cfg")
write(SBC, "printer.cfg", body(p_sbc) + CAL_SBC)
write(SOC, "printer.cfg", body(p_soc) + CAL_SOC)
for root in (SBC, SOC):
    write(root, "printer.cfg.conflict", "<<<<<<<")
    write(root, "printer.macro.cfg.mine", "mine")
write(SBC, "rev.cfg", """[mcu]
serial: /dev/ttyGS0

[a]
path: ~/printer_data/config/x
other: $HOME/klipper/y
mine: /home/pi/moonraker-env/z
own: ~/klipper-extra/q

[gcode_shell_command g]
command: $HOME/klippy-env/bin/python $HOME/opencreator-tunnel/pi/moonraker/shaper_graph.py --klippy $HOME/klipper/klippy --out-dir ~/printer_data/config/o
""")
os.symlink(os.path.join(W, "sbcroot/rev.cfg"), os.path.join(SOC, "outside.cfg"))

c, j = api("/api/fetch?left=soc&right=sbc", b"")
check("SoC read from its folder", c == 200 and j["ok"] and "my-soc.cfg" in j["left"] and "this printer" in j["source_left"], j)
c, j = api("/api/fetch?left=sbc&right=soc&cached=1", b"")
check("inverted", c == 200 and "my-soc.cfg" in j["right"] and "printer.cfg.conflict" in j["leftovers"], j)
c, j = api("/api/save?side=soc&path=sub/n.cfg", b"[n]\n")
check("new file on the SoC", c == 200 and j["backup"] == "" and read(SOC, "sub/n.cfg") == "[n]\n", j)
c, j = api("/api/save?side=soc&path=sub/n.cfg", b"[m]\n")
check("backup on the SoC", c == 200 and read(SOC, j["backup"]) == "[n]\n" and read(SOC, "sub/n.cfg") == "[m]\n", j)
c, j = api("/api/save?side=soc&path=outside.cfg", b"x")
check("a link is never written", c == 403 and "[mcu]" in read(SBC, "rev.cfg"), j)
os.unlink(os.path.join(SOC, "outside.cfg"))
write(SOC, "sub/n.cfg", "[z]\n")
c, j = api("/api/save?side=soc&path=sub/n.cfg", b"x")
check("changed meanwhile on the SoC: refused", c == 409 and read(SOC, "sub/n.cfg") == "[z]\n", j)
check("path traversal refused", api("/api/save?side=soc&path=../x.cfg", b"x")[0] == 400 and api("/api/get?side=soc&path=../x")[0] == 400)
check("bad date refused", api("/api/clean?side=soc&what=backups&date=..", b"")[0] == 400)
os.unlink(os.path.join(SOC, "sub/n.cfg"))
api("/api/fetch?left=sbc&right=soc", b"")


def modal(pg, text, button):
    pg.wait_for_selector(".modal-bg >> text=" + text, timeout=60000)
    pg.locator(".modal-bg").last.locator(".mf button", has_text=button).first.click()


with sync_playwright() as p:
    b = p.chromium.launch()
    pg = b.new_page(viewport={"width": 1500, "height": 950})
    errors = []
    pg.on("pageerror", lambda e: errors.append(str(e)))
    pg.goto(BASE + "/")
    pg.wait_for_selector("#files .f", timeout=60000)
    check("starts from the repo to the SBC, no inversion", pg.input_value("#selL") == "repo" and pg.input_value("#selR") == "sbc" and pg.is_disabled("#bSwap"))
    pg.click('#files .f[data-rel="printer.cfg"]')
    check("repo: calibrations not compared", "compared only between SoC and SBC" in pg.inner_text("#view") and pg.locator("[data-cal]").count() == 0)

    def ready():
        pg.wait_for_function("document.querySelector('#busy').style.display !== 'flex' && VALID", timeout=60000)

    pg.select_option("#selL", "soc")
    ready()
    check("choice of the left side", pg.input_value("#selL") == "soc" and pg.input_value("#selR") == "sbc" and pg.evaluate("DIR") == "fwd" and "my-soc.cfg" in pg.inner_text("#files"))
    pg.click("#bCalib"); pg.wait_for_timeout(300)
    check("Compare Calibrations opens printer.cfg there", pg.evaluate("CUR") == "printer.cfg" and pg.evaluate("(() => { const r = document.querySelector('#calib').getBoundingClientRect(); return r.top > 0 && r.bottom < innerHeight; })()"))
    view = pg.inner_text("#view")
    check("calibrations by section", "Calibrations (SAVE_CONFIG)" in view and pg.locator('[data-cal="copy"]').count() == 2 and pg.locator('[data-cal="del"]').count() == 1, view)
    check("no token left in the page", "@L@" not in pg.inner_text("body") and "@R@" not in pg.inner_text("body"))
    pg.locator("tr", has_text="bed_mesh default").locator('[data-cal="copy"]').click()
    modal(pg, "Copy calibrations: SoC", "Copy")
    pg.screenshot(path=os.path.join(W, "shot_sides.png"))
    pg.click("#bSave"); modal(pg, "Save printer.cfg to the SBC", "Save to SBC"); modal(pg, "a SAVE_CONFIG before the restart", "OK")
    now = read(SBC, "printer.cfg")
    check("one calibration copied, the others kept", now == body(p_sbc) + CAL_SBC + "#*#\n" + CAL_SOC[CAL_SOC.index("#*# [bed_mesh"):], now[-600:])

    pg.click("#bSwap"); ready()
    check("inverted: SBC -> SoC, same file open", pg.input_value("#selL") == "sbc" and pg.input_value("#selR") == "soc" and pg.evaluate("[DIR, CUR].join()") == "rev,printer.cfg")
    x = pg.evaluate("""() => { SERIALS = null; const p = parseCfg(FILES['rev.cfg'].left); return p.secs.map(s => keepOut(xform(core(s), s.key))); }""")
    check("backwards: serial of the SoC", x[0] == ["[mcu]", "serial: /dev/ttyS2"], x[0])
    check("backwards: paths", x[1] == ["[a]", "path: /usr/data/opencreator/klipper/config/x", "other: /usr/data/opencreator/klipper/klipper/y", "mine: /usr/prog/moonraker/moonraker-env/z", "# (SBC only, set by hand) own: ~/klipper-extra/q"], x[1])
    check("backwards: command", x[2][1] == "command: /usr/data/opencreator/klipper/klippy-env/bin/python /usr/data/opencreator/moonraker/shaper_graph.py --out-dir /usr/data/opencreator/klipper/config/o", x[2])
    base = pg.evaluate("analyze('printer.base.cfg').rows.map(r => [r.key, r.st])")
    st = dict(base)
    check("backwards: MCUs and beeper are equivalent", st["mcu"] == "tunnel" and st["creator5_remote_beeper"] == "pair", base)
    # the same comparison gives the same differences in both ways
    flip = {"add": "sbconly", "sbconly": "add", "soconly": "sbcrule", "sbcrule": "soconly"}
    rev = pg.evaluate("Object.keys(FILES).filter(r => FILES[r].left != null && FILES[r].work != null && r !== 'my-printer.cfg').map(r => [r, analyze(r).rows.map(x => x.st).sort()])")
    pg.click("#bSwap"); ready()
    fwd = dict(pg.evaluate("Object.keys(FILES).filter(r => FILES[r].left != null && FILES[r].work != null && r !== 'my-printer.cfg').map(r => [r, analyze(r).rows.map(x => x.st).sort()])"))
    odd = [(r, a, fwd[r]) for r, a in rev if sorted(flip.get(k, k) for k in a if k != "same") != [k for k in fwd[r] if k != "same"]]
    check("both ways agree", not odd, odd)

    # copy of a whole file, the other way round: SBC -> SoC, with the calibrations
    pg.click('#files .f[data-rel="printer.cfg"]')
    pg.click("#bBack")
    pg.wait_for_selector(".modal-bg #wCal", timeout=60000)
    check("copy file to the left: sides inverted", pg.input_value("#selR") == "soc")
    pg.check("#wCal"); modal(pg, "Copy printer.cfg: SBC", "Copy")
    pg.click("#bSave"); modal(pg, "Save printer.cfg to the SoC", "Save to SoC"); modal(pg, "The SoC is not running Klipper now", "OK")
    soc = read(SOC, "printer.cfg")
    check("calibrations of the SBC on the SoC", "pid_kp = 22.2" in soc and "z_offset = 1.5" in soc and soc.count("SAVE_CONFIG --") == 1)
    check("what is only on the SoC stays", "LOCAL_ON_CREATOR" in soc)
    left = pg.evaluate("analyze('printer.cfg').rows.filter(r => ['diff', 'add', 'comments'].includes(r.st)).map(r => r.key).concat(calibRows('printer.cfg').filter(r => r.st === 'diff' || r.st === 'add').map(r => r.key))")
    check("nothing left to copy", left == [], left)
    check("no path of the SBC on the SoC", "$HOME" not in soc and "~/" not in soc.split("#*#")[0].replace("# (SBC only, set by hand)", ""))

    # restart: only the machine on the right that runs Klipper
    pg.click("#bRestart"); modal(pg, "Klipper runs on the SBC now", "OK")
    # cleaning
    pg.click("#bBackups"); pg.wait_for_selector(".modal-bg >> text=Backups on the SoC")
    pg.screenshot(path=os.path.join(W, "shot_backups.png"))
    pg.click('[data-bc="conflict"]'); modal(pg, "Delete the .conflict files", "Cancel")
    check("Cancel deletes nothing", os.path.exists(os.path.join(SOC, "printer.cfg.conflict")))
    pg.wait_for_selector('[data-bc="conflict"]'); pg.click('[data-bc="conflict"]'); modal(pg, "Delete the .conflict files", "Delete")
    pg.wait_for_selector('[data-bc="mine"]'); pg.wait_for_function("!document.querySelector('[data-bc=conflict]')")
    check(".conflict deleted, .mine kept, other machine untouched", not os.path.exists(os.path.join(SOC, "printer.cfg.conflict"))
          and os.path.exists(os.path.join(SOC, "printer.macro.cfg.mine")) and os.path.exists(os.path.join(SBC, "printer.cfg.conflict")))
    n = len(os.listdir(os.path.join(SOC, "oc-cfg-sync-backup")))
    pg.locator('[data-bc="date"]').first.click(); modal(pg, "Delete a backup", "Delete")
    pg.wait_for_timeout(1500)
    check("one date deleted", n >= 2 and len(os.listdir(os.path.join(SOC, "oc-cfg-sync-backup"))) == n - 1, n)
    pg.click('[data-bc="all"]'); modal(pg, "Delete the backups", "Delete")
    pg.wait_for_selector(".modal-bg >> text=No backups")
    check("all the backups deleted, only there", not os.path.exists(os.path.join(SOC, "oc-cfg-sync-backup")) and os.path.isdir(os.path.join(SBC, "oc-cfg-sync-backup")))
    pg.locator(".modal-bg .mf button").last.click()
    # after a restart that works, the backups can go
    pg.click("#bSwap"); ready()
    pg.click("#bRestart"); pg.wait_for_selector(".modal-bg >> text=Printer state"); pg.locator(".modal-bg .mf button").last.click()
    modal(pg, "If everything works you can delete them", "Backups...")
    pg.click('[data-bc="all"]'); modal(pg, "Delete the backups", "Delete"); pg.wait_for_selector(".modal-bg >> text=No backups")
    check("SBC: all the backups deleted through Moonraker", not os.path.exists(os.path.join(SBC, "oc-cfg-sync-backup")))
    pg.reload(); pg.wait_for_selector("#files .f"); check("F5 keeps the sides", pg.input_value("#selL") == "soc")
    check("no page errors", not errors, errors)
    b.close()

if fails:
    print("%d side test(s) failed" % fails)
    sys.exit(1)
print("side tests passed")
