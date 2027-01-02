#!/usr/bin/env python3
"""UI tests in headless Chrome (run by run_tests.sh)."""
import asyncio, json, os, re, sys
from playwright.async_api import async_playwright
BASE, W = sys.argv[1], sys.argv[2]
CHROME = next((p for p in ("/usr/bin/google-chrome", "/usr/bin/chromium", "/usr/bin/chromium-browser") if os.path.exists(p)), None)
fails = 0

def check(name, cond):
    global fails
    print(("  ok   " if cond else "  FAIL ") + name)
    fails += not cond

async def editing(pg):
    return await pg.eval_on_selector_all("#bcBody td[contenteditable]", "e => e.length")

async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(executable_path=CHROME, args=["--no-proxy-server"])
        pg = await b.new_page(viewport={"width": 1400, "height": 900})
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        await pg.goto(BASE + "/")
        await pg.click("#bCheck")
        await pg.wait_for_selector("#files .f", timeout=120000)
        files = [await f.get_attribute("data-rel") for f in await pg.query_selector_all("#files .f")]
        check("ignored files hidden", not any(x in files for x in ("grumpyscreen.cfg", "plugins/foo.cfg", "printer-20261201_120000.cfg")))
        check("hidden folders hidden", not any(x.startswith(".") or "/." in x for x in files))
        # ignore list from Settings
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_ign")
        val = await pg.input_value("#s_ign")
        check("settings shows ignore list", "grumpyscreen.cfg" in val)
        await pg.fill("#s_ign", val + "\nace/*")
        await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        files2 = [await f.get_attribute("data-rel") for f in await pg.query_selector_all("#files .f")]
        check("added pattern hides files", not any(x.startswith("ace/") for x in files2) and any(x.startswith("ace/") for x in files))
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_ign")
        await pg.click("#s_ignDef"); await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        files3 = [await f.get_attribute("data-rel") for f in await pg.query_selector_all("#files .f")]
        check("restore defaults shows them again", any(x.startswith("ace/") for x in files3))
        # path pairs from Settings
        line = "    M118 [MY_START SOC] Mesh: {X}  # MY_SOC"
        there = line.replace(" SOC]", " Tunneled]")
        check("SOC and Tunneled by default", await pg.evaluate("l => xform([l], '')[0]", line) == there)
        check("and back", await pg.evaluate("l => { const d = DIR; DIR = 'rev'; applyPaths(); const o = xform([l], '')[0]; DIR = d; applyPaths(); return o; }", there) == line)
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_paths")
        pv = await pg.input_value("#s_paths")
        check("settings shows path pairs", "/usr/prog/moonraker/moonraker-env=$HOME/moonraker-env" in pv)
        await pg.fill("#s_paths", pv + "\n/usr/data/opencreator/startup=$HOME/oc-startup\nC5_PRINT_START SOC=C5_PRINT_START TUNNELED\n100% a=50% b")
        await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        st = await pg.evaluate("fetch('api/settings').then(r=>r.json()).then(j=>j.paths)")
        check("added pair saved", "/usr/data/opencreator/startup=$HOME/oc-startup" in st)
        soc, sbc = "    M118 [C5_PRINT_START SOC] Mesh: {X} -> {y}", "    M118 [C5_PRINT_START TUNNELED] Mesh: {X} -> {y}"
        check("pair with a space, SoC to SBC", await pg.evaluate("l => xform([l], '')[0]", soc) == sbc)
        back = await pg.evaluate("l => { const d = DIR; DIR = 'rev'; applyPaths(); const o = xform([l], '')[0]; DIR = d; applyPaths(); return o; }", sbc)
        check("pair with a space, SBC to SoC", back == soc)
        check("pair with % kept", await pg.evaluate("pathList().some(x => x[0] === '100% a' && x[1] === '50% b')"))
        tr = await pg.evaluate("xform(['command: /usr/data/opencreator/startup/x.sh /usr/data/opencreator/klipper/klippy-env/bin/python'],'')[0]")
        check("pairs translate", tr == "command: $HOME/oc-startup/x.sh $HOME/klippy-env/bin/python")
        tr2 = await pg.evaluate("xform(['filename: /usr/data/opencreator/klipper/config/v.cfg'],'')[0]")
        check("config paths get ~ (Klipper does not expand $HOME)", tr2 == "filename: ~/printer_data/config/v.cfg")
        check("untranslated line not copyable", await pg.evaluate("untrans('command: /usr/data/other/x.sh') && !untrans('#command: /usr/data/x')"))
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_paths")
        await pg.fill("#s_paths", "/usr/data/x=~/x"); await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=not ~")
        check("tilde refused", True)
        await pg.click(".modal-bg >> nth=-1 >> .mf button")
        await pg.click("#s_pathsDef"); await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        st = await pg.evaluate("fetch('api/settings').then(r=>r.json()).then(j=>j.paths)")
        check("restore default pairs", st == "")
        check("the spaces in front are kept", await pg.evaluate("pathList().some(x => x[0] === ' SOC' && x[1] === ' Tunneled')"))
        # read-only list: different on purpose between SoC and SBC, shown but never copied
        await pg.click('#files .f[data-rel="printer.misc.cfg"]')
        row = pg.locator("table.sec tr", has_text="[gcode_macro _OC_FIRST_SETUP]")
        check("read-only macro: own dot, only View", await row.locator(".s-ro").count() == 1 and await row.locator("button").all_inner_texts() == ["View"])
        check("read-only is not pending", "1 read-only" in await pg.inner_text('#files .f[data-rel="printer.misc.cfg"]') and "different" not in await pg.inner_text('#files .f[data-rel="printer.misc.cfg"]'))
        await row.locator("button").click(); await pg.wait_for_selector("#bcBody tr.chg")
        check("read-only view: only Close", set(await pg.locator("#mergeBox button").all_inner_texts()) == {"Close"})
        await pg.dblclick("#bcBody tr.chg td.c.r >> nth=0"); check("read-only view: no editing", await editing(pg) == 0)
        await pg.click("#bcBody tr.chg td.c.l >> nth=0", button="right"); check("read-only view: no menu", await pg.locator("#ctx").count() == 0)
        await pg.locator("#mergeBox .foot button").click(); check("the button at the bottom closes it", await pg.locator("#mergeBox").count() == 0)
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_ro")
        check("settings show the read-only list", await pg.input_value("#s_ro") == "[gcode_macro _OC_FIRST_SETUP]")
        await pg.fill("#s_ro", "[gcode_macro _oc_first*]\nrespond type=command msg=\"action:prompt_text it's, 100% *\"")
        await pg.click(".modal-bg .mf button.primary"); await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        SETTINGS = "fetch('api/settings').then(r=>r.json()).then(j=>{SETTINGS=j;return readonlyList()})"
        check("spaces, quotes, commas survive the save", await pg.evaluate(SETTINGS) == ["[gcode_macro _oc_first*]", "respond type=command msg=\"action:prompt_text it's, 100% *\""])
        check("wildcard, any case", await pg.locator("table.sec tr", has_text="[gcode_macro _OC_FIRST_SETUP]").locator(".s-ro").count() == 1)
        T = """(a => { const keep = [RO, FILES['t.cfg']]; SETTINGS.readonly = packReadonly(a[0]); applyReadonly();
          FILES['t.cfg'] = { left: a[1], orig: a[2], work: a[2] }; const st = analyze('t.cfg').rows.map(r => r.st); delete FILES['t.cfg']; return st; })"""
        A, B = "[fan]\npin: PA1\nspeed: 1\n", "[fan]\npin: PB7\nspeed: 1\n"
        check("line: only that one differs", await pg.evaluate(T, [["pin: P*"], A, B]) == ["ro"])
        check("line: another one differs too", await pg.evaluate(T, [["pin: P*"], A, B.replace("1", "2")]) == ["diff"])
        check("a longer name is not caught", await pg.evaluate(T, [["[fan]"], A.replace("fan", "fan_x"), B.replace("fan", "fan_x")]) == ["diff"])
        r2 = await pg.evaluate("""() => { SETTINGS.readonly = packReadonly(['pin: P*']); applyReadonly();
          CUR = 't.cfg'; FILES['t.cfg'] = { left: '[fan]\\npin: PA1\\nspeed: 1\\n', orig: '[fan]\\npin: PB7\\nspeed: 2\\n', work: '[fan]\\npin: PB7\\nspeed: 2\\n' };
          OPEN = 'fan'; renderFiles(); renderFile('t.cfg'); const acts = [...document.querySelectorAll('table.sec button[data-a]')].map(b => b.textContent);
          document.querySelector('#mergeBox [data-foot=bcAll]').click(); const out = MERGE.rows.map(x => x.r); document.querySelectorAll('.modal-bg').forEach(m => m.remove());
          deleteRight([1]); const after = MERGE.rows.map(x => x.r); document.querySelectorAll('.modal-bg').forEach(m => m.remove());
          const lock = document.querySelectorAll('#bcBody tr.lock').length; delete FILES['t.cfg']; CUR = null; OPEN = null; MERGE = null; return [acts, out, after, lock]; }""")
        check("line: not copied, not deleted, no Replace; the rest is copied", r2 == [["Compare"], ["[fan]", "pin: PB7", "speed: 1"], ["[fan]", "pin: PB7", "speed: 1"], 1])
        check("SoC mode: the list is off", await pg.evaluate("() => { DIR = 'same'; applyReadonly(); const n = RO.secs.length + RO.lines.length; DIR = 'fwd'; applyReadonly(); return n; }") == 0)
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_ro"); await pg.fill("#s_ro", "")
        await pg.click(".modal-bg .mf button.primary"); await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        check("empty list: nothing is read-only", await pg.evaluate(SETTINGS) == [] and await pg.locator("#files .s-ro").count() == 0)
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_ro"); await pg.click("#s_roDef")
        await pg.click(".modal-bg .mf button.primary"); await pg.wait_for_selector(".modal-bg .mb >> text=Saved"); await pg.click(".modal-bg .mf button")
        check("restore the default list", await pg.evaluate(SETTINGS) == ["[gcode_macro _OC_FIRST_SETUP]"])
        await pg.click('#files .f[data-rel="printer.base.cfg"]')
        st = await pg.locator("table.sec tr", has_text="[mcu eboard]").inner_text()
        check("mcu = tunnel rules", "tunnel rules" in st)
        check("beeper pair", await pg.locator("table.sec tr", has_text="creator5_remote_beeper").count() == 1)

        await pg.click('#files .f[data-rel="printer.mesh.cfg"]')
        await pg.locator("table.sec tr", has_text="BED_MESH_CALIBRATE").dblclick()
        await pg.wait_for_selector("#bcBody table")
        rows = pg.locator("#bcBody tr")
        n = await rows.count()
        lonly = [i for i in range(n) if "lonly" in (await rows.nth(i).get_attribute("class") or "")]
        check("left-only lines found", len(lonly) >= 3)
        # the upstream configs change: use the first run of consecutive left-only lines
        run = [lonly[0]]
        for i in lonly[1:]:
            if i != run[-1] + 1:
                break
            run.append(i)
        lonly_all, lonly = lonly, run[:3]   # three rows: all visible without scrolling

        # no editing by hover or single click
        await pg.locator('#bcBody tr[data-i="3"] td.c.l').hover()
        check("hover does not edit", await editing(pg) == 0)
        await pg.locator('#bcBody tr[data-i="3"] td.c.r').click()
        check("single click does not edit", await editing(pg) == 0)
        check("single click selects", await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.length") == 1)

        # drag select
        a = await pg.locator(f'#bcBody tr[data-i="{lonly[0]}"] td.c.l').bounding_box()
        z = await pg.locator(f'#bcBody tr[data-i="{lonly[-1]}"] td.c.l').bounding_box()
        await pg.mouse.move(a["x"] + 60, a["y"] + 6)
        await pg.mouse.down()
        for k in range(1, 15):
            await pg.mouse.move(a["x"] + 60, a["y"] + 6 + (z["y"] - a["y"]) * k / 14)
        await pg.mouse.up()
        sel = await pg.eval_on_selector_all("#bcBody td.c.l.sel", "e => e.map(x => +x.parentNode.dataset.i)")
        check("drag selects all lines", sel == list(range(lonly[0], lonly[-1] + 1)))
        check("drag does not edit", await editing(pg) == 0)
        check("drag selects no text", await pg.evaluate("window.getSelection().toString()") == "")

        # right click -> copy to SBC
        await pg.locator(f'#bcBody tr[data-i="{lonly[1]}"] td.c.l').click(button="right")
        await pg.click("#ctx div[data-k='0']")
        cls = await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className)")
        check("copy to SBC aligned the lines", sum("lonly" in c for c in cls) < len(lonly_all))

        # ctrl multi select on the right + delete via context menu, then undo
        await pg.locator('#bcBody tr[data-i="1"] td.c.r').click()
        await pg.locator('#bcBody tr[data-i="3"] td.c.r').click(modifiers=["Control"])
        check("ctrl multi select", await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.length") == 2)
        await pg.locator('#bcBody tr[data-i="3"] td.c.r').click(button="right")
        await pg.click("#ctx div[data-k='0']")
        check("delete on SBC", "ronly" not in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className).join()") and
              "lonly" in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className).join()"))
        await pg.click("#bcUndo")
        check("undo", sum("lonly" in c for c in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className)")) == sum("lonly" in c for c in cls))

        # double click edits, Enter adds a line, Esc stops editing
        await pg.locator('#bcBody tr[data-i="2"] td.c.r').dblclick()
        check("double click edits", await editing(pg) == 1)
        await pg.keyboard.press("Control+End")
        await pg.keyboard.type("  # edited")
        await pg.keyboard.press("Enter")
        await pg.keyboard.type("new_line_added: 1")
        await pg.keyboard.press("Escape")
        check("Esc stops editing", await editing(pg) == 0)

        # apply + save
        await pg.click("#bcApply")
        await pg.wait_for_selector(".modal-bg")
        await pg.click(".modal-bg .mf button:last-child")
        await pg.click("#bSave")
        await pg.wait_for_selector(".modal-bg")
        await pg.click(".modal-bg .mf button:last-child")
        await pg.wait_for_selector(".modal-bg .mb >> text=saved on the SBC")
        saved = open(os.path.join(W, "sbcroot/printer.mesh.cfg")).read()
        check("saved: copied lines", "'ADAPTIVE' in params" in saved)
        check("saved: edited line", "probe the bed mesh  # edited\nnew_line_added: 1" in saved)
        check("saved: backup made", os.path.isdir(os.path.join(W, "sbcroot/oc-cfg-sync-backup")))
        # text size: default +2, change applies at once, Cancel restores
        if await pg.query_selector(".modal-bg"):
            await pg.click(".modal-bg .mf button")
        fs = lambda: pg.evaluate("getComputedStyle(document.body).fontSize")
        check("default text size +2 (16px)", await fs() == "16px")
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_fd")
        await pg.select_option("#s_fd", "6")
        check("text size applies at once", await fs() == "20px")
        await pg.click(".modal-bg .mf button")   # Cancel
        check("Cancel restores text size", await fs() == "16px")
        await pg.click("#bSettings"); await pg.wait_for_selector("#s_fd")
        await pg.select_option("#s_fd", "4")
        await pg.click(".modal-bg .mf button.primary")
        await pg.wait_for_selector(".modal-bg .mb >> text=Saved")
        await pg.click(".modal-bg .mf button")
        await pg.reload(); await pg.wait_for_selector("header")
        check("text size remembered", await fs() == "18px")
        await pg.screenshot(path=os.path.join(W, "text_size.png"))
        await override_tests(pg)
        await check_tests(pg)
        check("no JS errors", not errs)
        if errs:
            print("   ", errs)
        await b.close()

async def ok_modal(pg):
    await pg.wait_for_selector(".modal-bg")
    await pg.click(".modal-bg .mf button:last-child")

async def close_info(pg):
    await pg.wait_for_selector(".modal-bg")
    await pg.click(".modal-bg .mf button")

async def reload_check(pg):
    await pg.click("#bCheck")
    if await pg.query_selector(".modal-bg"):
        await pg.click(".modal-bg .mf button:last-child")   # discard unsaved changes
    await pg.wait_for_selector("#files .f")
    await pg.wait_for_timeout(500)

async def override_tests(pg):
    sbc = os.path.join(W, "sbcroot")
    pcfg = os.path.join(sbc, "printer.cfg")
    printer_before = open(pcfg).read()
    save_block = printer_before[printer_before.index("#*# <----"):]
    await reload_check(pg)
    check("Add my-printer.cfg button when missing", "my-printer.cfg" in await pg.inner_text("#bOvr"))
    await pg.screenshot(path=os.path.join(W, "shot_banner.png"))
    await pg.click("#bOvr"); await ok_modal(pg)
    await pg.wait_for_function("!document.querySelector('#bOvr')")
    ovr = open(os.path.join(sbc, "my-printer.cfg")).read()
    pr = open(pcfg).read()
    check("my-printer.cfg created", ovr.startswith("# my-printer.cfg"))
    check("include right below [include plugins/*.cfg]", "[include plugins/*.cfg]\n[include my-printer.cfg]\n\n#*# <----" in pr)
    check("SAVE_CONFIG block untouched", pr.endswith(save_block))
    check("override file listed first and open", (await pg.get_attribute("#files .f:not(.prob)", "data-rel")) == "my-printer.cfg"
          and (await pg.get_attribute("#files .f.sel", "data-rel")) == "my-printer.cfg")

    # include removed by hand -> added back automatically at Check diff
    open(pcfg, "w").write(pr.replace("[include my-printer.cfg]\n", ""))
    await reload_check(pg)
    await pg.wait_for_selector(".modal-bg .mb >> text=was not included")
    await pg.click(".modal-bg .mf button")
    check("auto include when missing", "[include plugins/*.cfg]\n[include my-printer.cfg]\n\n#*# <----" in open(pcfg).read())
    # both includes missing -> both added, plugins first
    open(pcfg, "w").write(pr.replace("[include plugins/*.cfg]\n[include my-printer.cfg]\n\n", ""))
    await reload_check(pg)
    await pg.wait_for_selector(".modal-bg .mb >> text=was not included")
    check("auto include warns about plugins", "plugins/*.cfg] was missing" in await pg.inner_text(".modal-bg .mb"))
    await pg.click(".modal-bg .mf button")
    pr2 = open(pcfg).read()
    check("auto include adds plugins + override", "[include plugins/*.cfg]\n[include my-printer.cfg]\n\n#*# <----" in pr2 and pr2.endswith(save_block))

    await pg.click('#files .f[data-rel="printer.cfg"]')
    st = await pg.locator("table.sec tr", has_text="include my-printer.cfg").inner_text()
    check("include rows are SBC-only by rules", "SBC only (rules)" in st and
          "SBC only (rules)" in await pg.locator("table.sec tr", has_text="include plugins/*.cfg").inner_text())
    # compare [extruder] in printer.cfg, change max_temp, add a calibration option, save to override
    row = pg.locator("table.sec tr").filter(has=pg.locator("td.name", has_text=re.compile(r"^\s*\[extruder\]")))
    await row.locator('button[data-a="cmp"]').click()
    await pg.wait_for_selector("#bcBody table")
    i = await pg.evaluate("[...document.querySelectorAll('#bcBody tr')].findIndex(tr => tr.querySelector('td.c.r').innerText.startsWith('max_temp'))")
    cell = pg.locator(f'#bcBody tr[data-i="{i}"] td.c.r')
    await cell.dblclick()
    await pg.keyboard.press("Control+A"); await pg.keyboard.type("max_temp: 340")
    await pg.keyboard.press("End"); await pg.keyboard.press("Enter"); await pg.keyboard.type("pid_kp: 1")
    await pg.keyboard.press("Escape")
    await pg.click("#bcOvr")
    await pg.wait_for_selector("#ovrPrev")
    prev = await pg.inner_text("#ovrPrev")
    await pg.screenshot(path=os.path.join(W, "shot_override.png"))
    check("override: only changed options", "max_temp: 340" in prev and "pressure_advance" not in prev)
    check("override: calibration option left out", "pid_kp" not in prev)
    await pg.click(".modal-bg .mf button:last-child")
    await close_info(pg)
    ovr = open(os.path.join(sbc, "my-printer.cfg")).read()
    check("override: section written", "[extruder]\nmax_temp: 340" in ovr and "pid_kp" not in ovr)
    check("override: printer.cfg not changed", "max_temp: 350" in open(pcfg).read())

    # edit my-printer.cfg in the single-pane editor
    await pg.click('#files .f[data-rel="my-printer.cfg"]')
    await pg.click("#bEdit"); await pg.wait_for_selector("#bcBody table")
    check("editor: single pane", await pg.eval_on_selector_all("#bcBody td.c.l", "e => e.filter(x => x.offsetParent).length") == 0)
    n = await pg.locator("#bcBody tr").count()
    last = pg.locator(f'#bcBody tr[data-i="{n - 1}"] td.c.r')
    await last.dblclick(); await pg.keyboard.press("Control+End")
    for t in ("", "[gcode_macro TEST_X]", "gcode:", "    M117 hi"):
        await pg.keyboard.press("Enter"); await pg.keyboard.type(t)
    await pg.keyboard.press("Escape")
    await pg.screenshot(path=os.path.join(W, "shot_editor.png"))
    a = await pg.locator('#bcBody tr[data-i="0"] td.c.r').bounding_box()
    await pg.mouse.move(a["x"] + 40, a["y"] + 5); await pg.mouse.down()
    await pg.mouse.move(a["x"] + 40, a["y"] + 5 + a["height"] * 1.2, steps=8); await pg.mouse.up()
    check("editor: drag selects", await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.length") == 2)
    await pg.locator('#bcBody tr[data-i="0"] td.c.r').click(button="right"); await pg.click("#ctx div[data-k='0']")
    await pg.click("#bcUndo")
    await pg.click("#bcSaveFile"); await ok_modal(pg); await close_info(pg)
    ovr = open(os.path.join(sbc, "my-printer.cfg")).read()
    check("editor: saved", "[gcode_macro TEST_X]\ngcode:\n    M117 hi" in ovr and ovr.startswith("# my-printer.cfg"))
    check("no generic New file button", await pg.locator("#bNewFile").count() == 0)

    # delete a file included from two places (one relative path): includes go first
    await pg.click('#files .f[data-rel="extra/test-del.cfg"]')
    await pg.click("#bDelFile"); await pg.wait_for_selector(".modal-bg")
    txt = await pg.inner_text(".modal-bg .mb")
    check("delete lists both includes", "printer.macro.cfg: [include extra/test-del.cfg]" in txt and "KAMP_LiTE/KAMP_Settings.cfg: [include ../extra/test-del.cfg]" in txt)
    await pg.click(".modal-bg .mf button:last-child")
    await pg.wait_for_selector("#view >> text=deleted")
    check("file deleted", not os.path.exists(os.path.join(sbc, "extra/test-del.cfg")))
    mac = open(os.path.join(sbc, "printer.macro.cfg")).read(); kamp = open(os.path.join(sbc, "KAMP_LiTE/KAMP_Settings.cfg")).read()
    check("includes removed", "test-del" not in mac and "test-del" not in kamp)
    check("rest of the files intact", "[gcode_macro" in mac and len(kamp) > 100)

BROKEN = """[gcode_macro NO_GCODE]
description: macro without gcode

stray_option: 1
[gcode_macro BAD_JINJA]
gcode:
    {% if params.X %}
      M117 x
    M117 y

[gcode_macro BAD_VAR]
variable_mode: fast
gcode:
    M117 {printer["gcode_macro BAD_VAR"].mode}

[bad header
[gcode_macro REN_A]
rename_existing: G28_ORIG
gcode:
    G28_ORIG

[gcode_macro REN_B]
rename_existing: G28_ORIG
gcode:
    G28_ORIG

[extruder]
pid_kp: 22.2
this is not an option
[include missing/nope.cfg]
[include loop-b.cfg]
[gcode_arcs]
    resolution: 1.0
"""

def mr_state(state, msg):
    import urllib.request
    req = urllib.request.Request("http://127.0.0.1:17125/test/klippy", data=json.dumps({"state": state, "msg": msg}).encode(), method="POST")
    urllib.request.urlopen(req).read()

async def check_tests(pg):
    sbc = os.path.join(W, "sbcroot")
    # a broken file, included from my-printer.cfg, plus an include loop
    open(os.path.join(sbc, "extra/broken.cfg"), "w").write(BROKEN)
    open(os.path.join(sbc, "extra/loop-b.cfg"), "w").write("[include broken.cfg]\n")
    with open(os.path.join(sbc, "my-printer.cfg"), "a") as f:
        f.write("\n[include extra/broken.cfg]\n")
    await reload_check(pg)
    while await pg.query_selector(".modal-bg"):
        await pg.click(".modal-bg .mf button")
    try:
        await pg.wait_for_selector('#files .f.bad[data-rel="extra/broken.cfg"]', timeout=30000)
    except Exception:
        pass
    check("problems entry in the file list", await pg.locator("#files .f.prob").count() == 1)
    check("broken file shown in red", await pg.locator('#files .f.bad[data-rel="extra/broken.cfg"]').count() == 1)
    await pg.click("#bCheckCfg")
    await pg.wait_for_selector("h3.ifile")
    issues = await pg.evaluate("VALID.issues.map(x => [x.sev, x.file, x.line, x.msg])")
    def has(sev, file, line, text):
        return any(i[0] == sev and i[1] == file and (line is None or i[2] == line) and text in i[3] for i in issues)
    B = "extra/broken.cfg"
    check("check: macro without gcode", has("error", B, 1, "has no gcode"))
    check("check: indented line without option", has("error", B, 33, "Indented line without an option"))
    check("check: unclosed {% if %}", has("error", B, None, "never closed"))
    check("check: bad macro variable", has("error", B, 12, "'variable_mode' is not a valid value"))
    check("check: malformed header", has("error", B, 16, "Malformed section header"))
    check("check: rename_existing twice", has("error", B, None, "rename_existing 'G28_ORIG' used twice"))
    check("check: not an option line", has("error", B, 29, "Not an option line"))
    check("check: missing include", has("error", B, 30, "Include file 'missing/nope.cfg' does not exist"))
    check("check: include loop", has("error", "extra/loop-b.cfg", 1, "Include loop"))
    check("check: SAVE_CONFIG conflict", has("warn", B, 28, "'pid_kp' is also stored by SAVE_CONFIG"))
    # printer.mesh.cfg: the compare test above copied part of a newer upstream macro into it
    check("check: no false errors elsewhere", not [i for i in issues if i[0] == "error" and i[1] not in (B, "extra/loop-b.cfg", "printer.mesh.cfg", "plugins/foo.cfg")])
    check("check: glob include [g] is a valid header", not [i for i in issues if i[1] == "plugins/foo.cfg" and "Malformed" in i[3]])
    check("check: error in an ignored file found", has("error", "plugins/foo.cfg", 3, "Option outside any section"))
    await pg.screenshot(path=os.path.join(W, "shot_problems.png"))
    # Go: opens the file in the editor on that line
    await pg.locator("div.iss", has_text="Malformed section header").locator("button").click()
    await pg.wait_for_selector("#bcBody table")
    check("Go opens the line", await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.map(x => x.innerText)") == ["[bad header"])
    # an ignored file (plugins/): Edit opens it in the editor on that line, Save works as for any file
    await pg.click('#files .f[data-rel="__problems__"]')
    btn = pg.locator("div.iss", has_text="broken line here").locator("button")
    check("ignored file: button says Edit", (await btn.inner_text()).strip() == "Edit")
    await btn.click()
    await pg.wait_for_selector(".modal-bg .mb >> text=belongs to a plugin"); await pg.click(".modal-bg .mf button")
    await pg.wait_for_selector("#bcBody table")
    check("ignored file opens in the editor on the line",
          await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.map(x => x.innerText)") == ["broken line here"]
          and "plugins/foo.cfg" in await pg.inner_text("#view h2"))

    # restart: pre-check lists the errors; Klipper (fake) fails; restore puts back the session's files
    mr_state("error", "Option 'gcode' in section 'gcode_macro NO_GCODE' must be specified")
    await pg.click("#bRestart")
    await pg.wait_for_selector(".modal-bg >> text=error(s) found")
    check("restart: pre-check warns", "Restart anyway" in await pg.inner_text(".modal-bg .mf"))
    await pg.click(".modal-bg .mf button.danger")
    await pg.wait_for_selector(".modal-bg >> text=Klipper did not start", timeout=60000)
    txt = await pg.inner_text(".modal-bg .mb")
    await pg.screenshot(path=os.path.join(W, "shot_klipper_error.png"))
    check("restart: error located", "extra/broken.cfg:1" in txt and "Add 'gcode:'" in txt)
    check("restart: restore offered", "Restore and restart" in await pg.inner_text(".modal-bg .mf"))
    my_before_session = None
    mr_state("ready", "Printer is ready")
    await pg.click(".modal-bg .mf button.danger")            # Restore and restart
    await pg.wait_for_selector(".modal-bg .mb >> text=Restored", timeout=60000)
    await pg.click(".modal-bg .mf button")
    await pg.wait_for_selector(".modal-bg .mb >> text=ready", timeout=60000)
    await pg.click(".modal-bg .mf button")
    check("restore: my-printer.cfg created in this session is removed", not os.path.exists(os.path.join(sbc, "my-printer.cfg")))
    pr = open(os.path.join(sbc, "printer.cfg")).read()
    check("restore: printer.cfg back to before the session", "[include my-printer.cfg]" not in pr and "[include plugins/*.cfg]" in pr)
    check("restore: deleted file back", os.path.exists(os.path.join(sbc, "extra/test-del.cfg")))

asyncio.run(main())
if fails:
    print("%d UI test(s) failed" % fails)
    sys.exit(1)
