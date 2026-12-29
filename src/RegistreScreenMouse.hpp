#pragma once
// rEgIStRE's screen (RegistreScreen.hpp), its mouse: what is under the pointer, the menus, clicks, drags, hover and wheel.
// Not a standalone header: REGISTRE.cpp includes it after RegistreScreen.hpp.
#include "RegistreScreen.hpp"

namespace registre_ui {

// a block of transform cells at (x, y): which field and setting is under p
inline bool RegistreScreen::cellsHit(Vec p, float x, float y, int &field, int &op) {
	if (p.x < x || p.x >= x + 4 * FIELD_W || p.y < y + 10.f || p.y >= y + CELLS_H)
		return false;
	field = clamp((int)((p.x - x) / FIELD_W), 0, 3);
	op = clamp((int)((p.x - x - field * FIELD_W - 4.f) / CELL_W), 0, 4);
	return true;
}

inline RegistreScreen::HitInfo RegistreScreen::hit(Vec p) {
	HitInfo h;
	const float x = p.x, y = p.y;
	if (y < HEAD) {
		if (x < 52.f) { h.kind = H_TRACKTAB; h.a = clamp((int)((x - 2.f) / 12.f), 0, kTracks - 1); }
		else if (x < 200.f) h.kind = H_PATTERN;
		else if (x >= 228.f && x < 330.f) h.kind = H_PART;
		else if (x >= 372.f && x < 412.f) h.kind = H_FOLLOW;
		else if (x >= W() - 212.f) { h.kind = H_VIEW; h.a = clamp((int)((x - (W() - 212.f)) / 52.f), 0, 3); }
		return h;
	}
	if (view == 1)
		return hitTables(p);
	if (view == 2)
		return hitGroups(p);
	if (view == 3)
		return hitRec(p);
	if (y >= LANE_Y && y < LANE_Y + 4 * LANE_H) {
		const int t = clamp((int)((y - LANE_Y) / LANE_H), 0, kTracks - 1);
		h.a = t;
		if (x < 12.f) h.kind = H_LANE, h.b = -1;
		else if (x < 22.f) h.kind = H_LANEARM;
		else if (x < 40.f) h.kind = H_LANEDIV;
		else if (x < LANE_LABEL) h.kind = H_LANEMULT;
		else { h.kind = H_LANE; h.b = laneStepAt(t, x); }
		return h;
	}
	if (x >= tableX() && y >= GRID_Y - 4.f) {
		h.kind = H_TABLEPANE;
		h.a = clamp(tableScroll + (int)((y - GRID_Y - 8.f) / 10.5f), 0, kTableSize - 1);
		return h;
	}
	if (y >= gridBottom() && y < gridBottom() + 14.f && x >= ROW_LABEL && x < gridW()) {
		h.kind = H_GRIDBAR;     // the step numbers and the scroll bar under them
		return h;
	}
	if (y >= GRID_Y && y < gridBottom() && x >= ROW_LABEL && x < gridW()) {
		h.kind = H_GRID;
		int r = 0;
		while (r < kRows - 1 && y >= rowTop(r + 1))
			r++;
		h.a = r;
		h.b = (int)((x - ROW_LABEL) / colW());   // column
		return h;
	}
	if (y >= MATH_Y) {
		if (y < MATH_Y + 12.f && x >= 120.f && x < 280.f) {
			h.kind = H_MATHTARGET;
			h.a = clamp((int)((x - 120.f) / 40.f), 0, 3);
			return h;
		}
		int f, op;
		if (cellsHit(p, 0.f, MATH_Y + 8.f, f, op)) {
			h.kind = H_CELL;
			h.cell = {C_TRACK_MATH, f, op};
			return h;
		}
		if (x >= 310.f && x < gridW() && y >= MATH_Y + 12.f) {
			h.kind = H_MATHWORD;
			h.a = clamp((int)((x - 310.f) / 64.f), 0, 2) + 3 * (y >= MATH_Y + 30.f);
			return h;
		}
	}
	return h;
}

inline RegistreScreen::HitInfo RegistreScreen::hitTables(Vec p) {
	HitInfo h;
	const float x = p.x, y = p.y;
	if (y >= SNAP_Y + 6.f) {
		h.kind = H_SNAP;
		h.a = clamp((int)((x - 60.f) / 34.f), 0, 15);
		return x >= 60.f && x < 60.f + 16 * 34.f ? h : HitInfo();
	}
	if (y >= SNAP_Y - 18.f && y < SNAP_Y) {
		h.kind = H_TABLEWORD;
		h.a = clamp((int)(x / 110.f), 0, 5);
		return h;
	}
	if (y < CURVE_Y && x >= 110.f && x < 150.f) {
		h.kind = H_TABLEAB;
		h.a = x >= 130.f;
		return h;
	}
	if (x >= CURVE_X && x < CURVE_X + CURVE_W && y >= CURVE_Y && y < CURVE_Y + CURVE_H) {
		h.kind = H_CURVE;
		h.a = clamp((int)std::round((x - CURVE_X - 4.f) / (CURVE_W - 8.f) * (kTableSize - 1)), 0, kTableSize - 1);
		return h;
	}
	if (x >= REF_X && x < LIST_X - 6.f && y >= 24.f) {
		h.kind = H_REF;
		h.a = (int)((y - 24.f) / 9.f);
		return h.a < NUM_REFS + kUserTables ? h : HitInfo();
	}
	if (x >= LIST_X && y >= 24.f) {
		h.kind = H_LIST;
		h.a = clamp(tableScroll + (int)((y - 24.f) / 10.f), 0, kTableSize - 1);
		return h;
	}
	return h;
}

inline RegistreScreen::HitInfo RegistreScreen::hitGroups(Vec p) {
	HitInfo h;
	const float x = p.x, y = p.y;
	if (x < GLIST_W && y >= GLIST_Y) {
		h.kind = H_GLIST;
		h.a = clamp((int)((y - GLIST_Y) / 12.f), 0, kGroups - 1);
		return h;
	}
	if (y >= G_SEL_Y && y < G_SEL_Y + 14.f && x >= G_X) {
		h.kind = H_GWORD;
		h.a = clamp((int)((x - G_X) / 64.f), 0, 7);
		return h;
	}
	if (y >= G_SEL_Y + 18.f && y < G_SEL_Y + 32.f && x >= G_X) {
		// E( N , M ) over PAT / TRK, APPLY, RESET SETTINGS
		const float rx = x - G_X;
		if (rx < 40.f) h.kind = H_CELL, h.cell = {C_EUCLID_N, 0, 0};
		else if (rx < 80.f) h.kind = H_CELL, h.cell = {C_EUCLID_M, 0, 0};
		else if (rx < 160.f) h.kind = H_EUCLIDTARGET, h.a = rx >= 120.f;
		else if (rx < 224.f) h.kind = H_GWORD, h.a = 8;
		else if (rx >= 300.f && rx < 420.f) h.kind = H_GWORD, h.a = 9;
		return h;
	}
	int f, op;
	if (cellsHit(p, G_X, G_MATH_Y, f, op)) {
		h.kind = H_CELL;
		h.cell = {C_GROUP_MATH, f, op};
		return h;
	}
	if (y >= G_MATH_Y + 10.f && y < G_MATH_Y + CELLS_H && x >= G_X + 310.f && x < G_X + 450.f) {
		h.kind = H_GMATHWORD;
		h.a = x >= G_X + 380.f;
		return h;
	}
	if (y >= G_BUS_Y && y < G_BUS_Y + 12.f && x >= G_X && x < G_X + 3 * 60.f) {
		h.kind = H_GCHANNEL;
		h.a = clamp((int)((x - G_X) / 60.f), 0, 2);
		return h;
	}
	if (cellsHit(p, G_X, G_HIGH_Y, f, op)) {
		h.kind = H_CELL;
		h.cell = {C_HIGH, f, op};
		return h;
	}
	if (cellsHit(p, G_X + 4 * FIELD_W + 20.f, G_HIGH_Y, f, op)) {
		h.kind = H_CELL;
		h.cell = {C_LOW, f, op};
		return h;
	}
	if (y >= G_SLOPE_Y + 10.f && y < G_SLOPE_Y + 30.f && x >= G_X && x < G_X + 4 * FIELD_W) {
		h.kind = H_CELL;
		h.cell = {C_SLOPE, clamp((int)((x - G_X) / FIELD_W), 0, 3), 0};
		return h;
	}
	return h;
}

inline RegistreScreen::HitInfo RegistreScreen::hitRec(Vec p) {
	HitInfo h;
	const float x = p.x, y = p.y;
	if (y >= 18.f && y < 30.f && x >= 60.f && x < 60.f + 3 * 80.f) {
		h.kind = H_RECMODE;
		h.a = clamp((int)((x - 60.f) / 80.f), 0, 2);
	}
	else if (y >= 34.f && y < 46.f && x >= 60.f && x < 60.f + 3 * 80.f) {
		h.kind = H_RECFOCUS;
		h.a = clamp((int)((x - 60.f) / 80.f), 0, 2);
	}
	else if (y >= 34.f && y < 46.f && x >= 320.f && x < 460.f)
		h.kind = H_RECWAIT;
	else if (y >= 66.f && y < 66.f + 4 * 16.f) {
		h.kind = H_RECTRACK;
		h.a = clamp((int)((y - 66.f) / 16.f), 0, kTracks - 1);
		// columns: ARM, TRIG A, TRIG B, DUR Q, GATE Q
		const float cx[5] = {70.f, 130.f, 200.f, 270.f, 340.f};
		h.b = -1;
		for (int i = 0; i < 5; i++)
			if (x >= cx[i] && x < cx[i] + 60.f)
				h.b = i;
	}
	return h;
}

// The grid's column -> step index (or -1)
inline int RegistreScreen::gridStep(int col) {
	Track &k = tr();
	if (k.numPatterns == 0)
		return -1;
	const int pos = scroll + col;
	if (pos < 0 || pos >= k.patternLength[shownPattern])
		return -1;
	return k.patternStart[shownPattern] + pos;
}

// Lanes: steps as long as their duration over the track's whole length
inline int64_t RegistreScreen::laneTotal(const Track &k) {
	int64_t s = 0;
	for (int i = 0; i < k.numSteps; i++)
		s += k.steps[i].v[DUR];
	return std::max<int64_t>(1, s);
}

inline int RegistreScreen::laneStepAt(int t, float x) {
	const Track &k = song().tracks[t];
	const int64_t total = laneTotal(k);
	const float w = W() - LANE_LABEL - 2.f;
	const double pos = (x - LANE_LABEL) / w * total;
	int64_t acc = 0;
	for (int i = 0; i < k.numSteps; i++) {
		acc += k.steps[i].v[DUR];
		if (pos < acc)
			return i;
	}
	return k.numSteps - 1;
}

inline void RegistreScreen::openGridMenu() {
	if (!module)
		return;
	REGISTRE *m = module;
	const int t = track, p = curPattern();
	Menu *menu = createMenu();
	menu->addChild(createMenuLabel(rack::string::f("Track %d, pattern %d", t + 1, p + 1)));
	menu->addChild(createMenuItem("Insert a step after", "i / Insert", [=]() { insertSteps({stepForInsert()}, false, "insert step"); }));
	menu->addChild(createMenuItem("Insert a step before", "Shift+i", [=]() { insertSteps({stepForInsert()}, true, "insert step"); }));
	menu->addChild(createMenuItem("Split the step", "k", [=]() { const int i = cursor; edit("split step", 0, [&](Editor &ed) { ed.splitStep(t, i); }); }));
	menu->addChild(createMenuItem("Delete the selection", "Delete", [=]() { deleteSelection(); }));
	menu->addChild(createMenuItem("Copy", RACK_MOD_CTRL_NAME "+C", [=]() { copySelection(); }));
	menu->addChild(createMenuItem("Paste after", RACK_MOD_CTRL_NAME "+V", [=]() { insertSteps(clipboard(), false, "paste"); }));
	menu->addChild(createMenuItem("Paste over the values", RACK_MOD_CTRL_NAME "+Shift+V", [=]() { pasteOver(); }));
	menu->addChild(new MenuSeparator);
	menu->addChild(createMenuItem("New pattern after this one", "n", [=]() { newPattern(); }));
	menu->addChild(createMenuItem("Split the pattern before the cursor", "Shift+n", [=]() {
		const int pos = cursor - tr().patternStart[p];
		edit("split pattern", 0, [&](Editor &ed) { ed.splitPattern(t, p, pos); });
	}));
	menu->addChild(createMenuItem("Join with the next pattern", "j", [=]() { edit("join patterns", 0, [&](Editor &ed) { ed.joinPatterns(t, p); }); }));
	menu->addChild(createMenuItem("Delete the pattern", RACK_MOD_CTRL_NAME "+Delete", [=]() { edit("delete pattern", 0, [&](Editor &ed) { ed.deletePattern(t, p); }); }));
	for (int ab = 0; ab < 2; ab++) {
		const uint8_t bit = ab ? SMOOTH_B : SMOOTH_A;
		menu->addChild(createCheckMenuItem(ab ? "Smooth CV B over the whole pattern" : "Smooth CV A over the whole pattern", "",
			[=]() { return (m->doc->tracks[t].patternFlags[p] & bit) != 0; },
			[=]() { edit("smooth pattern", 0, [&](Editor &ed) { ed.s.tracks[t].patternFlags[p] ^= bit; }); }));
	}
	menu->addChild(new MenuSeparator);
	menu->addChild(createMenuItem("Loop the selection (one step: its pattern)", "l", [=]() { loopSelection(false); }));
	menu->addChild(createMenuItem("Clear the loop", "Shift+l", [=]() { loopSelection(true); }));
	menu->addChild(createMenuItem("Reset step here (on and off)", "p", [=]() { setPartStep(0); }));
	menu->addChild(new MenuSeparator);
	menu->addChild(createMenuItem(rack::string::f("Add the selection to group %d", group + 1), "", [=]() { groupOp(0); }));
	menu->addChild(createMenuItem(rack::string::f("Remove the selection from group %d", group + 1), "", [=]() { groupOp(1); }));
}

inline void RegistreScreen::openTrackMenu(int t) {
	if (!module)
		return;
	REGISTRE *m = module;
	Menu *menu = createMenu();
	menu->addChild(createMenuLabel(rack::string::f("Track %d", t + 1)));
	std::vector<std::string> n99;
	for (int i = 1; i <= 99; i++)
		n99.push_back(std::to_string(i));
	menu->addChild(createIndexSubmenuItem("Clock divider", n99, [=]() { return (size_t)(m->doc->tracks[t].div - 1); },
		[=](size_t i) { edit("divider", 0, [&](Editor &ed) { ed.s.tracks[t].div = (uint8_t)(i + 1); }); }));
	menu->addChild(createIndexSubmenuItem("Clock multiplier", n99, [=]() { return (size_t)(m->doc->tracks[t].mult - 1); },
		[=](size_t i) { edit("multiplier", 0, [&](Editor &ed) { ed.s.tracks[t].mult = (uint8_t)(i + 1); }); }));
	auto flagItem = [&](const char *name, uint8_t bit) {
		menu->addChild(createCheckMenuItem(name, "", [=]() { return (m->doc->tracks[t].flags & bit) != 0; },
			[=]() { edit(name, 0, [&](Editor &ed) { ed.s.tracks[t].flags ^= bit; }); }));
	};
	flagItem("Triggers instead of gates (GATE x 0.1 ms; ratchet: GATE triggers)", TRACK_TRIGGERS);
	flagItem("Smooth CV A over the whole track", SMOOTH_A);
	flagItem("Smooth CV B over the whole track", SMOOTH_B);
	flagItem("Show CV A as notes", NOTES_A);
	flagItem("Show CV B as notes", NOTES_B);
	menu->addChild(createCheckMenuItem("Armed for recording", "a", [=]() { return m->engine.armed[t].load(); },
		[=]() { m->engine.armed[t] = !m->engine.armed[t].load(); }));
	menu->addChild(createMenuItem("Clear the track (one empty pattern)", "", [=]() {
		edit("clear track", 0, [&](Editor &ed) {
			Track &k = ed.s.tracks[t];
			k.numPatterns = 1;
			k.patternLength[0] = 0;
			k.patternFlags[0] = 0;
			ed.s.layout();
		});
	}));
}

inline void RegistreScreen::openSnapshotMenu(int i) {
	REGISTRE *m = module;
	Menu *menu = createMenu();
	menu->addChild(createMenuLabel(rack::string::f("Snapshot %d", i + 1)));
	menu->addChild(createMenuItem("Load", "click", [=]() { m->loadSnapshot(i); }));
	menu->addChild(createMenuItem("Save the song here", "Shift+click", [=]() { m->saveSnapshot(i); }));
	menu->addChild(createMenuItem("Clear", "", [=]() {
		std::lock_guard<std::recursive_mutex> lock(m->docMutex);
		m->snapshots[i].clear();
		m->snapshotNames[i].clear();
	}));
	menu->addChild(createMenuLabel("Name:"));
	struct NameField : ui::TextField {
		REGISTRE *m;
		int i;
		void onChange(const ChangeEvent &e) override {
			m->snapshotNames[i] = text.substr(0, 24);
			ui::TextField::onChange(e);
		}
	};
	NameField *f = new NameField;
	f->m = m;
	f->i = i;
	f->box.size.x = 200.f;
	f->text = m->snapshotNames[i];
	f->placeholder = "a name for this snapshot";
	menu->addChild(f);
}

// Not OpaqueWidget's: a right-click this screen does not use goes on to the module's menu
inline void RegistreScreen::onButton(const ButtonEvent &e) {
	if (e.action != GLFW_PRESS)
		return;
	const HitInfo h = hit(e.pos);
	const bool shift = (e.mods & RACK_MOD_MASK) & GLFW_MOD_SHIFT;
	if (e.button == GLFW_MOUSE_BUTTON_RIGHT) {
		if (h.kind == H_GRID) {
			const int s = gridStep(h.b);
			if (s >= 0 && (s < selFirst() || s >= selFirst() + selCount()))
				moveCursor(s, false);
			openGridMenu();
			e.consume(this);
		}
		else if (h.kind == H_LANE || h.kind == H_LANEARM || h.kind == H_LANEDIV || h.kind == H_LANEMULT || h.kind == H_TRACKTAB) {
			openTrackMenu(h.a);
			e.consume(this);
		}
		else if (h.kind == H_SNAP && module) {
			openSnapshotMenu(h.a);
			e.consume(this);
		}
		return;
	}
	if (e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;
	e.consume(this);
	dragStartX = e.pos.x;
	dragKind = 0;
	dragDecided = 0;
	dragAcc = Vec();
	dragKey = ++mergeSerial;
	if (h.kind != H_CELL && h.kind != H_LIST && h.kind != H_CURVE && h.kind != H_TABLEPANE)
		commitTyping();
	switch (h.kind) {
		case H_TRACKTAB: track = h.a; moveCursor(cursor, false); break;
		case H_VIEW: view = h.a; focus = 0; break;
		case H_FOLLOW: follow = !follow; break;
		case H_LANEARM:
			if (module)
				module->engine.armed[h.a] = !module->engine.armed[h.a].load();
			break;
		case H_LANE:
			track = h.a;
			if (h.b >= 0) {
				if (follow && module) {
					module->engine.jumpUid = tr().steps[h.b].uid;
					module->engine.jumpTrack = h.a;
				}
				moveCursor(h.b, shift);
			}
			else
				moveCursor(cursor, false);
			break;
		case H_GRID: {
			focus = 0;
			const int s = gridStep(h.b);
			row = h.a;
			if (s < 0)
				break;
			const bool inside = s >= selFirst() && s < selFirst() + selCount() && selCount() > 1;
			if (shift)
				moveCursor(s, true);
			else if (!inside)
				moveCursor(s, false);
			if (row >= NUM_FIELDS && !shift) {
				toggleFlag(row);
				break;
			}
			dragKind = 1;
			break;
		}
		case H_GRIDBAR: scrollTo(e.pos.x); dragKind = 6; break;
		case H_MATHTARGET: mathTarget = h.a; break;
		case H_CELL: focus = 1; cell = h.cell; typing.clear(); dragKind = 4; break;
		case H_MATHWORD:
			switch (h.a) {
				case 0: applyMath(false); break;
				case 1: applyMath(true); break;
				case 2: { const int t = track; edit("clear math", 0, [&](Editor &ed) { ed.s.tracks[t].math.clear(); }); break; }
				case 3: reverseRow(); break;
				case 4: rotateRow(-1); break;
				case 5: rotateRow(1); break;
			}
			break;
		case H_TABLEPANE: {
			// click: the entry becomes the selection's index (on the row of its table)
			tableAB = row == 1 ? 1 : 0;
			tableIndex = h.a;
			focus = 2;
			dragKind = 5;
			const int f0 = selFirst(), n = selCount(), t = track, ab = tableAB, idx = h.a;
			if (tr().numSteps)
				edit("index from table", 0, [&](Editor &ed) {
					for (int i = f0; i < f0 + n; i++)
						ed.s.tracks[t].steps[i].v[ab ? CV_B : CV_A] = (uint8_t)idx;
				});
			break;
		}
		case H_CURVE: focus = 2; tableIndex = h.a; dragKind = 3; break;
		case H_LIST: focus = 2; tableIndex = h.a; dragKind = 5; break;
		case H_TABLEAB: tableAB = h.a; break;
		case H_REF: refSel = h.a; break;
		case H_TABLEWORD: tableWord(h.a); break;
		case H_SNAP:
			if (module) {
				if (shift)
					module->saveSnapshot(h.a);
				else
					module->loadSnapshot(h.a);
			}
			break;
		case H_GLIST: group = h.a; break;
		case H_GWORD: groupOp(h.a); break;
		case H_GMATHWORD: applyGroupMath(h.a == 1); break;
		case H_GCHANNEL: channel = h.a; break;
		case H_EUCLIDTARGET: euclidTarget = h.a; break;
		case H_RECMODE: { const int v = h.a; edit("record mode", 0, [&](Editor &ed) { ed.s.rec.mode = (uint8_t)v; }); break; }
		case H_RECFOCUS: { const int v = h.a; edit("record focus", 0, [&](Editor &ed) { ed.s.rec.focus = (uint8_t)v; }); break; }
		case H_RECWAIT: edit("wait for the first note", 0, [&](Editor &ed) { ed.s.rec.waitFirst = !ed.s.rec.waitFirst; }); break;
		case H_RECTRACK: {
			const int t = h.a;
			if (h.b == 0 && module)
				module->engine.armed[t] = !module->engine.armed[t].load();
			else if (h.b == 1 || h.b == 2) {
				const uint8_t bit = (uint8_t)(h.b == 1 ? 1 : 2);
				edit("record trigger", 0, [&](Editor &ed) { ed.s.rec.trig[t] ^= bit; });
			}
			break;
		}
		default: break;
	}
	if (dragKind == 3 || dragKind == 5)
		dragValue = tr().table[tableAB][tableIndex];
}

inline void RegistreScreen::loadTable(int r, float *out) {
	if (r < NUM_REFS)
		referenceTable(r, out);
	else
		std::memcpy(out, userTables().t[r - NUM_REFS], sizeof(float) * kTableSize);
}

inline void RegistreScreen::tableWord(int w) {
	const int t = track;
	if (w == 0 || w == 1) {        // LOAD > A, LOAD > B
		float tab[kTableSize];
		loadTable(refSel, tab);
		edit("load table", 0, [&](Editor &ed) { std::memcpy(ed.s.tracks[t].table[w], tab, sizeof(tab)); });
	}
	else if (w == 2 || w == 3) {   // SAVE A / B to the selected user table
		if (refSel < NUM_REFS)
			return;
		std::memcpy(userTables().t[refSel - NUM_REFS], tr().table[w - 2], sizeof(float) * kTableSize);
		userTables().save();
	}
	else if (w == 4) {             // ROUND to semitones
		const int ab = tableAB;
		edit("round table", 0, [&](Editor &ed) {
			for (float &v : ed.s.tracks[t].table[ab])
				v = std::round(v * 12.f) / 12.f;
		});
	}
	else if (w == 5) {             // the selected step's index
		const int ab = tableAB;
		if (tr().numSteps)
			tableIndex = tr().steps[cursor].v[ab ? CV_B : CV_A];
	}
}

inline void RegistreScreen::onDragMove(const DragMoveEvent &e) {
	if (e.button != GLFW_MOUSE_BUTTON_LEFT || !dragKind)
		return;
	const Vec d = e.mouseDelta.div(getAbsoluteZoom());
	dragAcc = dragAcc.plus(d);
	const bool fine = (APP->window->getMods() & RACK_MOD_MASK) & GLFW_MOD_SHIFT;
	const bool ctrl = (APP->window->getMods() & RACK_MOD_MASK) & RACK_MOD_CTRL;
	if (dragKind == 1 && !dragDecided) {
		if (std::fabs(dragAcc.x) > 4.f && std::fabs(dragAcc.x) > std::fabs(dragAcc.y))
			dragDecided = 2;
		else if (std::fabs(dragAcc.y) > 3.f)
			dragDecided = 1;
		else
			return;
		if (dragDecided == 2)
			dragKind = 2;
	}
	if (dragKind == 6) {
		scrollTo(dragStartX + dragAcc.x);
		return;
	}
	if (dragKind == 2) {
		// a range: the cursor follows the mouse over the grid's columns; past an edge the grid scrolls
		const int col = (int)std::floor((dragStartX + dragAcc.x - ROW_LABEL) / colW());
		if (col < 0)
			scrollBy(-1);
		else if (col >= kCols)
			scrollBy(1);
		const int s = gridStep(clamp(col, 0, kCols - 1));
		if (s >= 0)
			cursor = s;
		return;
	}
	const float per = fine ? 18.f : 6.f;
	if (dragKind == 1 || dragKind == 4) {
		int steps = 0;
		while (dragAcc.y <= -per) { steps++; dragAcc.y += per; }
		while (dragAcc.y >= per) { steps--; dragAcc.y -= per; }
		if (!steps)
			return;
		if (dragKind == 1)
			nudge(steps * (ctrl ? 12 : 1), dragKey);
		else
			cellSet(cell, steps * (ctrl ? 10 : 1), false, dragKey);
		return;
	}
	if (dragKind == 3 || dragKind == 5) {
		dragValue = clampVolts(dragValue - d.y * (fine ? 0.001f : 0.02f));
		float v = dragValue;
		if (ctrl)
			v = std::round(v * 12.f) / 12.f;
		const int t = track, ab = tableAB, i = tableIndex;
		edit("table value", dragKey, [&](Editor &ed) { ed.s.tracks[t].table[ab][i] = v; });
	}
}

inline void RegistreScreen::onHover(const HoverEvent &e) {
	hoverPos = e.pos;
	OpaqueWidget::onHover(e);
}

inline void RegistreScreen::onHoverScroll(const HoverScrollEvent &e) {
	const HitInfo h = hit(e.pos);
	// a horizontal wheel (or a trackpad) over the grid, or the wheel over its scroll bar: the grid scrolls
	if ((h.kind == H_GRID || h.kind == H_GRIDBAR) && std::fabs(e.scrollDelta.x) > std::fabs(e.scrollDelta.y)) {
		scrollBy(e.scrollDelta.x > 0 ? -2 : 2);
		e.consume(this);
		return;
	}
	if (h.kind == H_GRIDBAR) {
		scrollBy(e.scrollDelta.y > 0 ? -2 : 2);
		e.consume(this);
		return;
	}
	const int d = e.scrollDelta.y > 0 ? 1 : e.scrollDelta.y < 0 ? -1 : 0;
	if (!d)
		return;
	const int mods = APP->window->getMods() & RACK_MOD_MASK;
	const bool ctrl = mods & RACK_MOD_CTRL, shift = mods & GLFW_MOD_SHIFT;
	// one undo action for the wheel on one place
	if (e.pos.minus(wheelPos).norm() > 3.f)
		wheelKey = ++mergeSerial;
	wheelPos = e.pos;
	switch (h.kind) {
		case H_GRID: {
			const int s = gridStep(h.b);
			if (s < 0)
				return;
			row = h.a;
			if (!(s >= selFirst() && s < selFirst() + selCount()))
				moveCursor(s, false);
			if (h.a == DUR && (mods & GLFW_MOD_ALT)) {
				const int t = track, i = s;
				edit("swing", wheelKey, [&](Editor &ed) { ed.swing(t, i, d); });
			}
			else if (h.a < NUM_FIELDS)
				nudge(d * (ctrl ? 12 : 1), wheelKey);
			break;
		}
		case H_CELL: cell = h.cell; focus = 1; cellSet(cell, d * (ctrl ? 10 : 1), false, wheelKey); break;
		case H_TABLEPANE:
		case H_LIST:
		case H_CURVE: {
			const int t = track, i = h.a;
			const int ab = h.kind == H_TABLEPANE ? (row == 1 ? 1 : 0) : tableAB;
			const float step = ctrl ? 1.f / 12.f : shift ? 0.001f : 0.01f;
			edit("table value", wheelKey, [&](Editor &ed) { float &v = ed.s.tracks[t].table[ab][i]; v = clampVolts(v + d * step); });
			break;
		}
		case H_LANEDIV:
		case H_LANEMULT: {
			const int t = h.a;
			const bool div = h.kind == H_LANEDIV;
			edit(div ? "divider" : "multiplier", wheelKey, [&](Editor &ed) {
				uint8_t &v = div ? ed.s.tracks[t].div : ed.s.tracks[t].mult;
				v = (uint8_t)clamp(v + d, 1, 99);
			});
			break;
		}
		case H_PART:
			if (module)
				module->uiPart = clamp(module->uiPart.load() + d, 0, kParts - 1);
			break;
		case H_PATTERN: gotoPattern(-d); break;
		case H_GLIST: group = clamp(group - d, 0, kGroups - 1); break;
		case H_RECTRACK:
			if (h.b == 3 || h.b == 4) {
				const int t = h.a, which = h.b;
				edit("record grid", wheelKey, [&](Editor &ed) {
					uint8_t &v = which == 3 ? ed.s.rec.durQ[t] : ed.s.rec.gateQ[t];
					v = (uint8_t)clamp(v + d, 1, 99);
				});
			}
			break;
		default:
			if (view == 0 && e.pos.x >= tableX())
				tableScroll = clamp(tableScroll - d * 3, 0, kTableSize - 14);
			else if (view == 1 && e.pos.x >= LIST_X)
				tableScroll = clamp(tableScroll - d * 3, 0, kTableSize - 16);
			else
				return;
	}
	e.consume(this);
}

} // namespace registre_ui
