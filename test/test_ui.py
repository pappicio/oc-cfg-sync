#!/usr/bin/env python3
"""UI tests in headless Chrome (run by run_tests.sh)."""
import asyncio, os, sys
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
        check("copy to SBC aligned the lines", "lonly" not in cls)

        # ctrl multi select on the right + delete via context menu, then undo
        await pg.locator('#bcBody tr[data-i="1"] td.c.r').click()
        await pg.locator('#bcBody tr[data-i="3"] td.c.r').click(modifiers=["Control"])
        check("ctrl multi select", await pg.eval_on_selector_all("#bcBody td.c.r.sel", "e => e.length") == 2)
        await pg.locator('#bcBody tr[data-i="3"] td.c.r').click(button="right")
        await pg.click("#ctx div[data-k='0']")
        check("delete on SBC", "ronly" not in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className).join()") and
              "lonly" in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className).join()"))
        await pg.click("#bcUndo")
        check("undo", "lonly" not in await pg.eval_on_selector_all("#bcBody tr", "e => e.map(x => x.className).join()"))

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
        check("no JS errors", not errs)
        if errs:
            print("   ", errs)
        await b.close()

asyncio.run(main())
if fails:
    print("%d UI test(s) failed" % fails)
    sys.exit(1)
