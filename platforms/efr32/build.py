#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
"""Build the EFR32 access point: python3 build.py [board ...]   (default: every board)

Needs Silicon Labs' slc-cli (with Java 21) and Simplicity SDK 2026.6, and arm-none-eabi-gcc 14.2. Where they are:
  SLC      the slc program            (default: slc on the PATH)
  SISDK    the SDK directory
  GCC_DIR  the compiler's directory   (the one with bin/ in it)
  SLC_TOOL_PATHS  the adapter packs' folders (Python, Java), separated by ':'. Without them slc may use the SDK's own
           packs, which have no Python, and every template generator fails ("did not properly register")
Per board, in out/<board>/:
  oepl2-ap-<chip>-<link>-<version>.bin          for an update over the coordinator link
  oepl2-ap-<chip>-<link>-<version>-full.gbl     stage2 + application for the Gecko bootloader (XMODEM). Clears the settings
  oepl2-ap-<chip>-<link>-<version>-factory.hex  the same plus the bootloader itself, for a debug probe (SWD)
"""
import concurrent.futures, os, re, shutil, subprocess, sys
sys.dont_write_bytecode = True
import image

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(HERE, "..", "..", "core")
BOARDS = {  # header (the bootloader takes BOARD_BAUD from it), chip, extra defines, extra slc configuration, bootloader
    # pins: TX, RX, "stay in the bootloader" (low)
    "xiao-mg24": ("xiao-mg24.h", "EFR32MG24B220F1536IM48", [], {"SL_CLOCK_MANAGER_HFXO_CTUNE": 95}, "C6 C7 C0"),
    "xiao-mg24-ufl": ("xiao-mg24.h", "EFR32MG24B220F1536IM48", ["BOARD_ANTENNA_EXTERNAL"], {"SL_CLOCK_MANAGER_HFXO_CTUNE": 95}, "C6 C7 C0"),
    "zb-gw03": ("zb-gw03.h", "EFR32MG21A020F768IM32", [], {}, "B1 B0 A0"),
}
SLCP = """project_name: oepl2_ap
label: OEPL2 access point
package: OEPL2
description: OEPL2 access point
category: OEPL2
quality: production
component:
  - {{id: sl_main}}
  - {{id: freertos}}
  - {{id: freertos_heap_3}}
  - {{id: clock_manager}}
  - {{id: rail_lib_singleprotocol}}
  - {{id: sl_rail_util_pa}}
  - {{id: se_manager}}
  - {{id: udelay}}
  - {{id: memory_manager}}
  - {{id: emlib_cmu}}
  - {{id: emlib_gpio}}
  - {{id: emlib_ldma}}
  - {{id: emlib_msc}}
  - {{id: emlib_usart}}
  - {{id: emlib_wdog}}
  - {{id: emlib_system}}
{eusart}configuration:
{config}template_contribution:
  - {{name: memory_flash_start, value: {start}}}
  - {{name: memory_flash_size, value: {size}}}
"""
BOOT_SLCP = """project_name: bootloader
label: Gecko bootloader
package: bootloader
description: Gecko bootloader, XMODEM over a UART
category: bootloader
quality: production
component:
""" + "".join("  - {id: bootloader_%s}\n" % c for c in ("core", "crc", "aes_sha_ecdsa", "delay_driver", "gpio_activation", "image_parser",
              "token_management", "serial_driver", "xmodem_parser", "uart_xmodem", "debug")) + "configuration:\n"
CONFIG = {"configTICK_RATE_HZ": 1000, "SL_STACK_SIZE": 1024, "SL_MAIN_START_TASK_STACK_SIZE_BYTES": 2560,
          "configMINIMAL_STACK_SIZE": 160}
APP = ["hal_efr32.c", "radio.c", "uart.c", "settings.c", "ota_efr32.c"]
SHARED = ["engine.c", "link.c", "ota.c", "oepl1.c", "crypto.c", "claimcrypto.c", "aes.c", "scan.c"]


def run(cmd, log, **kw):
    with open(log, "a") as f:
        f.write("$ " + " ".join(cmd) + "\n"); f.flush()
        if subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, **kw).returncode:
            sys.exit("%s failed, see %s\n%s" % (os.path.basename(cmd[0]), log, "".join(open(log).readlines()[-25:])))


def make(slcp, name, gen, device, sdk, gcc, log, ours=""):
    """slc generates a makefile project from slcp; build it. Returns the path of the result, without extension."""
    shutil.rmtree(gen, ignore_errors=True); os.makedirs(gen); open(log, "w").close()
    with open(os.path.join(gen, name + ".slcp"), "w") as f:
        f.write(slcp)
    run([os.environ.get("SLC", "slc"), "generate", "--project-file", os.path.join(gen, name + ".slcp"), "--export-destination", gen, "--with", device,
         "--sdk", sdk, "--trust-totality", "--new-project", "--output-type", "makefile", "--toolchain", "toolchain_gcc",
         *("--tool-path=" + t for t in os.environ.get("SLC_TOOL_PATHS", "").split(os.pathsep) if t)], log)
    with open(os.path.join(gen, name + ".project.mak"), "a") as f:
        f.write(ours)
    run(["make", "-C", gen, "-f", name + ".Makefile", "-j%d" % min(os.cpu_count(), 8), "release", "ARM_GCC_DIR=" + gcc], log)
    return os.path.join(gen, "build", "release", name)


def config(kv):
    return "".join("  - {name: %s, value: '%s'}\n" % x for x in kv.items())


def bootloader(board, out, sdk, gcc, start, size):
    baud = int(re.search(r"#define BOARD_BAUD (\d+)", open(os.path.join(HERE, "boards", BOARDS[board][0])).read())[1])
    c = {"SL_VCOM_ENABLE": 1, "SL_SERIAL_UART_BAUD_RATE": baud, "SL_SERIAL_UART_FLOW_CONTROL": 0, "SL_GPIO_ACTIVATION_POLARITY": "LOW"}
    d = {"SL_SERIAL_UART_PERIPHERAL": "USART0", "SL_SERIAL_UART_PERIPHERAL_NO": 0}  # not in slc's configuration files
    for n, p in zip(("SL_SERIAL_UART_TX", "SL_SERIAL_UART_RX", "SL_BTL_BUTTON"), BOARDS[board][4].split()):
        d[n + "_PORT"], d[n + "_PIN"] = "gpioPort" + p[0], p[1:]
    gen = os.path.join(out, "gen-bootloader")
    f = make(BOOT_SLCP + config(c), "bootloader", gen, BOARDS[board][1], sdk, gcc, os.path.join(out, "bootloader.log"),
             "\nC_DEFS += %s\n" % " ".join("-D%s=%s" % x for x in d.items()))
    b = open(f + ".bin", "rb").read()
    got = "".join(open(os.path.join(gen, "config", n)).read() for n in ("btl_uart_driver_cfg.h", "btl_gpio_activation_cfg.h"))
    for k, v in c.items():  # slc silently ignores what it does not know
        assert re.search(r"#define\s+%s\s+%s\b" % (k, v), got), "bootloader setting %s=%s did not arrive" % (k, v)
    assert len(b) <= size, "bootloader too large: %d" % len(b)
    return b


def build(board):
    hdr, device, defines, conf, _ = BOARDS[board]
    sdk = os.environ.get("SISDK") or sys.exit("set SISDK to the Simplicity SDK directory")
    gcc = os.environ.get("GCC_DIR") or os.path.dirname(os.path.dirname(shutil.which("arm-none-eabi-gcc") or sys.exit("set GCC_DIR")))
    tool = lambda n: os.path.join(gcc, "bin", "arm-none-eabi-" + n)
    out = os.path.join(HERE, "out", board); log = os.path.join(out, "build.log")
    os.makedirs(out, exist_ok=True)
    shutil.copy(os.path.join(HERE, "boards", hdr), os.path.join(out, "board.h"))
    chip = int(device[7:9]); lay = image.layout(chip, tool("gcc"))
    ver = re.search(r'AP_FW_VERSION_STR "([0-9a-f]{4})"', open(os.path.join(CORE, "ap.h")).read())[1]

    pool = concurrent.futures.ThreadPoolExecutor()
    boot = pool.submit(bootloader, board, out, sdk, gcc, lay["FLASH_START"], lay["STAGE2_ADDR"] - lay["FLASH_START"])
    slcp = SLCP.format(eusart="  - {id: emlib_eusart}\n" if chip != 21 else "", start=lay["EXEC_ADDR"], size=lay["SLOT_SIZE"] - 64,
                       config=config({**CONFIG, **conf}))
    inc = ["-I" + p for p in (out, os.path.join(HERE, "app"), HERE, CORE)]
    ours = [os.path.join(HERE, "app", s) for s in APP] + [os.path.join(CORE, s) for s in SHARED]
    f = make(slcp, "oepl2_ap", os.path.join(out, "gen"), device, sdk, gcc, log, "\nC_SOURCE_FILES += %s\nINCLUDES += %s\nC_DEFS += %s\n" % (
        " ".join(ours), " ".join(inc), " ".join("-D" + d for d in [*defines, *os.environ.get("AP_DEFINES", "").split()])))
    elf, app = f + ".out", open(f + ".bin", "rb").read()

    # stage2: no SDK code, only the device headers
    dev = os.path.join(sdk, "platform_core", "platform", "Device", "SiliconLabs", "EFR32MG%d" % chip)
    cmsis = next(p for p in (os.path.join(sdk, "cmsis", "Core", "Include"), os.path.join(sdk, "platform_core", "platform", "CMSIS", "Core", "Include"))
                 if os.path.isdir(p))
    common = os.path.join(sdk, "platform_core", "platform", "common", "inc")
    s2 = os.path.join(out, "stage2")
    run([tool("gcc"), "-mcpu=cortex-m33", "-mthumb", "-mfloat-abi=soft", "-Os", "-Wall", "-Wextra", "-ffreestanding", "-fno-builtin",
         "-ffunction-sections", "-nostdlib", "-D" + device, "-DAP_CHIP=%d" % chip,
         "-I" + os.path.join(dev, "Include"), "-I" + cmsis, "-I" + common, "-I" + HERE, "-I" + CORE, "-I" + os.path.join(HERE, "app"), "-I" + out,
         *(os.path.join(HERE, "stage2", s) for s in ("main.c", "update.c")), os.path.join(CORE, "claimcrypto.c"),
         "-T", os.path.join(HERE, "stage2", "stage2.ld"), "-Wl,--defsym=STAGE2_ADDR=%d,--defsym=RAM_END=%d" % (lay["STAGE2_ADDR"], lay["RAM_ADDR"] + lay["RAM_BYTES"]),
         "-Wl,--gc-sections", "-lgcc", "-o", s2 + ".elf"], log)
    run([tool("objcopy"), "-O", "binary", s2 + ".elf", s2 + ".bin"], log)
    stage2 = open(s2 + ".bin", "rb").read()

    # the files
    marker = re.findall(rb"OEPL2-AP/mg%d/[a-z0-9-]{2,40}/%s\0" % (chip, ver.encode()), app)
    assert len(marker) == 1 and len(stage2) <= lay["PAGE_SIZE"] and len(app) <= lay["SLOT_SIZE"] - 64, (marker, len(stage2), len(app))
    blank = b"\xff" * lay["PAGE_SIZE"]
    parts = [(lay["STAGE2_ADDR"], stage2), (lay["EXEC_ADDR"], app)] + [(lay[k], blank) for k in ("STATE_ADDR", "CFG_A_ADDR", "CFG_B_ADDR")]
    for f in os.listdir(out):
        if f.startswith("oepl2-ap-"):
            os.remove(os.path.join(out, f))
    name = os.path.join(out, "-".join(["oepl2-ap"] + marker[0][:-1].decode().split("/")[1:]))
    for end, data in ((".bin", image.update(app, chip, lay["EXEC_ADDR"])), ("-full.gbl", image.gbl(parts)), ("-factory.hex", image.ihex([(lay["FLASH_START"], boot.result())] + parts).encode())):
        with open(name + end, "wb") as f:
            f.write(data)
    text, data, bss = (int(x) for x in subprocess.run([tool("size"), elf], capture_output=True, text=True).stdout.split()[6:9])
    warn = [l for l in open(log) if re.search(r"(core|efr32)/.*warning", l) and "/gen" not in l]
    print("%s: OK, application %d of %d bytes, stage2 %d, static RAM %d of %d%s" % (
        board, len(app), lay["SLOT_SIZE"] - 64, len(stage2), data + bss, lay["RAM_BYTES"], "".join("\n  " + w.strip() for w in warn)))


if __name__ == "__main__":
    todo = sys.argv[1:] or list(BOARDS)
    if len(todo) == 1:
        build(todo[0])
    else:  # a process per board, side by side
        sys.exit(any([p.wait() for p in [subprocess.Popen([sys.executable, __file__, b]) for b in todo]]))
