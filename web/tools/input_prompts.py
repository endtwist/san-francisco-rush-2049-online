#!/usr/bin/env python3
"""web/tools/input_prompts.py -- the page's controls glyphs (web/shell/prompts.svg) from Kenney's "Input Prompts" (CC0).

  web/tools/input_prompts.py KENNEY_ZIP [--out web/shell/prompts.svg]

KENNEY_ZIP is kenney_input-prompts_1.5.zip (www.kenney.nl, Creative Commons Zero). Each glyph the page shows is one white path
in the pack's Vector folders; it becomes a <symbol> of an SVG sprite with fill="currentColor", so the page's CSS gives the
glyphs the game's look (web/shell/site.css .glyph). Only the glyphs in GLYPHS are kept.
"""
import argparse
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))

# symbol id -> the pack's file (relative to the zip's top folder)
GLYPHS = {
    'key-arrows': 'Keyboard & Mouse/Vector/keyboard_arrows_all.svg',
    'key-up': 'Keyboard & Mouse/Vector/keyboard_arrow_up_outline.svg',
    'key-down': 'Keyboard & Mouse/Vector/keyboard_arrow_down_outline.svg',
    'key-w': 'Keyboard & Mouse/Vector/keyboard_w_outline.svg',
    'key-a': 'Keyboard & Mouse/Vector/keyboard_a_outline.svg',
    'key-s': 'Keyboard & Mouse/Vector/keyboard_s_outline.svg',
    'key-d': 'Keyboard & Mouse/Vector/keyboard_d_outline.svg',
    'key-x': 'Keyboard & Mouse/Vector/keyboard_x_outline.svg',
    'key-i': 'Keyboard & Mouse/Vector/keyboard_i_outline.svg',
    'key-space': 'Keyboard & Mouse/Vector/keyboard_space_outline.svg',
    'key-enter': 'Keyboard & Mouse/Vector/keyboard_enter_outline.svg',
    'key-escape': 'Keyboard & Mouse/Vector/keyboard_escape_outline.svg',
    'key-f1': 'Keyboard & Mouse/Vector/keyboard_f1_outline.svg',
    'pad-stick-l': 'Xbox Series/Vector/xbox_stick_l.svg',
    'pad-stick-r-up': 'Xbox Series/Vector/xbox_stick_r_up.svg',
    'pad-rt': 'Xbox Series/Vector/xbox_rt.svg',
    'pad-lt': 'Xbox Series/Vector/xbox_lt.svg',
    'pad-a': 'Xbox Series/Vector/xbox_button_a_outline.svg',
    'pad-b': 'Xbox Series/Vector/xbox_button_b_outline.svg',
    'pad-y': 'Xbox Series/Vector/xbox_button_y_outline.svg',
    'pad-menu': 'Xbox Series/Vector/xbox_button_menu_outline.svg',
    'pad-controller': 'Xbox Series/Vector/controller_xboxseries.svg',
}


def symbol(name, svg):
    width = re.search(r'<svg[^>]*\bwidth="(\d+(?:\.\d+)?)"', svg)
    height = re.search(r'<svg[^>]*\bheight="(\d+(?:\.\d+)?)"', svg)
    if not width or not height:
        raise ValueError(f'{name}: no width / height')
    paths = re.findall(r'<path\b[^>]*\bd="([^"]+)"', svg)
    if not paths:
        raise ValueError(f'{name}: no path')
    body = ''.join(f'<path d="{d}"/>' for d in paths)
    return f'<symbol id="{name}" viewBox="0 0 {width.group(1)} {height.group(1)}">{body}</symbol>'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('zip')
    ap.add_argument('--out', default=os.path.join(HERE, '..', 'shell', 'prompts.svg'))
    a = ap.parse_args()
    with zipfile.ZipFile(a.zip) as z:
        names = set(z.namelist())
        symbols = []
        for name, path in GLYPHS.items():
            if path not in names:
                sys.exit(f'error: {path} is not in {a.zip}')
            symbols.append(symbol(name, z.read(path).decode('utf-8')))
    with open(a.out, 'w') as f:
        f.write('<svg xmlns="http://www.w3.org/2000/svg" fill="currentColor">\n'
                '<!-- Input Prompts 1.5 by Kenney (www.kenney.nl), CC0. Written by web/tools/input_prompts.py. -->\n')
        f.write('\n'.join(symbols) + '\n</svg>\n')
    print(f'{a.out}: {len(symbols)} glyphs')


if __name__ == '__main__':
    main()
