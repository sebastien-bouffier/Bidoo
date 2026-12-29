#pragma once
// rEgIStRE's screen (registre_ui::RegistreScreen): the user tables, the layout, the screen's state and its edits, and the
// lit buttons. Its keyboard is in RegistreScreenKeys.hpp, its mouse in RegistreScreenMouse.hpp, its drawing in
// RegistreScreenDraw.hpp. Not a standalone header: REGISTRE.cpp includes the four after its module (REGISTRE), under
// `using namespace registre;`.

// ---- User tables: eight tables kept for every patch, in Rack's user folder
namespace registre_ui {

static const int kUserTables = 8;

struct UserTables {
	float t[kUserTables][kTableSize];
	bool loaded = false;
	std::string path() { return asset::user("Bidoo/rEgIStRE-tables.json"); }
	void load() {
		if (loaded)
			return;
		loaded = true;
		for (int u = 0; u < kUserTables; u++)
			referenceTable(REF_12TET, t[u]);
		json_error_t err;
		json_t *rootJ = json_load_file(path().c_str(), 0, &err);
		if (!rootJ)
			return;
		for (int u = 0; u < kUserTables; u++) {
			json_t *a = json_array_get(json_object_get(rootJ, "tables"), u);
			for (int i = 0; a && i < kTableSize && i < (int)json_array_size(a); i++)
				t[u][i] = clampVolts((float)json_number_value(json_array_get(a, i)));
		}
		json_decref(rootJ);
	}
	void save() {
		system::createDirectories(asset::user("Bidoo"));
		json_t *rootJ = json_object();
		json_t *tables = json_array();
		for (int u = 0; u < kUserTables; u++) {
			json_t *a = json_array();
			for (int i = 0; i < kTableSize; i++)
				json_array_append_new(a, json_real(t[u][i]));
			json_array_append_new(tables, a);
		}
		json_object_set_new(rootJ, "tables", tables);
		json_dump_file(rootJ, path().c_str(), JSON_INDENT(1));
		json_decref(rootJ);
	}
};

static UserTables &userTables() {
	static UserTables u;
	u.load();
	return u;
}

static std::vector<Step> &clipboard() {
	static std::vector<Step> c;
	return c;
}

static std::shared_ptr<window::Font> monoFont() {
	return APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
}

static const NVGcolor kDim = nvgRGB(0x57, 0x53, 0x4A);       // as cOPIA's screen: what is off or secondary
static const NVGcolor kShade = nvgRGB(0x26, 0x25, 0x21);     // a selected cell, a band
static const NVGcolor kLine = nvgRGB(0x33, 0x32, 0x2D);

// The screen's layout, px from its top left. It is 760 x 233 (the panel's screen, tools/panels/registre.py)
static constexpr float HEAD = 14.f;
static constexpr float LANE_Y = 16.f, LANE_H = 11.f, LANE_LABEL = 60.f;
static constexpr float GRID_Y = 66.f, ROW_LABEL = 30.f;
static constexpr int kCols = 24;                                // steps shown at once
static constexpr int kRows = 8;                                 // CV A, CV B, DUR, GATE, SMOOTH A, SMOOTH B, RATCHET, GROUP
static constexpr int ROW_GROUP = 7;
static const float kRowH[kRows] = {22.f, 13.f, 16.f, 16.f, 9.f, 9.f, 9.f, 9.f};
static const char *kRowName[kRows] = {"CV A", "CV B", "DUR", "GATE", "SM A", "SM B", "RTCH", "GRP"};
static constexpr float MATH_Y = 184.f;
static constexpr float TABLE_PANE_W = 108.f;
// a block of transform cells: four fields of five settings
static constexpr float CELL_W = 14.f, FIELD_W = 74.f, CELLS_H = 34.f;
// TABLES view
static constexpr float CURVE_X = 34.f, CURVE_Y = 26.f, CURVE_W = 420.f, CURVE_H = 150.f;
static constexpr float REF_X = 470.f, LIST_X = 560.f, SNAP_Y = 206.f;
// GROUPS view
static constexpr float GLIST_W = 100.f, G_X = 110.f;
static constexpr float G_SEL_Y = 20.f, G_MATH_Y = 62.f, G_BUS_Y = 102.f, G_HIGH_Y = 128.f, G_SLOPE_Y = 168.f, GLIST_Y = 26.f;

static float rowTop(int r) {
	float y = GRID_Y;
	for (int i = 0; i < r; i++)
		y += kRowH[i];
	return y;
}
static float gridBottom() { return rowTop(kRows); }

// Transform cells: per field, RND, x/÷, JIT, +, QNT
static const char *kOpName[5] = {"RND", "x", "JIT", "+", "QNT"};
static const char *kFieldName[4] = {"CV A", "CV B", "DUR", "GATE"};

static int8_t &opRef(Transform &m, int f, int op) {
	switch (op) {
		case 0: return m.rd[f];
		case 1: return m.g[f];
		case 2: return m.jt[f];
		case 3: return m.add[f];
		default: return m.qt[f];
	}
}
static void opRange(int op, int &lo, int &hi) {
	lo = (op == 1 || op == 3) ? -99 : (op == 4 ? 1 : 0);
	hi = 99;
}
static std::string opText(int op, int v) {
	if (op == 1)
		return v >= 1 ? rack::string::f("x%d", v) : v == 0 ? "x0" : rack::string::f("/%d", -v);
	if (op == 3)
		return rack::string::f("%+d", v);
	return rack::string::f("%d", v);
}
// x/÷ steps over -1: ..., /3, /2, x0, x1, x2, ...
static int opStep(int op, int v, int d) {
	int lo, hi;
	opRange(op, lo, hi);
	if (op == 1) {
		int k = v <= -2 ? v + 1 : v;        // /2 -> -1, x0 -> 0, x1 -> 1
		k = clamp(k + d, -98, 99);
		return k <= -1 ? k - 1 : k;
	}
	return clamp(v + d, lo, hi);
}
// Slopes step finely near 0 and coarsely far from it
static float slopeStep(float v, int d) {
	const float a = std::fabs(v + (d > 0 ? 1e-4f : -1e-4f));
	const float inc = a < 1.f ? 0.01f : a < 10.f ? 0.1f : 1.f;
	return clamp(std::round((v + d * inc) / inc) * inc, -99.f, 99.f);
}

// Which value a cell edits
enum CellKind { C_NONE, C_TRACK_MATH, C_GROUP_MATH, C_HIGH, C_LOW, C_SLOPE, C_EUCLID_N, C_EUCLID_M };
struct Cell {
	int kind = C_NONE, field = 0, op = 0;
	bool operator==(const Cell &o) const { return kind == o.kind && field == o.field && op == o.op; }
};

struct RegistreScreen : OpaqueWidget {
	REGISTRE *module = nullptr;

	// what the screen points at; not saved, except through the module (uiPart)
	int view = 0;              // 0 STEPS, 1 TABLES, 2 GROUPS, 3 REC
	int track = 0;
	int cursor = 0, anchor = 0; // step indices in the track: the selection is between them
	int row = 0;
	int scroll = 0;            // first step shown of the cursor's pattern
	bool follow = false;
	int mathTarget = 0;        // 0 the selection, 1 its pattern, 2 the track, 3 the shown part's loop
	int group = 0, channel = 0;
	int euclidN = 4, euclidM = 16, euclidTarget = 0;   // E(N, M) over the pattern (0) or the track (1)
	int groupClip = -1;        // a copied group selection
	int tableAB = 0, tableIndex = 48, tableScroll = 41;
	int refSel = 0;
	int focus = 0;             // where typing goes: 0 the grid, 1 a cell, 2 a table entry
	Cell cell;                 // the cell being typed into
	std::string typing;
	int mergeSerial = 1000;    // keys for merged undo actions: one per drag or per cell under the wheel
	int wheelKey = 0;
	Vec wheelPos, hoverPos;
	// a drag
	int dragKind = 0;          // 0 none, 1 grid value, 2 grid range, 3 table point, 4 cell, 5 list entry
	Vec dragAcc;
	float dragStartX = 0.f;
	int dragKey = 0;
	int dragDecided = 0;
	float dragValue = 0.f;

	std::unique_ptr<Song> preview;

	RegistreScreen() {
		preview.reset(new Song);
		Track &k = preview->tracks[0];
		static const int notes[16] = {48, 51, 55, 58, 60, 58, 55, 53, 51, 48, 46, 43, 48, 48, 55, 60};
		for (int i = 0; i < 16; i++) {
			k.steps[i].v[CV_A] = (uint8_t)notes[i];
			k.steps[i].v[DUR] = (uint8_t)(i % 5 == 4 ? 8 : 4);
			k.steps[i].v[GATE] = (uint8_t)(1 + i % 3);
		}
		k.steps[2].flags = SMOOTH_A;
		k.steps[4].flags = RATCHET;
		k.steps[8].groups = k.steps[12].groups = 1;
		preview->layout();
	}

	float W() const { return box.size.x; }
	float tableX() const { return W() - TABLE_PANE_W; }
	float gridW() const { return W() - TABLE_PANE_W - 6.f; }
	float colW() const { return (gridW() - ROW_LABEL) / kCols; }

	Song &song() { return module ? *module->doc : *preview; }
	Track &tr() { return song().tracks[track]; }
	int selFirst() { return std::min(cursor, anchor); }
	int selCount() { return std::abs(cursor - anchor) + 1; }

	void clampCursor() {
		const int n = tr().numSteps;
		cursor = clamp(cursor, 0, std::max(0, n - 1));
		anchor = clamp(anchor, 0, std::max(0, n - 1));
	}
	int curPattern() {
		Track &k = tr();
		if (k.numSteps == 0)
			return 0;
		return k.stepPattern[clamp(cursor, 0, k.numSteps - 1)];
	}
	// the pattern shown: the cursor's, or an empty one picked with PgUp/PgDn
	int shownPattern = 0;
	void syncPattern() {
		Track &k = tr();
		if (k.numSteps > 0)
			shownPattern = curPattern();
		shownPattern = clamp(shownPattern, 0, std::max(0, k.numPatterns - 1));
		if (k.numPatterns == 0)
			return;
		const int ps = k.patternStart[shownPattern], pl = k.patternLength[shownPattern];
		const int pos = cursor - ps;
		if (cursor != syncedCursor || shownPattern != syncedPattern || track != syncedTrack) {
			if (pos < scroll)
				scroll = pos;
			if (pos >= scroll + kCols)
				scroll = pos - kCols + 1;
			syncedCursor = cursor;
			syncedPattern = shownPattern;
			syncedTrack = track;
		}
		scroll = clamp(scroll, 0, std::max(0, pl - kCols));
	}
	int syncedCursor = -1, syncedPattern = -1, syncedTrack = -1;

	// The grid's scroll bar, under the step numbers: the window centred where the mouse is
	void scrollTo(float x) {
		Track &k = tr();
		if (k.numPatterns == 0)
			return;
		const int pl = k.patternLength[shownPattern];
		const float frac = (x - ROW_LABEL) / (gridW() - ROW_LABEL);
		scroll = clamp((int)std::lround(frac * pl - kCols * 0.5f), 0, std::max(0, pl - kCols));
	}
	void scrollBy(int d) {
		Track &k = tr();
		if (k.numPatterns == 0)
			return;
		scroll = clamp(scroll + d, 0, std::max(0, k.patternLength[shownPattern] - kCols));
	}

	void moveCursor(int to, bool extend) {
		cursor = to;
		clampCursor();
		if (!extend)
			anchor = cursor;
		syncPattern();
	}

	template <typename F>
	void edit(const char *name, int mergeKey, F f) {
		if (!module)
			return;
		module->edit(name, mergeKey, f);
		clampCursor();
		syncPattern();
	}

	// ---- values
	void nudge(int d, int key = 0) {
		const int f0 = selFirst(), n = selCount(), r = row, t = track, g = group;
		edit("change values", key, [&](Editor &ed) {
			for (int i = f0; i < f0 + n && i < ed.s.tracks[t].numSteps; i++) {
				Step &st = ed.s.tracks[t].steps[i];
				if (r == ROW_GROUP)
					ed.setMembers(t, i, 1, g, d > 0);
				else
					Editor::setRowValue(st, r, r < NUM_FIELDS ? Editor::rowValue(st, r) + d : (d > 0));
			}
		});
	}
	void setValue(int v) {
		const int f0 = selFirst(), n = selCount(), r = row, t = track, g = group;
		edit("set values", 0, [&](Editor &ed) {
			if (r == ROW_GROUP) {
				ed.setMembers(t, f0, n, g, v != 0);
				return;
			}
			for (int i = f0; i < f0 + n && i < ed.s.tracks[t].numSteps; i++)
				Editor::setRowValue(ed.s.tracks[t].steps[i], r, v);
		});
	}
	void toggleFlag(int r) {
		const int f0 = selFirst(), n = selCount(), t = track, g = group;
		if (!tr().numSteps)
			return;
		if (r == ROW_GROUP) {
			const bool in = !(tr().steps[cursor].groups & (1 << g));
			edit(in ? "add to group" : "remove from group", 0, [&](Editor &ed) { ed.setMembers(t, f0, n, g, in); });
			return;
		}
		const int v = !Editor::rowValue(tr().steps[cursor], r);
		edit("toggle", 0, [&](Editor &ed) {
			for (int i = f0; i < f0 + n && i < ed.s.tracks[t].numSteps; i++)
				Editor::setRowValue(ed.s.tracks[t].steps[i], r, v);
		});
	}

	// ---- steps and patterns
	Step stepForInsert() {
		Track &k = tr();
		if (k.numSteps > 0)
			return k.steps[clamp(cursor, 0, k.numSteps - 1)];
		Step s;
		s.v[CV_A] = (uint8_t)nearestIndex(k.table[0], 0.f);
		s.v[CV_B] = (uint8_t)nearestIndex(k.table[1], 0.f);
		return s;
	}
	void insertSteps(const std::vector<Step> &steps, bool before, const char *name) {
		if (steps.empty())
			return;
		Track &k = tr();
		const int t = track;
		int p, pos;
		if (k.numSteps == 0 || k.patternLength[shownPattern] == 0) {
			p = shownPattern;
			pos = 0;
			if (k.numPatterns == 0) {
				edit(name, 0, [&](Editor &ed) { ed.insertPattern(t, 0, steps.data(), (int)steps.size()); });
				moveCursor(0, false);
				return;
			}
		}
		else {
			p = curPattern();
			pos = (before ? selFirst() : std::max(cursor, anchor) + 1) - k.patternStart[p];
		}
		const int at = k.patternStart[p] + pos;
		edit(name, 0, [&](Editor &ed) { ed.insertSteps(t, p, pos, steps.data(), (int)steps.size()); });
		cursor = at + (int)steps.size() - 1;
		anchor = at;
		clampCursor();
		syncPattern();
	}
	void deleteSelection() {
		const int f0 = selFirst(), n = selCount(), t = track;
		if (tr().numSteps == 0)
			return;
		edit("delete steps", 0, [&](Editor &ed) { ed.deleteSteps(t, f0, n); });
		moveCursor(f0, false);
	}
	void copySelection() {
		Track &k = tr();
		clipboard().clear();
		for (int i = selFirst(); i < selFirst() + selCount() && i < k.numSteps; i++)
			clipboard().push_back(k.steps[i]);
	}
	void pasteOver() {
		const std::vector<Step> c = clipboard();
		const int f0 = cursor, t = track;
		edit("paste values", 0, [&](Editor &ed) {
			Track &k = ed.s.tracks[t];
			for (size_t j = 0; j < c.size() && f0 + (int)j < k.numSteps; j++) {
				const uint32_t uid = k.steps[f0 + j].uid;
				k.steps[f0 + j] = c[j];
				k.steps[f0 + j].uid = uid;
			}
		});
	}
	void newPattern() {
		const int t = track, p = tr().numPatterns ? curPattern() + 1 : 0;
		Step s = stepForInsert();
		edit("new pattern", 0, [&](Editor &ed) { ed.insertPattern(t, p, &s, 1); });
		moveCursor(tr().patternStart[std::min(p, (int)tr().numPatterns - 1)], false);
	}
	void gotoPattern(int d) {
		Track &k = tr();
		if (k.numPatterns == 0)
			return;
		const int p = clamp(shownPattern + d, 0, k.numPatterns - 1);
		shownPattern = p;
		scroll = 0;
		if (k.patternLength[p] > 0)
			moveCursor(k.patternStart[p], false);
	}

	// ---- loops and reset steps of the part shown
	void setPartStep(int which) {      // 0 reset, 1 loop start, 2 loop end
		if (!module || tr().numSteps == 0)
			return;
		const int part = module->uiPart.load(), t = track;
		const uint32_t uid = tr().steps[which == 2 ? std::max(cursor, anchor) : selFirst()].uid;
		edit(which == 0 ? "reset step" : "loop point", 0, [&](Editor &ed) {
			uint32_t &u = which == 0 ? ed.s.parts[part].reset[t] : which == 1 ? ed.s.parts[part].loopStart[t] : ed.s.parts[part].loopEnd[t];
			u = (u == uid) ? 0 : uid;
		});
	}
	void loopSelection(bool clear) {
		if (!module || tr().numSteps == 0)
			return;
		const int part = module->uiPart.load(), t = track;
		int a = selFirst(), b = std::max(cursor, anchor);
		if (a == b && !clear) {       // one step: its pattern
			const int p = curPattern();
			a = tr().patternStart[p];
			b = a + tr().patternLength[p] - 1;
		}
		const uint32_t ua = tr().steps[a].uid, ub = tr().steps[b].uid;
		edit(clear ? "clear loop" : "loop", 0, [&](Editor &ed) {
			Part &pt = ed.s.parts[part];
			const bool same = pt.loopStart[t] == ua && pt.loopEnd[t] == ub;
			pt.loopStart[t] = (clear || same) ? 0 : ua;
			pt.loopEnd[t] = (clear || same) ? 0 : ub;
		});
	}

	// ---- MATH and the row operations, on the target
	void target(int &first, int &n) {
		Track &k = tr();
		if (mathTarget == 2) {
			first = 0;
			n = k.numSteps;
		}
		else if (mathTarget == 1 && k.numSteps) {
			first = k.patternStart[curPattern()];
			n = k.patternLength[curPattern()];
		}
		else if (mathTarget == 3 && k.numSteps) {
			// the shown part's loop: its start (or the first step) to its end (or the last)
			const int part = module ? module->uiPart.load() : 1;
			const int ls = song().partLoopStart[part][track], le = song().partLoopEnd[part][track];
			first = std::max(0, ls);
			n = (le >= 0 ? le : k.numSteps - 1) - first + 1;
			if (n < 1)
				n = 0;
		}
		else {
			first = selFirst();
			n = selCount();
		}
	}
	void applyMath(bool inverted) {
		int f0, n;
		target(f0, n);
		const int t = track;
		edit(inverted ? "math (inverted)" : "math", 0, [&](Editor &ed) {
			const Transform m = inverted ? ed.s.tracks[t].math.inverted() : ed.s.tracks[t].math;
			ed.applyMath(t, f0, n, m);
		});
	}
	void applyGroupMath(bool inverted) {
		const int t = track, g = group;
		edit(inverted ? "group math (inverted)" : "group math", 0, [&](Editor &ed) {
			const Transform m = inverted ? ed.s.groups[g].math.inverted() : ed.s.groups[g].math;
			ed.applyMath(t, 0, ed.s.tracks[t].numSteps, m, g);
		});
	}
	void reverseRow() {
		int f0, n;
		target(f0, n);
		const int t = track, r = row;
		if (r == ROW_GROUP)
			return;
		edit("reverse", 0, [&](Editor &ed) { ed.reverse(t, f0, n, r); });
	}
	void rotateRow(int dir) {
		int f0, n;
		target(f0, n);
		const int t = track, r = row, g = group;
		if (r == ROW_GROUP) {
			edit("rotate group", 0, [&](Editor &ed) { ed.rotateMembers(t, g, dir); });
			return;
		}
		edit("rotate", 0, [&](Editor &ed) { ed.rotate(t, f0, n, r, dir); });
	}

	// ---- cells: transforms, slopes, the Euclidean mask
	int cellValue(const Cell &c) {
		Song &s = song();
		switch (c.kind) {
			case C_TRACK_MATH: return opRef(s.tracks[track].math, c.field, c.op);
			case C_GROUP_MATH: return opRef(s.groups[group].math, c.field, c.op);
			case C_HIGH: return opRef(s.groups[group].high[channel], c.field, c.op);
			case C_LOW: return opRef(s.groups[group].low[channel], c.field, c.op);
			case C_EUCLID_N: return euclidN;
			case C_EUCLID_M: return euclidM;
			default: return 0;
		}
	}
	void cellSet(const Cell &c, int d, bool absolute, int key) {
		if (c.kind == C_EUCLID_N) {
			euclidN = clamp(absolute ? d : euclidN + d, 0, euclidM);
			return;
		}
		if (c.kind == C_EUCLID_M) {
			euclidM = clamp(absolute ? d : euclidM + d, 1, 99);
			euclidN = std::min(euclidN, euclidM);
			return;
		}
		const int t = track, g = group, ch = channel;
		if (c.kind == C_SLOPE) {
			edit("slope", key, [&](Editor &ed) {
				float &v = ed.s.groups[g].slope[ch][c.field];
				v = absolute ? clamp(d / 100.f, -99.f, 99.f) : slopeStep(v, d);
			});
			return;
		}
		edit(c.kind == C_TRACK_MATH ? "math setting" : "group setting", key, [&](Editor &ed) {
			Transform &m = c.kind == C_TRACK_MATH ? ed.s.tracks[t].math : c.kind == C_GROUP_MATH ? ed.s.groups[g].math
				: c.kind == C_HIGH ? ed.s.groups[g].high[ch] : ed.s.groups[g].low[ch];
			int8_t &v = opRef(m, c.field, c.op);
			int lo, hi;
			opRange(c.op, lo, hi);
			v = (int8_t)(absolute ? clamp(d, lo, hi) : opStep(c.op, v, d));
		});
	}

	void commitTyping() {
		if (typing.empty())
			return;
		const std::string s = typing;
		typing.clear();
		if (focus == 2) {
			float v;
			if (parseVoltsOrNote(s.c_str(), v)) {
				const int t = track, ab = tableAB, i = tableIndex;
				edit("table value", 0, [&](Editor &ed) { ed.s.tracks[t].table[ab][i] = v; });
			}
			return;
		}
		if (focus == 1 && cell.kind == C_SLOPE) {
			char *end;
			const double v = std::strtod(s.c_str(), &end);
			if (end != s.c_str())
				cellSet(cell, (int)std::lround(v * 100.0), true, 0);
			return;
		}
		char *end;
		const long v = std::strtol(s.c_str(), &end, 10);
		if (end == s.c_str())
			return;
		if (focus == 1 && cell.kind != C_NONE) {
			cellSet(cell, (int)v, true, 0);
			return;
		}
		setValue((int)v);
	}

	// ---- groups: the selection tools, on the shown track
	void groupOp(int op) {
		const int t = track, g = group;
		switch (op) {
			case 0: { const int f0 = selFirst(), n = selCount(); edit("add to group", 0, [&](Editor &ed) { ed.setMembers(t, f0, n, g, true); }); break; }
			case 1: { const int f0 = selFirst(), n = selCount(); edit("remove from group", 0, [&](Editor &ed) { ed.setMembers(t, f0, n, g, false); }); break; }
			case 2: edit("invert group", 0, [&](Editor &ed) { ed.invertMembers(t, 0, ed.s.tracks[t].numSteps, g); }); break;
			case 3: edit("rotate group", 0, [&](Editor &ed) { ed.rotateMembers(t, g, -1); }); break;
			case 4: edit("rotate group", 0, [&](Editor &ed) { ed.rotateMembers(t, g, 1); }); break;
			case 5: edit("clear group", 0, [&](Editor &ed) { ed.setMembers(t, 0, ed.s.tracks[t].numSteps, g, false); }); break;
			case 6: groupClip = g; break;
			case 7:
				if (groupClip >= 0 && groupClip != g) {
					const int src = groupClip;
					edit("paste group", 0, [&](Editor &ed) { ed.unionMembers(t, src, g); });
				}
				break;
			case 8: {
				Track &k = tr();
				int f0 = 0, n = k.numSteps;
				if (euclidTarget == 0 && k.numPatterns) {
					f0 = k.patternStart[curPattern()];
					n = k.patternLength[curPattern()];
				}
				const int hits = euclidN, len = euclidM;
				edit("euclidean group", 0, [&](Editor &ed) { ed.euclidMembers(t, f0, n, g, hits, len); });
				break;
			}
			case 9: edit("clear group settings", 0, [&](Editor &ed) { ed.s.groups[g] = Group(); }); break;
		}
	}

	// ---- keyboard, in RegistreScreenKeys.hpp: control keys in onSelectKey, characters in onSelectText (so that any
	// keyboard layout types the right ones)
	void onSelectKey(const SelectKeyEvent &e) override;
	void onSelectText(const SelectTextEvent &e) override;

	// ---- mouse, in RegistreScreenMouse.hpp
	enum Hit { H_NONE, H_TRACKTAB, H_VIEW, H_FOLLOW, H_PART, H_PATTERN, H_LANE, H_LANEARM, H_LANEDIV, H_LANEMULT, H_GRID, H_CELL,
		H_MATHWORD, H_MATHTARGET, H_TABLEPANE, H_CURVE, H_REF, H_LIST, H_TABLEWORD, H_SNAP, H_TABLEAB,
		H_GLIST, H_GWORD, H_GMATHWORD, H_GCHANNEL, H_EUCLIDTARGET, H_RECMODE, H_RECFOCUS, H_RECWAIT, H_RECTRACK, H_GRIDBAR };
	struct HitInfo {
		int kind = H_NONE;
		int a = 0, b = 0;
		Cell cell;
	};
	static bool cellsHit(Vec p, float x, float y, int &field, int &op);
	HitInfo hit(Vec p);
	HitInfo hitTables(Vec p);
	HitInfo hitGroups(Vec p);
	HitInfo hitRec(Vec p);
	int gridStep(int col);
	static int64_t laneTotal(const Track &k);
	int laneStepAt(int t, float x);
	void openGridMenu();
	void openTrackMenu(int t);
	void openSnapshotMenu(int i);
	void onButton(const ButtonEvent &e) override;
	void loadTable(int r, float *out);
	void tableWord(int w);
	void onDragMove(const DragMoveEvent &e) override;
	void onHover(const HoverEvent &e) override;
	void onHoverScroll(const HoverScrollEvent &e) override;

	// ---- each frame and drawing, in RegistreScreenDraw.hpp
	void step() override;
	void text(NVGcontext *vg, float x, float y, const std::string &s, int align, NVGcolor c, float size = 9.f);
	void rect(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c);
	void frame(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c, float sw = 1.f);
	const int LM = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, CM = NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, RM = NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE;
	void draw(const DrawArgs &args) override;
	void drawLayer(const DrawArgs &args, int layer) override;
	void drawContent(NVGcontext *vg);
	bool selected() { return APP->event->getSelectedWidget() == this; }
	void drawHeader(NVGcontext *vg);
	void drawLanes(NVGcontext *vg);
	void drawGrid(NVGcontext *vg);
	void drawCells(NVGcontext *vg, float x, float y, const Transform &m, int kind, bool labels = true);
	void drawMath(NVGcontext *vg);
	void drawTablePane(NVGcontext *vg);
	void drawTables(NVGcontext *vg);
	void drawGroups(NVGcontext *vg);
	void drawRec(NVGcontext *vg);
};

// HOLD's and COMMIT's buttons, GO's, REC's: lit while a commit or a part waits, or while recording
struct RegistreButton : BidooRoundButton {
	std::function<bool()> lit;
	void draw(const DrawArgs &args) override {
		const float c = box.size.x / 2;
		engine::ParamQuantity *pq = getParamQuantity();
		bool on = pq && pq->getValue() > 0.5f;
		if (lit)
			on = on || lit();
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, c, c, c - 0.5f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, c, c, c * inner);
		nvgFillColor(args.vg, on ? theme::kLitOrange : theme::kButtonWhite);
		nvgFill(args.vg);
	}
};

} // namespace registre_ui
