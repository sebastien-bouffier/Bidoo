# mIXeTTe's panel (44 HP): sixteen strips and the master. The picture: a kitchen blender, stretched over the panel and melted.
# Every position below is the same in src/MIXETTE.cpp.
import os
import re
import panel_kit as k
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen

PW = 660
K = k.K
W = PW * K
TRACKS = 16
SMALL = 6.5                         # the strips' labels: 30 px a strip can't hold the theme's 7.5
MASTER = 7                          # the master's knob labels: 41 px a column can't hold the theme's 8.5
CAPTION = 6                         # the master's jack captions: five or six jacks in 154 px

# ---- the strips: one column each, everything on the strip's centre line but the fader and its two buttons
STRIPS_W = 500                      # strips at k.col(i, 16, 500) = 25 + 30 i
# The title is centred on the panel, 5 px from strip 11's line and 4 px from its B: the strips' grid can't move
# and neither can the title, so `make_all.py --align` names those five pairs. They are 50 px apart in height.
SCREEN_H = 24                       # the tracks' screen: one cell a strip
FILTER_Y = 73                       # the filter knob (24 px) 3 px under the screen
# Under the filter, in the order the sound goes: COMP (the track's compressor, its gain-reduction light at the
# knob's right), the three aux sends, PAN. COMP and PAN are the strip's full trimpots (MixetteAuxTrimpot, 6.3 mm),
# the sends the small ones (MixetteSmallTrimpot, 5.3 mm), 3 px between the rows. The rows' names are written once,
# upright from the bottom, in the panel's left margin (ROW_CAPTION_X), level with the knobs they name: AUX once for
# the three sends. Sixteen copies would stand in the 6 px between two filter knobs, touching both.
TO_COMP = 24.5
GR_LIGHT_RIGHT = 13.5               # the light's centre, right of the strip's line: 1.2 px clear of the knob
TO_AUX, AUX_PITCH = 44.5, 17
TO_PAN = 98.5
ROW_CAPTION_X = 5                   # the captions' centre line: 2.6 px from the edge, 5.6 px from the filter knob
TO_AB_LABEL = 114.5                 # A and B over the two ends of the assign switch, 2 px under the pan
AB_STEP = 9
# The fader: its slot is the track's meter (MixetteFader in src/MIXETTE.cpp), 2 px right of the strip's line, with the
# cue and mute buttons at its left. The gain is the cap's position squared, so a tick stands at 10^(-dB/40) of the
# cap's travel; the slot's light is drawn on the same law under 10 V, so one scale reads both.
TO_SLOT, SLOT_H, SLOT_LEFT = 135.5, 102.5, 2
CAP_H, CAP_MARGIN = 6, 1            # the cap stops 1 px short of the slot's ends
TRAVEL = SLOT_H - 2 * CAP_MARGIN - CAP_H
SCALE = (0, 6, 12, 18, 24, 36, 48)  # dB under the top of the travel
SCALE_NUMBERS = (12, 24, 48)        # no number at 0 and 6: the two buttons are there
SCALE_SIZE = 5.5
# The track's number and its two jacks (L above R, no caption) share the bottom row's box, on the strip's line, with
# one gap above, between and below them all. The box stays level with the master's CLOCK box: the slot ends 6 px over it.
TINY_JACK = 15
NUMBER_CAP = k.CAP_HEIGHT * SMALL
IN_GAP = (k.BOTTOM_BOTTOM - k.BOTTOM_TOP - NUMBER_CAP - 2 * TINY_JACK) / 4     # 1.8 px
NUMBER_Y = k.BOTTOM_TOP + IN_GAP + NUMBER_CAP                                   # the number's baseline
TO_JACK, JACK_PITCH, JACK_RIGHT = NUMBER_Y + IN_GAP + TINY_JACK / 2 - FILTER_Y, TINY_JACK + IN_GAP, 0

# ---- the master: three families of columns over one span, so no two labels come close without sharing a line
MASTER_LEFT, MASTER_W = 496, 154
MASTER_SCREEN_H = 40
def jack_x(i): return MASTER_LEFT + MASTER_W * (i + 0.5) / 5            # five jacks across the span
# The CV row has six jacks between the outer columns, 2 px between two rings.
def cv_x(i): return jack_x(0) + (jack_x(4) - jack_x(0)) * i / 5
KNOB_STEP = (jack_x(4) - jack_x(0)) / 3
def knob_x(i): return jack_x(0) + KNOB_STEP * i                         # four knobs between the outer jacks
# The buses' seven columns (0 the dot, 1 PRE, 2 LEVEL, 3-4 RETURN, 5-6 SEND) fill the master's width, as the screen
# above and the CV box below do: the send box ends on the right edge, over the outputs' box, and the dots stand as far
# inside the left edge as a jack inside its box. They can't share the jacks' or the knobs' columns.
DOT_R = 5.5
BUS_STEP = (MASTER_W + k.BOX_GAP - DOT_R + TINY_JACK / 2) / 7          # 22.9 px
BUS_HALF = BUS_STEP / 2 - k.BOX_GAP / 2                                 # a box's edge beyond its outer jacks: the boxes k.BOX_GAP apart
def aux_x(i): return MASTER_LEFT + MASTER_W - BUS_HALF - BUS_STEP * (6 - i)
KNOB_ROW, KNOB_ROW_PITCH = 104, 42
# The crossfader: the track faders' slot lying down (MixetteCrossfader), as long as the master's width allows once
# its A and B stand at the two edges; the centre mark and the quarters under it.
CROSSFADER_Y = 176
XF_LENGTH, XF_THICK, XF_CAP = 136, 11, 6
XF_TRAVEL = XF_LENGTH - 2 * CAP_MARGIN - XF_CAP     # 128 px
def xf_x(at): return jack_x(2) - XF_LENGTH / 2 + CAP_MARGIN + XF_CAP / 2 + XF_TRAVEL * at
XFADE_LABEL_Y = CROSSFADER_Y - 12
XFADE_AB_Y = CROSSFADER_Y + 3       # the A and B, the slot's height
XFADE_AB_HALF = 5.5 / 2             # half an A or B at 8 px: they sit on the master's edges
AUX_BOX_BOTTOM = k.SECOND_TOP - k.BOX_GAP
AUX_BOX_H = 77
AUX_ROW_PITCH = 19.5
AUX_LAST_ROW = AUX_BOX_BOTTOM - 11  # the lowest tiny jack, 3.5 px above the box's edge
# baselines under the box's top: SEND and RETURN, then L R PRE LEVEL
AUX_HEADER, AUX_LETTERS = 9, 15.5
AUX = ('#2A5775', '#02C39A', '#FFE900')     # BLUE_BIDOO, GREEN_BIDOO, YELLOW_BIDOO: the three buses
# the buses' dots keep their colours in Dark and Black: nothing here is the pure black, white or red the themes repaint
DOT_EDGE, DOT_DIGIT = '#404040', ('#FEFEFE', '#101010', '#101010')

def picture():
    # traced from a public-domain (CC0) drawing: mixette_parts.svg names its source
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mixette_parts.svg'), encoding='utf-8') as f:
        return re.search(r'<svg[^>]*>(.*)</svg>', f.read(), re.S).group(1)

def line(x0, y0, x1, y1, col, width):
    return f'<path style="fill:none;stroke:{col};stroke-width:{width*K:.3f}" d="M{x0*K:.3f},{y0*K:.3f}L{x1*K:.3f},{y1*K:.3f}"/>'

def dot(x, y, r, fill):
    return f'<circle cx="{x*K:.3f}" cy="{y*K:.3f}" r="{r*K:.3f}" style="fill:{fill};stroke:{DOT_EDGE};stroke-width:{0.8*K:.3f}"/>'

def vtext(s, x, y, size, col):
    # a caption upright from the bottom, its capitals centred on x, its length on y (the same paths as k.text)
    sc = size * k.K / k._upm
    w = sum(k._glyphs[k._cmap[ord(c)]].width for c in s) * sc
    X = x * k.K + k.CAP_HEIGHT * size * k.K / 2     # the baseline, at the capitals' right
    Y = y * k.K + w / 2                             # where the word starts, at its bottom
    out = []
    for c in s:
        g = k._glyphs[k._cmap[ord(c)]]
        p = SVGPathPen(k._glyphs)
        g.draw(TransformPen(p, (0, -sc, -sc, 0, X, Y)))
        d = p.getCommands()
        if d:
            out.append(f'<path style="fill:{col};stroke:none" d="{d}"/>')
        Y -= g.width * sc
    return ''.join(out), (y - w / 2 / k.K, y + w / 2 / k.K)

def row_captions(out):
    rows = (('FILTER', 0), ('COMP', TO_COMP), ('AUX', TO_AUX + AUX_PITCH), ('PAN', TO_PAN))
    spans = []
    for s, dy in rows:
        svg, span = vtext(s, ROW_CAPTION_X, FILTER_Y + dy, SMALL, k.INK)
        out.append(svg)
        spans.append(span)
    for a, b in zip(spans, spans[1:]):
        assert b[0] - a[1] >= 1.5, ('row captions too close', a, b)

def strips(out):
    row_captions(out)
    out.append(k.screen(k.MARGIN, k.SCREEN_TOP, STRIPS_W - 2 * k.MARGIN, SCREEN_H))
    out.append(k.box(k.MARGIN, k.BOTTOM_TOP, STRIPS_W - 2 * k.MARGIN, k.BOTTOM_BOTTOM - k.BOTTOM_TOP, k.INPUT))
    for i in range(TRACKS):
        cx = k.col(i, TRACKS, STRIPS_W)
        if i:   # the cells of the screen
            x = cx - (STRIPS_W - 2 * k.MARGIN) / TRACKS / 2
            out.append(line(x, k.SCREEN_TOP + 1, x, k.SCREEN_TOP + SCREEN_H - 1, k.FRAME, 0.5))
        out.append(k.text('A', cx - AB_STEP, FILTER_Y + TO_AB_LABEL, SMALL, k.INK))
        out.append(k.text('B', cx + AB_STEP, FILTER_Y + TO_AB_LABEL, SMALL, k.INK))
        # the fader's scale, on the slot's left edge; its numbers in the column of the switch's A
        for db in SCALE:
            y = FILTER_Y + TO_SLOT + SLOT_H - CAP_MARGIN - CAP_H / 2 - TRAVEL * 10 ** (-db / 40)
            length = 3 if db == 0 or db in SCALE_NUMBERS else 2
            out.append(line(cx + SLOT_LEFT - length, y, cx + SLOT_LEFT, y, k.INK, 0.7))
            if db in SCALE_NUMBERS:
                out.append(k.text(str(db), cx - AB_STEP, y + k.CAP_HEIGHT * SCALE_SIZE / 2, SCALE_SIZE, k.INK))
        # the track's number on the strip's line, over its jacks
        out.append(k.text(str(i + 1), cx, NUMBER_Y, SMALL, k.WHITE))

def master(out):
    out.append(k.screen(MASTER_LEFT, k.SCREEN_TOP, MASTER_W, MASTER_SCREEN_H))
    # one baseline a row, at the theme's offsets: the big knob's for the first row, the small knob's for the second
    for i, s in enumerate(('M.FILTER', 'M.RES', 'T.RES', 'MAIN')):
        out.append(k.text(s, knob_x(i), KNOB_ROW - k.KNOB_LABEL_ABOVE, MASTER, k.INK))
    for i, s in enumerate(('CUE MIX', 'PHONES', 'CURVE', 'SYNC')):
        out.append(k.text(s, knob_x(i), KNOB_ROW + KNOB_ROW_PITCH - k.SMALL_LABEL_ABOVE, MASTER, k.INK))
    out.append(k.text('X-FADE', jack_x(2), XFADE_LABEL_Y, MASTER, k.INK))
    out.append(k.text('A', MASTER_LEFT + XFADE_AB_HALF, XFADE_AB_Y, 8, k.INK))
    out.append(k.text('B', MASTER_LEFT + MASTER_W - XFADE_AB_HALF, XFADE_AB_Y, 8, k.INK))
    slot_bottom = CROSSFADER_Y + XF_THICK / 2
    for q in range(5):
        out.append(line(xf_x(q / 4), slot_bottom, xf_x(q / 4), slot_bottom + (3.5 if q == 2 else 2), k.INK, 0.7 if q != 2 else 1))
    # the three buses: dot, PRE, LEVEL, then the returns and the sends in their boxes, a column of aux_x each
    top = AUX_BOX_BOTTOM - AUX_BOX_H
    width = BUS_STEP + 2 * BUS_HALF
    out.append(k.box(aux_x(3) - BUS_HALF, top, width, AUX_BOX_H, k.INPUT))
    out.append(k.box(aux_x(5) - BUS_HALF, top, width, AUX_BOX_H, k.OUTPUT))
    out.append(k.text('RETURN', (aux_x(3) + aux_x(4)) / 2, top + AUX_HEADER, SMALL, k.WHITE))
    out.append(k.text('SEND', (aux_x(5) + aux_x(6)) / 2, top + AUX_HEADER, SMALL, k.WHITE))
    for i, ch in zip((3, 4, 5, 6), 'LRLR'):
        out.append(k.text(ch, aux_x(i), top + AUX_LETTERS, SMALL, k.WHITE))
    out.append(k.text('PRE', aux_x(1), top + AUX_LETTERS, SMALL, k.INK))
    out.append(k.text('LEVEL', aux_x(2), top + AUX_LETTERS, SMALL, k.INK))
    for j in range(3):
        y = AUX_LAST_ROW - AUX_ROW_PITCH * (2 - j)
        out.append(dot(aux_x(0), y, 5.5, AUX[j]))
        out.append(k._text(str(j + 1), aux_x(0), y + k.CAP_HEIGHT * SMALL / 2, SMALL, DOT_DIGIT[j]))
    # the CV row, then the clock and the outputs
    out.append(k.box(MASTER_LEFT, k.SECOND_TOP, MASTER_W, k.SECOND_BOTTOM - k.SECOND_TOP, k.INPUT))
    for i, s in enumerate(('LEVEL', 'PAN', 'FILTER', 'MUTE', 'XFADE', 'M.FILT')):  # the four first are polyphonic: a channel a track
        out.append(k.jack_label(s, cv_x(i), k.SECOND_ROW, CAPTION))
    edge = MASTER_LEFT + MASTER_W / 5 - k.BOX_GAP / 2   # between the clock's column and the outputs'
    out.append(k.box(MASTER_LEFT, k.BOTTOM_TOP, edge - MASTER_LEFT, k.BOTTOM_BOTTOM - k.BOTTOM_TOP, k.INPUT))
    out.append(k.box(edge + k.BOX_GAP, k.BOTTOM_TOP, MASTER_LEFT + MASTER_W - edge - k.BOX_GAP, k.BOTTOM_BOTTOM - k.BOTTOM_TOP, k.OUTPUT))
    for i, s in enumerate(('CLOCK', 'PH L', 'PH R', 'MAIN L', 'MAIN R')):
        out.append(k.jack_label(s, jack_x(i), k.BOTTOM_ROW, CAPTION))

def build():
    out = [k.header(PW, W), k.background(W), picture(), k.title('mIXeTTe', PW)]
    strips(out)
    master(out)
    out.append(k.logo(W))
    out.append('</svg>')
    return out

if __name__ == '__main__':
    k.write('MIXETTE.svg', build())
