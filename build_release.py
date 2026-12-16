import os
import zipfile

ROOT = r"F:\gemini work\skyrim\StockingOilStandalone"
ZIP_PATH = r"F:\gemini work\skyrim\MO2_Release\StockingOil_V1.1.5.zip"

CLEAN_INI = (
    "[General]\n"
    "; 界面语言：对应 SKSE\\Plugins\\StockingOil Language\\<语言名>.json，游戏内可随时切换\n"
    "Language=zh_CN\n"
    "; 独立悬浮调参面板快捷键（可在 F1 的 SKSE Menu Framework 中任意按键重绑）\n"
    "ToggleKey=F10\n"
    "GlobalEnabled=1\n"
)

if os.path.exists(ZIP_PATH):
    os.remove(ZIP_PATH)

with zipfile.ZipFile(ZIP_PATH, "w", zipfile.ZIP_DEFLATED) as zf:
    zf.write(os.path.join(ROOT, "build", "StockingOil.dll"), r"SKSE\Plugins\StockingOil.dll")
    zf.writestr(r"SKSE\Plugins\StockingOil.ini", CLEAN_INI.encode("utf-8"))
    lang_dir = os.path.join(ROOT, "languages")
    for fn in sorted(os.listdir(lang_dir)):
        if fn.lower().endswith((".json", ".txt")):
            zf.write(os.path.join(lang_dir, fn), os.path.join(r"SKSE\Plugins\StockingOil Language", fn))
    tex_dir = os.path.join(ROOT, "textures")
    if os.path.isdir(tex_dir):
        for fn in sorted(os.listdir(tex_dir)):
            if fn.lower().endswith(".txt"):
                zf.write(os.path.join(tex_dir, fn), os.path.join(r"SKSE\Plugins\StockingOil Textures", fn))

with zipfile.ZipFile(ZIP_PATH, "r") as zf:
    print("Clean zip contents:", zf.namelist())
print(f"ZIP OK: {ZIP_PATH} ({os.path.getsize(ZIP_PATH)} bytes)")
