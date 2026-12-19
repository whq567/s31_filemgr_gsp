# LVGL symbol fallback font

`main/symbol_font_24.c` is generated from the locally bundled
`managed_components/lvgl__lvgl/scripts/built_in_font/DejaVuSans.ttf`
(DejaVu Sans 2.35) with `lv_font_conv` 1.5.3.

## Integration

The runtime fallback chain is:

```text
cjk_font_24 -> symbol_font_24 -> lv_font_montserrat_16
```

- `cjk_font_24` is still the primary font and keeps all of its original
  Chinese, CJK punctuation, kana and Latin-1 glyphs.
- `symbol_font_24` fills Greek, symbols, math, arrows, geometric shapes,
  letterlike units, numbers and currency.
- Missing glyphs, including LVGL's `LV_SYMBOL_*` private-use code points,
  continue to `lv_font_montserrat_16`.
- `main/cjk_font_24.c` was only changed at the two fallback integration
  points; its glyph data was not regenerated. No runtime code overriding
  `cjk_font_24.fallback` was found.
- `LV_FONT_MONTSERRAT_16` must stay enabled (it is enabled in the project's
  `sdkconfig` / `sdkconfig.defaults`).

The symbol font is generated as 24 px, 4 bpp, uncompressed LVGL format. The
generator patches `.line_height` to 25 and `.base_line` to 4 so its vertical
metrics match `cjk_font_24`.

## Reproducing the generated font

Requirements:

- Node.js (`node.exe` available in PATH or passed with `-NodeExe`).
- The locally installed `lv_font_conv.cmd` (PATH, `%APPDATA%\npm`, or
  `-LvFontConv`).
- The local DejaVuSans.ttf listed above.

From the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/fonts/generate_symbol_font.ps1
```

The script finds the repository root automatically, locates Node.js when it
is installed in the standard location but not on PATH, invokes
`lv_font_conv.cmd`, patches the line metrics, validates the fallback and
writes `main/symbol_font_24.c`. It also replaces raw Unicode bidi control
characters that `lv_font_conv` emits in glyph comments with visible
`<U+xxxx>` markers; this keeps the glyph data unchanged and allows the
generated file to compile under ESP-IDF's `-Werror=bidi-chars`.

Source font SHA-256:

```text
3fdf69cabf06049ea70a00b5919340e2ce1e6d02b0cc3c4b44fb6801bd1e0d22
```

## Generated coverage

The generator range list is 1616 code points. DejaVu Sans 2.35 contains
1330 of them; the generated font has 1330 glyphs (plus the reserved glyph 0).
Actual source-font coverage per block:

| Range | Block | Included |
| --- | --- | ---: |
| `U+00A0..U+00FF` | Latin-1 punctuation/symbols | 96/96 |
| `U+0370..U+03FF` | Greek and Coptic | 134/144 |
| `U+2000..U+206F` | General Punctuation | 107/112 |
| `U+20A0..U+20CF` | Currency Symbols | 26/48 |
| `U+2100..U+214F` | Letterlike Symbols | 75/80 |
| `U+2150..U+218F` | Number Forms | 55/64 |
| `U+2190..U+21FF` | Arrows | 112/112 |
| `U+2200..U+22FF` | Mathematical Operators | 256/256 |
| `U+2460..U+24FF` | Enclosed Alphanumerics | 10/160 |
| `U+25A0..U+25FF` | Geometric Shapes | 96/96 |
| `U+2600..U+26FF` | Miscellaneous Symbols | 189/256 |
| `U+2700..U+27BF` | Dingbats | 174/192 |

Representative coverage includes common punctuation, basic Greek, degree /
micro / Celsius / Fahrenheit / Ohm / Angstrom / numero / per-mille units,
math operators, arrows, geometric shapes, stars, hearts, music notes,
weather symbols, circled digits ①–⑩ / ❶–❿ / ➀–➉, and common currency
signs such as € £ ¥ ₹ ₽ ₺ ₩ ₪.

## Known gaps in the local DejaVu Sans 2.35

These are not in the local source font (or are outside the chosen ranges):

- Circled numbers ⑪–⑳ (`U+246A..U+2473`), ⓪ (`U+24EA`), double-circled
  digits (`U+24F5..U+24FE`) and enclosed CJK numbers such as ㉑–㉟
  (`U+3251..U+325F`).
- ⛄ (`U+26C4`), ⭐ (`U+2B50`) and most color/emoji code points outside the
  selected blocks.
- CJK compatibility units such as ㎜ ㎝ ㎡ (`U+3300..U+33FF`); the primary
  `cjk_font_24` does not include that block either.
- Some newer currency signs, including ₼ (`U+20BC`), ₾ (`U+20BE`) and
  ₿ (`U+20BF`), plus unassigned or uncommon currency code points.
- Invisible format controls `U+2065..U+2069`; some uncommon letterlike and
  number-form code points.
- Box drawing, Greek Extended, supplemental math/arrows and other blocks
  not listed above are intentionally outside this compact font.

CJK punctuation, fullwidth forms and Chinese text are supplied by the primary
`cjk_font_24`, not by this symbol font. LVGL `LV_SYMBOL_*` private-use glyphs
are intentionally supplied by `lv_font_montserrat_16`.

## License

The symbol font is a bitmap subset converted from the local DejaVu Sans
font. The source font is unmodified; the generated font name is
`symbol_font_24`, not a Bitstream/Vera/DejaVu reserved name. The local font's
copyright and license notices are reproduced in
[DejaVuSans-LICENSE.txt](DejaVuSans-LICENSE.txt).
It also links to the upstream DejaVu license page. Keep that notice with
copies of the derived bitmap font.
