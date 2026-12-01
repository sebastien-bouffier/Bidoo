# The panel of HUITre (8 slots, 10 HP) and sAiSOn (16 slots, 20 HP), one layout for the one pattern controller
# (src/PatternLauncher.hpp, where the positions are the same): each half of 150 px holds eight rows of a pattern button,
# the PTN, CV1 and CV2 trimpots and a tiny gate out in a red GATE strip; the gate mode button under the title on the
# left; STEP and the three outputs, one box each, centred on the bottom row. Each module keeps its own picture.
import panel_kit as k

HALF = 150                             # one half's width in px (src/PatternLauncher.hpp kHalf)
TRIM_HALF = 19.1929131 / 2             # BidooBlueTrimpot
ROWS_DOWN = 7.0                        # src/PatternLauncher.hpp kRowsDown: 3 px more, so that the mode button lowered
                                       # with its label keeps its room above the first row
ROW_Y = tuple(52 + TRIM_HALF + ROWS_DOWN + 33.0 * i for i in range(8))
TRIM_X = tuple(45 + TRIM_HALF + 27.0 * i for i in range(3))   # PTN, CV1, CV2: 27 apart (kTrimpotRight)
STEP_X = k.jack_col(0, 4, HALF)        # the pattern buttons and the mode button over HUITre's STEP column
GATE_X = 130 + 7.5                     # the tiny gate outs: corner 130
# the mode button's label sits under the left screw (y 0 to 15): its capitals from 20.5 (5.5 px under the screw: at
# 16.5 it touched it, the user 2026-12-01), the button 18 below
MODE_LABEL_TOP = 20.5                  # src/PatternLauncher.hpp kModeLabelTop
MODE_LABEL_Y = MODE_LABEL_TOP + k.CAP_HEIGHT * k.BOX_LABEL_SIZE
MODE_Y = MODE_LABEL_Y + k.SMALL_LABEL_ABOVE   # src/PatternLauncher.hpp kModeY
STRIP_W = 20.0                         # the gate strip around the tiny jacks, 2.5 px each side
STRIP_TOP = k.TITLE_Y + 4.0            # under the title's baseline (sAiSOn's left strip sits under its title)
STRIP_BOTTOM = ROW_Y[-1] + 7.5 + k.BOX_GAP
GATE_SIZE = 7.5
LABELS_DOWN = 3.0                      # the trimpots' names, closer to the first row than the theme's knob label (the user, 2026-12-01)

def rotated(s, x, y, size, col):
    # a label reading upwards, its capitals centred on (x, y)
    return (f'<g transform="translate({x * k.K:.4f},{y * k.K:.4f}) rotate(-90)">'
            f'{k._text(s, 0, k.CAP_HEIGHT * size / 2, size, col)}</g>')

def build(slots, name, picture):
    # picture: the module's picture, SVG elements in panel units
    halves = slots // 8
    PW = HALF * halves
    W = PW * k.K
    out = [k.header(PW, W), k.background(W), picture, k.title(name, PW)]
    # the mode button: lit, the pattern outs give gates; off, triggers
    out.append(k.small_label('GATE', STEP_X, MODE_Y))
    for h in range(halves):
        x = HALF * h
        # the trimpots' columns, named over the first row at a knob's offset
        for lab, tx in zip(('PTN', 'CV1', 'CV2'), TRIM_X):
            out.append(k.knob_label(lab, x + tx, ROW_Y[0] + LABELS_DOWN))
        # the eight gate outs: one red strip, GATE written upwards at its top
        out.append(k.box(x + GATE_X - STRIP_W / 2, STRIP_TOP, STRIP_W, STRIP_BOTTOM - STRIP_TOP, k.OUTPUT))
        out.append(rotated('GATE', x + GATE_X, (STRIP_TOP + ROW_Y[0] - 7.5) / 2, GATE_SIZE, k.WHITE))
    # the bottom row: STEP in, the three outputs, one box each; 4 columns over 10 HP, the middle 4 of 8 over 20 HP
    n, i0 = 4 * halves, 2 * (halves - 1)
    for i, (lab, colour) in enumerate((('STEP', k.INPUT), ('PTN', k.OUTPUT), ('CV1', k.OUTPUT), ('CV2', k.OUTPUT))):
        out.append(k.grid_box(i0 + i, i0 + i, n, 0, PW, colour))
        out.append(k.jack_label(lab, k.jack_col(i0 + i, n, PW), k.row(0)))
    out.append(k.logo(W))
    out.append('</svg>')
    return out
