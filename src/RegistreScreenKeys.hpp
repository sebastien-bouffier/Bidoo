#pragma once
// rEgIStRE's screen (RegistreScreen.hpp), its keyboard: control keys, then characters.
// Not a standalone header: REGISTRE.cpp includes it after RegistreScreen.hpp.
#include "RegistreScreen.hpp"

namespace registre_ui {

inline void RegistreScreen::onSelectKey(const SelectKeyEvent &e) {
	if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
		return;
	const int mods = e.mods & RACK_MOD_MASK;
	const bool shift = mods & GLFW_MOD_SHIFT, ctrl = mods & RACK_MOD_CTRL, alt = mods & GLFW_MOD_ALT;
	if (ctrl && (e.keyName == "z" || e.keyName == "y"))
		return;                       // Rack's undo and redo
	Track &k = tr();
	bool used = true;
	switch (e.key) {
		case GLFW_KEY_LEFT:
		case GLFW_KEY_RIGHT: {
			const int d = e.key == GLFW_KEY_LEFT ? -1 : 1;
			if (focus == 2 && view == 1) {
				tableIndex = clamp(tableIndex + d, 0, kTableSize - 1);
				break;
			}
			if (alt) {            // swing: the boundary after the cursor's step
				const int t = track, i = cursor;
				edit("swing", 1, [&](Editor &ed) { ed.swing(t, i, d); });
				break;
			}
			focus = 0;
			moveCursor(cursor + d, shift);
			break;
		}
		case GLFW_KEY_UP:
		case GLFW_KEY_DOWN: {
			const int d = e.key == GLFW_KEY_UP ? -1 : 1;
			if (focus == 2) {
				if (ctrl) {
					const int t = track, ab = tableAB, i = tableIndex;
					edit("table value", 2, [&](Editor &ed) { float &v = ed.s.tracks[t].table[ab][i]; v = clampVolts(v - d * (shift ? 1.f / 12.f : 0.01f)); });
				}
				else
					tableIndex = clamp(tableIndex + d, 0, kTableSize - 1);
				break;
			}
			if (focus == 1 && cell.kind != C_NONE) {
				cellSet(cell, -d * (shift ? 10 : 1), false, 5);
				break;
			}
			if (ctrl) {
				nudge(-d * (shift ? 12 : 1), 3);
				break;
			}
			focus = 0;
			row = clamp(row + d, 0, kRows - 1);
			break;
		}
		case GLFW_KEY_HOME:
			if (k.numPatterns)
				moveCursor(k.patternStart[curPattern()], shift);
			break;
		case GLFW_KEY_END:
			if (k.numPatterns)
				moveCursor(k.patternStart[curPattern()] + std::max(0, k.patternLength[curPattern()] - 1), shift);
			break;
		case GLFW_KEY_PAGE_UP: gotoPattern(-1); break;
		case GLFW_KEY_PAGE_DOWN: gotoPattern(1); break;
		case GLFW_KEY_TAB:
			track = (track + (shift ? kTracks - 1 : 1)) % kTracks;
			moveCursor(cursor, false);
			break;
		case GLFW_KEY_ENTER:
		case GLFW_KEY_KP_ENTER:
			if (!typing.empty())
				commitTyping();
			else if (row >= NUM_FIELDS && focus == 0)
				toggleFlag(row);
			else if (module && module->hold)
				module->commit();
			break;
		case GLFW_KEY_ESCAPE:
			if (!typing.empty())
				typing.clear();
			else {
				anchor = cursor;
				focus = 0;
			}
			break;
		case GLFW_KEY_BACKSPACE:
			if (!typing.empty())
				typing.pop_back();
			else if (focus == 0)
				deleteSelection();
			break;
		case GLFW_KEY_DELETE:
			if (ctrl) {
				const int t = track, p = curPattern();
				edit("delete pattern", 0, [&](Editor &ed) { ed.deletePattern(t, p); });
				moveCursor(cursor, false);
			}
			else
				deleteSelection();
			break;
		case GLFW_KEY_INSERT:
			insertSteps({stepForInsert()}, shift, "insert step");
			break;
		case GLFW_KEY_SPACE:
			if (module)
				module->params[REGISTRE::RUN_PARAM].setValue(module->params[REGISTRE::RUN_PARAM].getValue() > 0.5f ? 0.f : 1.f);
			break;
		default:
			used = false;
	}
	if (!used && ctrl) {
		used = true;
		if (e.keyName == "c")
			copySelection();
		else if (e.keyName == "x") {
			copySelection();
			deleteSelection();
		}
		else if (e.keyName == "v") {
			if (shift)
				pasteOver();
			else
				insertSteps(clipboard(), false, "paste");
		}
		else if (e.keyName == "d") {
			copySelection();
			insertSteps(clipboard(), false, "duplicate");
		}
		else if (e.keyName == "a") {
			if (k.numPatterns && selFirst() == k.patternStart[curPattern()] && selCount() == k.patternLength[curPattern()]) {
				anchor = 0;
				cursor = k.numSteps - 1;
			}
			else if (k.numPatterns) {
				anchor = k.patternStart[curPattern()];
				cursor = anchor + std::max(0, k.patternLength[curPattern()] - 1);
			}
			clampCursor();
		}
		else
			used = false;
	}
	if (used)
		e.consume(this);
}

inline void RegistreScreen::onSelectText(const SelectTextEvent &e) {
	const int c = e.codepoint;
	if (c > 127)
		return;
	const char ch = (char)c;
	// typing a number (or a voltage or a note in a table, or a slope)
	const bool digit = ch >= '0' && ch <= '9';
	if (focus == 2 && (digit || ch == '.' || ch == '#' || (ch == '-' && typing.empty()) || (!typing.empty() && (ch == '-' || ch == '+' || ch == 'b'))
		|| (std::strchr("ABCDEFGabcdefg", ch) && typing.empty()))) {
		typing += ch;
		e.consume(this);
		return;
	}
	if (digit || (ch == '-' && focus == 1 && typing.empty()) || (ch == '.' && focus == 1 && cell.kind == C_SLOPE)) {
		if (typing.size() < 6)
			typing += ch;
		e.consume(this);
		return;
	}
	switch (ch) {
		case '+': case '=': nudge(1, 4); break;
		case '-': nudge(-1, 4); break;
		case '*': nudge(12, 4); break;
		case '/': nudge(-12, 4); break;
		case 'i': insertSteps({stepForInsert()}, false, "insert step"); break;
		case 'I': insertSteps({stepForInsert()}, true, "insert step"); break;
		case 'k': { const int t = track, i = cursor; edit("split step", 0, [&](Editor &ed) { ed.splitStep(t, i); }); break; }
		case 'n': newPattern(); break;
		case 'N': {
			const int t = track, p = curPattern(), pos = cursor - tr().patternStart[curPattern()];
			edit("split pattern", 0, [&](Editor &ed) { ed.splitPattern(t, p, pos); });
			syncPattern();
			break;
		}
		case 'j': { const int t = track, p = curPattern(); edit("join patterns", 0, [&](Editor &ed) { ed.joinPatterns(t, p); }); break; }
		case 's': toggleFlag(row == 5 || row == 1 ? NUM_FIELDS + 1 : NUM_FIELDS); break;
		case 't': toggleFlag(NUM_FIELDS + 2); break;
		case 'e': toggleFlag(ROW_GROUP); break;
		case '[': setPartStep(1); break;
		case ']': setPartStep(2); break;
		case 'l': loopSelection(false); break;
		case 'L': loopSelection(true); break;
		case 'p': setPartStep(0); break;
		case 'm': applyMath(false); break;
		case 'M': applyMath(true); break;
		case 'r': reverseRow(); break;
		case ',': case '<': rotateRow(-1); break;
		case '.': case '>': rotateRow(1); break;
		case 'f': follow = !follow; break;
		case 'h':
			if (module)
				module->params[REGISTRE::HOLD_PARAM].setValue(module->hold ? 0.f : 1.f);
			break;
		case 'g':
			if (module)
				module->engine.uiGoPart = module->uiPart.load();
			break;
		case 'a':
			if (module)
				module->engine.armed[track] = !module->engine.armed[track].load();
			break;
		default:
			return;
	}
	e.consume(this);
}

} // namespace registre_ui
