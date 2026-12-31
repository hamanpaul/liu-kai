## 字表的資料來源與授權

第二層產表時參考下列拆字與筆畫資料，成品不含這些資料的內容。`overflow.a2` 每筆只記錄字碼、Unicode 碼位與順序，字頻欄位固定為 0，未收錄 IDS 拆字式或筆畫路徑。引擎未使用上游程式碼。下列來源聲明、致謝與授權全文隨產品附上。這是專案判斷，不是法律意見。

### Unicode Unihan Database 17.0.0

產表時使用 `Unihan.zip` 內的筆畫數、Big5 對應、讀音、字頻和簡繁對應資料。打繁出簡依 `kSimplifiedVariant` 轉換。此資料適用上列 [Unicode License v3](https://www.unicode.org/license.txt)。

```text
Unicode Character Database
© 2025 Unicode®, Inc.
Unicode and the Unicode Logo are registered trademarks of Unicode, Inc. in the U.S. and other countries.
For terms of use and license, see https://www.unicode.org/terms_of_use.html
```

### CHISE／CJKVI（GPL-2.0-or-later）

產表時參考 CJKVI 的 `ids.txt` 判斷漢字結構。[CJKVI 授權說明](https://github.com/cjkvi/cjkvi-ids/blob/86b4d16159f0079437870408f0ca186e529015db/README.md#licenses) 指定此檔沿用 CHISE 的授權條款。以下保留原檔聲明與 [CHISE-IDS 的授權和致謝](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/README.md#license)，GNU General Public License 第 2 版全文附於後方。

```text
# Copyright (c) 2014-2017 CJKVI Database
# Based on CHISE IDS Database

This package is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2, or (at your option)
any later version.

This package is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
General Public License for more details.

You should have received a copy of the GNU General Public License
along with this package; see the file COPYING.  If not, write to
the Free Software Foundation, Inc., 59 Temple Place - Suite 330,
Boston, MA 02111-1307, USA.


# Acknowledgment

The developing of the package was supported by the “Exploratory
Software Project” of Information-technology Promotion Agency, Japan.
Some data in the IDS-UCS* files are derived and expanded from the CDP
database developped by C.C. Hsieh and his team at Academia Sinica in
Taipei, Taiwan.
```

### AnimCJK 與 Make Me a Hanzi（Arphic Public License）

產生繁中和日文字表時參考 AnimCJK 的 `graphicsZhHant.txt`、`graphicsJa.txt`，產生簡中字表時參考 Make Me a Hanzi 的 `graphics.txt`。以下摘錄 [AnimCJK 聲明](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/COPYING.txt) 和 [Make Me a Hanzi 聲明](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/COPYING) 的筆畫資料來源與授權，Arphic Public License 全文附於後方。

```text
AnimCJK project - Copyright 2016-2026 - FM&SH
See <https://github.com/parsimonhi/animCJK> for more details about AnimCJK.

AnimCJK is derived from:
- Arphic PL KaitiM GB font (parts of text files prefixed by "graphics" and SVG files),
- Arphic PL KaitiM Big5 font (parts of text files prefixed by "graphics" and SVG files),
- Makemeahanzi project (parts of text files prefixed by "graphics" and SVG files),
	<https://github.com/skishore/makemeahanzi>,
- Unihan dictionary (parts of text files prefixed by "dictionary"),
	<http://unicode.org/charts/unihan.html>,
- Animated_GIF project (parts of magicAcjk.js script)
	<https://github.com/sole/Animated_GIF>.

You can redistribute and/or modify text files prefixed by "graphics" and SVG files of
AnimCJK project representing a character under the terms of the Arphic Public License
as published by Arphic Technology Co., Ltd. You should have received a copy of this
license (the directory "APL") along with these files; if not, see
<https://ftp.gnu.org/non-gnu/chinese-fonts-truetype/LICENSE>.
```

```text
graphics.txt is derived from:
    Arphic PL KaitiM GB - https://apps.ubuntu.com/cat/applications/precise/fonts-arphic-gkai00mp/
    Arphic PL UKai - https://apps.ubuntu.com/cat/applications/fonts-arphic-ukai/

You can redistribute and/or modify graphics.txt under the terms of the Arphic
Public License as published by Arphic Technology Co., Ltd. You should have
received a copy of this license (the directory "APL") along with graphics.txt;
if not, see <http://ftp.gnu.org/non-gnu/chinese-fonts-truetype/LICENSE>.
```
