"""Check common Nocturno text and control pairs from the repository root."""
import pathlib
import re

palette = dict(re.findall(r"Colour\s+(\w+)\s+\{ 0xff([0-9a-f]{6})", pathlib.Path("Source/Theme.h").read_text()))


def luminance(name):
    def linear(channel):
        c = channel / 255
        return c / 12.92 if c <= .04045 else ((c + .055) / 1.055) ** 2.4

    return sum(weight * linear(c) for weight, c in zip((.2126, .7152, .0722), bytes.fromhex(palette[name])))


def ratio(a, b):
    lo, hi = sorted((luminance(a), luminance(b)))
    return (hi + .05) / (lo + .05)


pairs = [(fg, bg, 4.5) for fg in ('text', 'muted', 'dim')
         for bg in ('bg', 'well', 'panel', 'button', 'buttonHover', 'menu', 'accentSoft')]
pairs += [(fg, 'lcd', 4.5) for fg in ('lcdText', 'lcdMuted')]
pairs += [('accentText', bg, 4.5) for bg in ('accent', 'green', 'red')]
pairs += [('accent', bg, 3) for bg in ('panel', 'button', 'menu')]
for fg, bg, minimum in pairs:
    contrast = ratio(fg, bg)
    print(f'{fg} / {bg} = {contrast:.2f}')
    if contrast < minimum:
        raise SystemExit(f'Expected at least {minimum}')
