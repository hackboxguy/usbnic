#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Link-time budget (plan section 3), run after every link.

  budget.py --size arm-none-eabi-size --elf F.elf --map F.elf.map --app can
            --core-kb 80 --app-kb 16 --total-kb 392 --total-why "..."
            --image-kb 1980 --name can/rp2350-can

Static RAM (.data + .bss, RAM functions included) is split into the app's
part, every RAM input section that comes from an object under apps/<app>/
in the link map or from an object matching an --also substring (the port
parts the app asked for, USBNIC_APP_PORT_FEATURES), and the rest: the core with the SDK, TinyUSB and lwIP.
Checked: the rest within --core-kb (the same core on every chip), the app
within its own --app-kb (USBNIC_APP_RAM_KB), the total within --total-kb
(per chip: what the chip can give to static data; see core/core.cmake), and
the image within the port's image slot. The C heap and the stacks come on
top of static RAM (/api/info heap_arena shows the heap peak).
"""
import argparse
import re
import subprocess
import sys

RAM = (0x20000000, 0x30000000)
# an input section line: " .bss.x  0xADDR  0xSIZE  object"; a long name
# stands on its own line and the numbers follow on the next one
SECTION = re.compile(r"^ (\.\S+)\s*\n?\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S+)", re.M)


def app_ram(map_text, app, also=()):
    """bytes of RAM input sections from objects under apps/<app>/ or
    matching one of the substrings in also"""
    i = map_text.find("Linker script and memory map")
    if i < 0:
        raise ValueError("not a GNU ld map file (no memory map)")
    want = [f"/apps/{app}/"] + list(also)
    n = 0
    for m in SECTION.finditer(map_text, i):
        addr, size, obj = int(m.group(2), 16), int(m.group(3), 16), m.group(4).replace("\\", "/")
        if RAM[0] <= addr < RAM[1] and any(w in obj for w in want):
            n += size
    return n


def size_of(size_tool, elf):
    out = subprocess.run([size_tool, "-B", elf], capture_output=True, text=True, check=True).stdout
    text, data, bss = (int(x) for x in out.splitlines()[1].split()[:3])
    return text, data, bss


def check(name, text, data, bss, app, a):
    """the report line and a list of failures"""
    ram = data + bss
    core = ram - app
    image = text + data
    lim = {"total": a.total_kb * 1024, "core": a.core_kb * 1024, "app": a.app_kb * 1024, "image": a.image_kb * 1024}
    pct = lambda v, k: v * 100 // lim[k]
    line = (f"usbnic budget {name}: static RAM {ram} of {lim['total']} B ({pct(ram, 'total')} %, {a.total_why}): "
            f"core and libraries {core} of {lim['core']} B ({pct(core, 'core')} %), "
            f"app {app} of {lim['app']} B ({pct(app, 'app')} %); "
            f"image {image} of {lim['image']} B ({pct(image, 'image')} %)")
    bad = []
    if ram > lim["total"]:
        bad.append(f"static RAM {ram} B exceeds {a.total_kb} KB ({a.total_why})")
    if core > lim["core"]:
        bad.append(f"core and libraries {core} B exceed USBNIC_CORE_RAM_KB {a.core_kb} KB")
    if app > lim["app"]:
        bad.append(f"the app's static RAM {app} B exceeds its USBNIC_APP_RAM_KB {a.app_kb} KB (app.cmake)")
    if image > lim["image"]:
        bad.append(f"image {image} B exceeds the {a.image_kb} KB image slot")
    return line, bad


def selftest():
    m = """Discarded input sections
 .bss.gone      0x00000000       0x40 CMakeFiles/usbnic.dir/apps/can/can.c.o

Linker script and memory map

 .text.f        0x10000100       0x20 CMakeFiles/usbnic.dir/apps/can/can.c.o
 .bss.rxq       0x20001000     0x1810 CMakeFiles/usbnic.dir/apps/can/can.c.o
 .bss.a_very_long_section_name_that_wraps
                0x20002810       0x10 CMakeFiles/usbnic.dir/apps/can/slcan.c.o
 .data.x        0x20000010        0x4 CMakeFiles/usbnic.dir/core/main.c.o
 .time_critical.isr
                0x20000020       0x30 CMakeFiles/usbnic.dir/apps/can/can.c.o
 .bss.other     0x20003000        0x8 CMakeFiles/usbnic.dir/apps/canx/x.c.o
"""
    assert app_ram(m, "can") == 0x1810 + 0x10 + 0x30, app_ram(m, "can")
    assert app_ram(m, "canx") == 8
    assert app_ram(m, "canx", ["/core/main.c"]) == 8 + 4
    assert app_ram(m.replace("/", "\\"), "can") == 0x1810 + 0x10 + 0x30
    try:
        app_ram("no map", "can")
        raise AssertionError("accepted a non-map")
    except ValueError:
        pass
    a = argparse.Namespace(total_kb=96, core_kb=80, app_kb=16, image_kb=100, total_why="core + app")
    line, bad = check("t", 1000, 100, 80000, 12000, a)
    assert not bad and "app 12000 of 16384 B (73 %)" in line and "core and libraries 68100" in line, line
    assert check("t", 1000, 100, 90000, 17000, a)[1][0].startswith("the app's")
    assert any(b.startswith("core") for b in check("t", 1000, 100, 90000, 1000, a)[1])
    assert any(b.startswith("static RAM") for b in check("t", 1000, 100, 99000, 16000, a)[1])
    assert any(b.startswith("image") for b in check("t", 102301, 100, 1000, 0, a)[1])
    print("budget.py selftest: ok")


def main():
    if sys.argv[1:] == ["--selftest"]:
        selftest()
        return 0
    p = argparse.ArgumentParser()
    for k in ("size", "elf", "map", "app", "name", "total-why"):
        p.add_argument("--" + k, required=True)
    for k in ("core-kb", "app-kb", "total-kb", "image-kb"):
        p.add_argument("--" + k, type=int, required=True)
    p.add_argument("--also", action="append", default=[])
    a = p.parse_args()
    text, data, bss = size_of(a.size, a.elf)
    with open(a.map, encoding="utf-8", errors="replace") as f:
        app = app_ram(f.read(), a.app, a.also)
    line, bad = check(a.name, text, data, bss, app, a)
    print(line)
    for b in bad:
        print(f"usbnic budget {a.name}: {b}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
