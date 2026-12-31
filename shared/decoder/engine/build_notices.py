"""Build the shared Windows and Android notices for both packaged A2 indexes."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import re


ENGINE = Path(__file__).resolve().parent
READINGS = ENGINE.parents[2] / "windows/assets/THIRD_PARTY_NOTICES.md"
LICENSES = ENGINE / "licenses"
WIX_LICENSE = ENGINE.parents[2] / "windows/native/wix/ui/LICENSE.TXT"
PUBLIC_INPUTS = ENGINE / "public-inputs.json"
REPOSITORY = "https://github.com/hamanpaul/liu-kai"


def license_text(filename, expected):
    data = (LICENSES / filename).read_bytes()
    if sha256(data).hexdigest() != expected:
        raise ValueError(f"{filename}: license SHA-256 mismatch")
    return data.decode("utf-8")


def notices(commit):
    if not re.fullmatch("[0-9a-f]{40}", commit):
        raise ValueError("a full lowercase Git commit is required")
    pins = json.loads(PUBLIC_INPUTS.read_text(encoding="utf-8"))
    inputs = []
    for name, pin in pins.items():
        inputs.append(f"- `{name}`\n  - <{pin['url']}>\n  - SHA-256 `{pin['sha256']}`")
    sources = "\n".join(inputs)
    gpl = license_text("GPL-2.0.txt", "231f7edcc7352d7734a96eef0b8030f77982678c516876fcb81e25b32d68564c")
    arphic = license_text("ARPHICPL.TXT", "3a5e90c0957524a89e48203febcd4492ca4393678abaa7e5b4d70f3ff32b386d")
    return f"""{READINGS.read_text(encoding="utf-8").rstrip()}

## 內建字表與對應原始碼

Liu-Kai 於 2026-12-31 加入第二層字表。產表程式根據漢字結構與筆畫中線推算字碼，套用各模式的轉換與排序規則，將原有候選編成 `dictionary.a2`，新增候選編成 `overflow.a2`。兩份索引均不含原始筆畫路徑。

- 發行 commit [`{commit}`]({REPOSITORY}/commit/{commit})
- [完整原始碼]({REPOSITORY}/tree/{commit})（[下載 ZIP]({REPOSITORY}/archive/{commit}.zip)）
- [產表程式與規則]({REPOSITORY}/tree/{commit}/shared/decoder/engine)

解開原始碼後，在專案根目錄執行以下指令。產表程式會下載下列固定版本的輸入，核對雜湊後重建兩份索引。建置需要 Python 3 和支援 C++17 的 g++。

```sh
python shared/decoder/engine/build_product_index.py --cache build/decoder/public-inputs --output build/decoder/dictionary.a2
```

### 固定輸入

{sources}

{(LICENSES / "attributions.md").read_text(encoding="utf-8").rstrip()}

## GNU General Public License v2（GPL-2.0-or-later）

[授權原文](https://github.com/gcc-mirror/gcc/blob/0063a8238d6f2b3cb933cffb33a0b69abfa90674/COPYING)

```text
{gpl}```

## Arphic Public License

[AnimCJK 授權原文](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/APL/english/ARPHICPL.TXT) · [Make Me a Hanzi 授權原文](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/APL/english/ARPHICPL.TXT)

```text
{arphic}```
"""


def installer_notice(commit):
    license = license_text(WIX_LICENSE, "9ec172336af20af64f7344c525bc019cd5c73b1b144e70dcdbd1c9e79e5a5f0b")
    license = license.replace("\r\n", "\n")
    return f"""
## WiX Toolset 6.0.2（Microsoft Reciprocal License）

Windows 安裝程式以 WiX Toolset 6.0.2 建置，內含它的 Burn 引擎與標準安裝介面。安裝保護元件 `LiuKaiInstallerGuard.dll` 使用 WiX 的 SDK 標頭，安裝介面的版面與繁體中文文字改自 WiX。含有 WiX 程式碼的檔案依 MS-RL 授權。輸入法本身不含 WiX。

- [WiX Toolset 6.0.2 原始碼](https://github.com/wixtoolset/wix/tree/v6.0.2)
- [Liu-Kai 安裝程式原始碼]({REPOSITORY}/tree/{commit}/windows/native/wix)

```text
Copyright (c) .NET Foundation and contributors. All rights reserved.

{license.rstrip()}
```
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--commit", required=True, help="full source commit")
    parser.add_argument("--output", type=Path, required=True, help="packaged THIRD_PARTY_NOTICES.md")
    parser.add_argument("--windows-installer", action="store_true", help="include the WiX Toolset notice")
    args = parser.parse_args()
    try:
        target = args.output.resolve()
        if target in (READINGS.resolve(), PUBLIC_INPUTS.resolve(), WIX_LICENSE.resolve()) or target.is_relative_to(LICENSES.resolve()):
            parser.error("output must differ from the notice sources")
        content = notices(args.commit)
        if args.windows_installer:
            content += installer_notice(args.commit)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(content, encoding="utf-8", newline="\n")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
