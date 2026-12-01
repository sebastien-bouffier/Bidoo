# HUITre's panel (10 HP): the pattern controller's layout (pattern_launcher.py, the same as sAiSOn's), with its picture
# (huitre_parts.svg). The positions are the same in src/PatternLauncher.hpp.
import os, re
import panel_kit as k
import pattern_launcher

def picture():
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'huitre_parts.svg'), encoding='utf-8') as f:
        return re.search(r'<svg[^>]*>(.*)</svg>', f.read(), re.S).group(1)

def build():
    return pattern_launcher.build(8, '8re', picture())

if __name__ == '__main__':
    k.write('HUITRE.svg', build())
