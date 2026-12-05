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
K = 'Keyboard & Mouse/Vector/keyboard_'
X = 'Xbox Series/Vector/xbox_'
GLYPHS = {
    'key-arrows': K + 'arrows_all.svg',
    'key-up': K + 'arrow_up_outline.svg',
    'key-down': K + 'arrow_down_outline.svg',
    'key-left': K + 'arrow_left_outline.svg',
    'key-right': K + 'arrow_right_outline.svg',
    'key-space': K + 'space_outline.svg',
    'key-enter': K + 'enter_outline.svg',
    'key-numpad-enter': K + 'numpad_enter_outline.svg',
    'key-escape': K + 'escape_outline.svg',
    'key-backspace': K + 'backspace_outline.svg',
    'key-tab': K + 'tab_outline.svg',
    'key-shift': K + 'shift_outline.svg',
    'key-ctrl': K + 'ctrl_outline.svg',
    'key-alt': K + 'alt_outline.svg',
    'key-capslock': K + 'capslock_outline.svg',
    'key-delete': K + 'delete_outline.svg',
    'key-insert': K + 'insert_outline.svg',
    'key-home': K + 'home_outline.svg',
    'key-end': K + 'end_outline.svg',
    'key-page-up': K + 'page_up_outline.svg',
    'key-page-down': K + 'page_down_outline.svg',
    'key-minus': K + 'minus_outline.svg',
    'key-equals': K + 'equals_outline.svg',
    'key-bracket-open': K + 'bracket_open_outline.svg',
    'key-bracket-close': K + 'bracket_close_outline.svg',
    'key-semicolon': K + 'semicolon_outline.svg',
    'key-apostrophe': K + 'apostrophe_outline.svg',
    'key-comma': K + 'comma_outline.svg',
    'key-period': K + 'period_outline.svg',
    'key-slash': K + 'slash_forward_outline.svg',
    'key-backslash': K + 'slash_back_outline.svg',
    'key-tilde': K + 'tilde_outline.svg',
    'key-numpad-plus': K + 'numpad_plus_outline.svg',
    'key-asterisk': K + 'asterisk_outline.svg',
    **{f'key-{c}': K + f'{c}_outline.svg' for c in 'abcdefghijklmnopqrstuvwxyz0123456789'},
    **{f'key-f{n}': K + f'f{n}_outline.svg' for n in range(1, 13)},
    'pad-stick-l': X + 'stick_l.svg',
    **{f'pad-stick-{s}-{d}': X + f'stick_{s}_{d}.svg' for s in 'lr' for d in ('up', 'down', 'left', 'right')},
    'pad-stick-l-press': X + 'stick_l_press.svg',
    'pad-stick-r-press': X + 'stick_r_press.svg',
    'pad-a': X + 'button_a_outline.svg',
    'pad-b': X + 'button_b_outline.svg',
    'pad-x': X + 'button_x_outline.svg',
    'pad-y': X + 'button_y_outline.svg',
    'pad-lb': X + 'lb_outline.svg',
    'pad-rb': X + 'rb_outline.svg',
    'pad-lt': X + 'lt.svg',
    'pad-rt': X + 'rt.svg',
    'pad-view': X + 'button_view_outline.svg',
    'pad-menu': X + 'button_menu_outline.svg',
    'pad-guide': X + 'guide_outline.svg',
    **{f'pad-dpad-{d}': X + f'dpad_{d}.svg' for d in ('up', 'down', 'left', 'right')},
    'pad-controller': 'Xbox Series/Vector/controller_xboxseries.svg',
}


def symbol(name, svg):
    width = re.search(r'<svg[^>]*\bwidth="(\d+(?:\.\d+)?)"', svg)
    height = re.search(r'<svg[^>]*\bheight="(\d+(?:\.\d+)?)"', svg)
    if not width or not height:
        raise ValueError(f'{name}: no width / height')
    paths = re.findall(r'<path\b[^>]*>', svg)
    if not paths:
        raise ValueError(f'{name}: no path')
    body = ''
    for tag in paths:
        d = re.search(r'\bd="([^"]+)"', tag).group(1)
        fill = re.search(r'\bfill="([^"]+)"', tag)
        # the white parts take the page's colour (currentColor, site.css .glyph); a coloured part (the pressed direction of a
        # D-pad) is the game's gold
        accent = fill and fill.group(1).upper() not in ('#FFFFFF', '#FFF', 'WHITE')
        body += f'<path d="{d}" fill="#f5c211"/>' if accent else f'<path d="{d}"/>'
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
