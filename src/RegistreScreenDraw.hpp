#pragma once
// rEgIStRE's screen (RegistreScreen.hpp), each frame (what recording moved) and its drawing.
// Not a standalone header: REGISTRE.cpp includes it after RegistreScreen.hpp.
#include "RegistreScreen.hpp"

namespace registre_ui {

inline void RegistreScreen::step() {
	if (module) {
		// recording moved the cursor
		if (module->cursorMoved[track]) {
			module->cursorMoved[track] = false;
			const int i = tr().indexOf(module->editUid[track]);
			if (i >= 0)
				moveCursor(i, false);
		}
		if (follow) {
			const uint32_t uid = module->engine.shownUid[track].load();
			const int i = tr().indexOf(uid);
			if (i >= 0) {
				cursor = anchor = i;
				syncPattern();
			}
		}
		if (tr().numSteps)
			module->editUid[track] = tr().steps[clamp(cursor, 0, tr().numSteps - 1)].uid;
	}
	if (focus == 2) {
		if (tableIndex < tableScroll)
			tableScroll = tableIndex;
		const int rows = view == 0 ? 14 : 16;
		if (tableIndex >= tableScroll + rows)
			tableScroll = tableIndex - rows + 1;
	}
	OpaqueWidget::step();
}

inline void RegistreScreen::text(NVGcontext *vg, float x, float y, const std::string &s, int align, NVGcolor c, float size) {
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, c);
	nvgText(vg, x, y, s.c_str(), nullptr);
}

inline void RegistreScreen::rect(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c) {
	nvgBeginPath(vg);
	nvgRect(vg, x, y, w, h);
	nvgFillColor(vg, c);
	nvgFill(vg);
}

inline void RegistreScreen::frame(NVGcontext *vg, float x, float y, float w, float h, NVGcolor c, float sw) {
	nvgBeginPath(vg);
	nvgRect(vg, x + 0.5f, y + 0.5f, w - 1.f, h - 1.f);
	nvgStrokeColor(vg, c);
	nvgStrokeWidth(vg, sw);
	nvgStroke(vg);
}

inline void RegistreScreen::draw(const DrawArgs &args) {
	nvgBeginPath(args.vg);
	nvgRoundedRect(args.vg, 0, 0, box.size.x, box.size.y, 3.f);
	nvgFillColor(args.vg, theme::kScreenBlack);
	nvgFill(args.vg);
	if (!module)
		drawContent(args.vg);
}

inline void RegistreScreen::drawLayer(const DrawArgs &args, int layer) {
	if (layer == 1 && module) {
		std::lock_guard<std::recursive_mutex> lock(module->docMutex);
		drawContent(args.vg);
	}
	OpaqueWidget::drawLayer(args, layer);
}

inline void RegistreScreen::drawContent(NVGcontext *vg) {
	std::shared_ptr<window::Font> f = monoFont();
	if (!f)
		return;
	nvgFontFaceId(vg, f->handle);
	clampCursor();
	syncPattern();
	drawHeader(vg);
	if (view == 0) {
		drawLanes(vg);
		drawGrid(vg);
		drawMath(vg);
		drawTablePane(vg);
	}
	else if (view == 1)
		drawTables(vg);
	else if (view == 2)
		drawGroups(vg);
	else
		drawRec(vg);
}

inline void RegistreScreen::drawHeader(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow, O = theme::kLitOrange;
	for (int t = 0; t < kTracks; t++) {
		const bool gate = module && module->outputs[REGISTRE::GATE_OUTPUTS + t].getVoltage() > 1.f;
		text(vg, 4.f + 12.f * t, 7.f, std::to_string(t + 1), LM, t == track ? Y : gate ? O : kDim, 10.f);
	}
	Track &k = tr();
	text(vg, 56.f, 7.f, rack::string::f("PAT %02d/%02d", shownPattern + 1, std::max<int>(1, k.numPatterns)), LM, Y);
	const int inPat = k.numSteps ? cursor - k.patternStart[curPattern()] + 1 : 0;
	text(vg, 128.f, 7.f, rack::string::f("STEP %02d/%02d", inPat, k.numPatterns ? k.patternLength[shownPattern] : 0), LM, Y);
	const int part = module ? module->uiPart.load() : 1;
	const int playing = module ? module->engine.shownPart.load() : 1;
	const int pending = module ? module->engine.shownPending.load() : -1;
	text(vg, 230.f, 7.f, part == 0 ? "PART STOP" : rack::string::f("PART %02d", part), LM, Y);
	std::string pl = playing == 0 ? "> STOP" : rack::string::f("> %02d", playing);
	if (pending >= 0)
		pl += rack::string::f(" > %02d", pending);
	text(vg, 288.f, 7.f, pl, LM, pending >= 0 ? O : kDim);
	text(vg, 374.f, 7.f, "FOLLOW", LM, follow ? O : kDim);
	const bool blink = std::fmod(system::getTime(), 0.5) < 0.25;
	if (module && module->hold) {
		const bool waiting = module->engine.shownCommitPending.load();
		if (!waiting || blink)
			text(vg, 420.f, 7.f, waiting ? "COMMIT.." : "HOLD", LM, O);
	}
	if (module && module->engine.shownResetPending.load() && blink)
		text(vg, 470.f, 7.f, "RESET..", LM, O);
	if (module && module->engine.shownRecording.load())
		text(vg, 520.f, 7.f, "REC", LM, O);
	static const char *views[4] = {"STEPS", "TABLES", "GROUPS", "REC"};
	for (int v = 0; v < 4; v++)
		text(vg, W() - 210.f + 52.f * v, 7.f, views[v], LM, view == v ? Y : kDim);
	if (selected())
		rect(vg, 0, HEAD - 1.f, W(), 0.6f, kDim);
}

inline void RegistreScreen::drawLanes(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow;
	const float w = W() - LANE_LABEL - 2.f;
	const int part = module ? module->uiPart.load() : 1;
	for (int t = 0; t < kTracks; t++) {
		const Track &k = song().tracks[t];
		const float y = LANE_Y + t * LANE_H;
		const NVGcolor lc = t == track ? Y : kDim;
		const bool armed = module && module->engine.armed[t].load();
		text(vg, 3.f, y + LANE_H / 2, std::to_string(t + 1), LM, lc, 9.f);
		nvgBeginPath(vg);
		nvgCircle(vg, 16.f, y + LANE_H / 2, 2.2f);
		nvgFillColor(vg, armed ? theme::kLitOrange : kLine);
		nvgFill(vg);
		text(vg, 22.f, y + LANE_H / 2, rack::string::f("/%d", k.div), LM, k.div > 1 ? Y : kDim, 8.f);
		text(vg, 40.f, y + LANE_H / 2, rack::string::f("x%d", k.mult), LM, k.mult > 1 ? Y : kDim, 8.f);
		rect(vg, LANE_LABEL, y + 0.5f, w, LANE_H - 1.f, t == track ? kShade : nvgRGB(0x12, 0x12, 0x10));
		const int64_t total = laneTotal(k);
		const float sc = w / total;
		int64_t pos = 0;
		const int playUid = module ? (int)module->engine.shownUid[t].load() : -1;
		float playX = -1.f;
		float lo = 1e9f, hi = -1e9f;
		for (int i = 0; i < k.numSteps; i++) {
			const float v = k.table[0][k.steps[i].v[CV_A]];
			lo = std::min(lo, v);
			hi = std::max(hi, v);
		}
		const float range = std::max(0.5f, hi - lo);
		// gates, pattern ticks, the play cursor
		for (int i = 0; i < k.numSteps; i++) {
			const Step &st = k.steps[i];
			const float x0 = LANE_LABEL + pos * sc, x1 = LANE_LABEL + (pos + st.v[DUR]) * sc;
			if (st.v[GATE] > 0 && st.v[DUR] > 0)
				rect(vg, x0, y + LANE_H - 3.f, std::max(0.6f, std::min(x1, LANE_LABEL + (pos + std::min(st.v[GATE], st.v[DUR])) * sc) - x0 - 0.3f), 1.6f, theme::kKeyWhite);
			if ((int)st.uid == playUid)
				playX = LANE_LABEL + (pos + std::min<int>(st.v[DUR], module->engine.shownPulse[t].load())) * sc;
			if (k.numPatterns && i == k.patternStart[k.stepPattern[i]] && i > 0)
				rect(vg, x0, y + 0.5f, 0.6f, 2.5f, kDim);
			pos += st.v[DUR];
		}
		// CV A as a line, in a path of its own (the gates above are rectangles)
		nvgBeginPath(vg);
		bool first = true;
		pos = 0;
		for (int i = 0; i < k.numSteps; i++) {
			const Step &st = k.steps[i];
			const float x0 = LANE_LABEL + pos * sc, x1 = LANE_LABEL + (pos + st.v[DUR]) * sc;
			const float yy = y + LANE_H - 4.f - (k.table[0][st.v[CV_A]] - lo) / range * (LANE_H - 6.f);
			if (st.v[DUR] > 0) {
				if (first)
					nvgMoveTo(vg, x0, yy);
				else
					nvgLineTo(vg, x0, yy);
				nvgLineTo(vg, x1, yy);
				first = false;
			}
			pos += st.v[DUR];
		}
		nvgStrokeColor(vg, theme::kWavePink);
		nvgStrokeWidth(vg, 1.f);
		nvgStroke(vg);
		// the shown part's loop and reset step
		auto xOf = [&](int idx, bool end) {
			int64_t p = 0;
			for (int i = 0; i < idx + (end ? 1 : 0) && i < k.numSteps; i++)
				p += k.steps[i].v[DUR];
			return LANE_LABEL + p * sc;
		};
		const int ls = song().partLoopStart[part][t], le = song().partLoopEnd[part][t], rs = song().partReset[part][t];
		if (ls >= 0 || le >= 0) {
			const float a = xOf(std::max(0, ls), false), b = le >= 0 ? xOf(le, true) : LANE_LABEL + w;
			rect(vg, a, y + 0.5f, b - a, 1.2f, t == track ? Y : kDim);
			rect(vg, a, y + 0.5f, 1.f, 4.f, t == track ? Y : kDim);
			rect(vg, b - 1.f, y + 0.5f, 1.f, 4.f, t == track ? Y : kDim);
		}
		if (rs >= 0) {
			const float a = xOf(rs, false);
			nvgBeginPath(vg);
			nvgMoveTo(vg, a, y + LANE_H - 1.f);
			nvgLineTo(vg, a + 4.f, y + LANE_H - 1.f);
			nvgLineTo(vg, a, y + LANE_H - 5.f);
			nvgClosePath(vg);
			nvgFillColor(vg, theme::kLitOrange);
			nvgFill(vg);
		}
		// the shown pattern on the selected track, and the play cursor
		if (t == track && k.numPatterns) {
			const int p = shownPattern;
			const float a = xOf(k.patternStart[p], false), b = xOf(k.patternStart[p] + k.patternLength[p] - 1, true);
			nvgBeginPath(vg);
			nvgRect(vg, a + 0.5f, y + 0.5f, std::max(1.f, b - a - 1.f), LANE_H - 1.f);
			nvgStrokeColor(vg, Y);
			nvgStrokeWidth(vg, 0.8f);
			nvgStroke(vg);
		}
		if (playX >= 0.f)
			rect(vg, playX - 0.5f, y + 0.5f, 1.f, LANE_H - 1.f, theme::kButtonWhite);
	}
}

inline void RegistreScreen::drawGrid(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow, O = theme::kLitOrange;
	Track &k = tr();
	const float cw = colW();
	for (int r = 0; r < kRows; r++) {
		const std::string name = r == ROW_GROUP ? rack::string::f("G%02d", group + 1) : kRowName[r];
		text(vg, 2.f, rowTop(r) + kRowH[r] / 2, name, LM, r == row ? Y : kDim, 8.f);
	}
	if (k.numPatterns == 0 || k.patternLength[shownPattern] == 0) {
		text(vg, gridW() / 2, GRID_Y + 40.f, "EMPTY PATTERN: i OR INSERT ADDS A STEP", CM, kDim, 9.f);
		return;
	}
	const uint32_t playUid = module ? module->engine.shownUid[track].load() : 0;
	const int part = module ? module->uiPart.load() : 1;
	const bool notesA = k.flags & NOTES_A;
	for (int c = 0; c < kCols; c++) {
		const int s = gridStep(c);
		const float x = ROW_LABEL + c * cw;
		if (s < 0)
			break;
		const Step &st = k.steps[s];
		const bool insel = s >= selFirst() && s < selFirst() + selCount();
		if (insel)
			rect(vg, x + 0.5f, GRID_Y, cw - 1.f, gridBottom() - GRID_Y, kShade);
		for (int r = 0; r < kRows; r++) {
			const float y = rowTop(r), h = kRowH[r];
			const bool cur = s == cursor && r == row;
			if (cur)
				rect(vg, x + 0.5f, y + 0.5f, cw - 1.f, h - 1.f, Y);
			const NVGcolor tc = cur ? theme::kScreenBlack : Y;
			if (r == CV_A || r == CV_B) {
				std::string v = (cur && focus == 0 && !typing.empty()) ? typing + "_" : std::to_string(st.v[r]);
				text(vg, x + cw / 2, y + (r == CV_A ? 7.f : h / 2), v, CM, tc, 10.f);
				if (r == CV_A) {
					char buf[16];
					const float volts = k.table[0][st.v[CV_A]];
					if (notesA)
						noteName(volts, buf, sizeof(buf), false);
					else
						std::snprintf(buf, sizeof(buf), "%.2f", volts);
					text(vg, x + cw / 2, y + 17.f, buf, CM, cur ? theme::kScreenBlack : theme::kWavePink, 7.5f);
				}
			}
			else if (r == DUR || r == GATE) {
				const int v = st.v[r];
				const float bh = (h - 11.f) * std::min(1.f, v / 16.f);
				if (!cur)
					rect(vg, x + 3.f, y + h - 2.f - bh, cw - 6.f, bh, r == DUR ? theme::kKeyBlack : theme::kKeyWhite);
				std::string vs = (cur && focus == 0 && !typing.empty()) ? typing + "_" : std::to_string(v);
				text(vg, x + cw / 2, y + 5.5f, vs, CM, tc, 9.f);
			}
			else if (r == ROW_GROUP) {
				// the shown group: filled when in it; the step's other groups as a dim mark
				const bool in = st.groups & (1 << group);
				if (in)
					rect(vg, x + 4.f, y + 2.f, cw - 8.f, h - 4.f, cur ? theme::kScreenBlack : theme::kWavePink);
				else
					rect(vg, x + cw / 2 - 1.f, y + h / 2 - 1.f, 2.f, 2.f, cur ? theme::kScreenBlack : st.groups ? kDim : kLine);
			}
			else {
				const bool on = Editor::rowValue(st, r);
				// a flag set for the whole pattern or track shows dim
				const uint8_t bit = (uint8_t)(1 << (r - NUM_FIELDS));
				const bool wide = r < 6 && ((k.patternFlags[k.stepPattern[s]] & bit) || (k.flags & bit));
				if (on)
					text(vg, x + cw / 2, y + h / 2, r == 6 ? "R" : r == 4 ? "A" : "B", CM, cur ? theme::kScreenBlack : O, 8.f);
				else
					rect(vg, x + cw / 2 - 1.f, y + h / 2 - 1.f, 2.f, 2.f, cur ? theme::kScreenBlack : wide ? O : kLine);
			}
		}
		// column number, loop and reset marks, play cursor
		const int inPat = s - k.patternStart[shownPattern] + 1;
		text(vg, x + cw / 2, gridBottom() + 5.f, std::to_string(inPat), CM, kDim, 7.f);
		const Part &pt = song().parts[part];
		if (pt.loopStart[track] == st.uid)
			text(vg, x + 1.f, GRID_Y - 3.f, "[", LM, Y, 9.f);
		if (pt.loopEnd[track] == st.uid)
			text(vg, x + cw - 1.f, GRID_Y - 3.f, "]", RM, Y, 9.f);
		if (pt.reset[track] == st.uid)
			text(vg, x + cw / 2, GRID_Y - 3.f, "R", CM, O, 8.f);
		if (playUid && st.uid == playUid)
			rect(vg, x + 2.f, gridBottom() - 1.f, cw - 4.f, 2.f, theme::kButtonWhite);
		rect(vg, x, GRID_Y, 0.5f, gridBottom() - GRID_Y, inPat % 4 == 1 ? kDim : kLine);
	}
	// the selection's frame
	const int ps = k.patternStart[shownPattern];
	const int a = std::max(selFirst() - ps - scroll, 0), b = std::min(selFirst() + selCount() - 1 - ps - scroll, kCols - 1);
	if (selCount() > 1 && b >= a)
		frame(vg, ROW_LABEL + a * cw, GRID_Y, (b - a + 1) * cw, gridBottom() - GRID_Y, Y);
	if (k.patternLength[shownPattern] > kCols) {
		// where the window is in a long pattern: click or drag the bar, the wheel over it, or a horizontal wheel
		const float sw = gridW() - ROW_LABEL;
		const float pl = k.patternLength[shownPattern];
		rect(vg, ROW_LABEL, gridBottom() + 9.f, sw, 3.f, kLine);
		rect(vg, ROW_LABEL + sw * scroll / pl, gridBottom() + 9.f, sw * kCols / pl, 3.f, theme::kKeyWhite);
		if (scroll > 0)
			text(vg, ROW_LABEL - 3.f, GRID_Y + 40.f, "<", RM, theme::kScreenYellow, 10.f);
		if (scroll + kCols < pl)
			text(vg, gridW() + 1.f, GRID_Y + 40.f, ">", LM, theme::kScreenYellow, 10.f);
	}
}

// Four fields of five settings at (x, y), with the cell kind they edit
inline void RegistreScreen::drawCells(NVGcontext *vg, float x, float y, const Transform &m, int kind, bool labels) {
	const NVGcolor Y = theme::kScreenYellow;
	const Transform id;
	for (int f = 0; f < NUM_FIELDS; f++) {
		const float fx = x + f * FIELD_W;
		if (labels)
			text(vg, fx + 4.f, y + 4.f, kFieldName[f], LM, kDim, 8.f);
		for (int op = 0; op < 5; op++) {
			const float cx = fx + 4.f + op * CELL_W + 7.f;
			const int v = opRef(const_cast<Transform &>(m), f, op);
			const bool changed = v != opRef(const_cast<Transform &>(id), f, op);
			const bool cur = focus == 1 && cell == Cell{kind, f, op};
			if (cur)
				rect(vg, cx - 7.f, y + 10.f, CELL_W, CELLS_H - 10.f, kShade);
			text(vg, cx, y + 15.f, kOpName[op], CM, kDim, 6.5f);
			std::string vs = (cur && !typing.empty()) ? typing + "_" : opText(op, v);
			text(vg, cx, y + 26.f, vs, CM, changed || cur ? Y : kDim, 8.f);
		}
	}
}

inline void RegistreScreen::drawMath(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow;
	rect(vg, 0, MATH_Y - 2.f, gridW(), 0.6f, kLine);
	text(vg, 2.f, MATH_Y + 4.f, "MATH", LM, Y, 9.f);
	int f0, n;
	target(f0, n);
	text(vg, 40.f, MATH_Y + 4.f, rack::string::f("ON %d", n), LM, kDim, 8.f);
	static const char *targets[4] = {"SEL", "PAT", "TRK", "PRT"};
	for (int i = 0; i < 4; i++)
		text(vg, 120.f + 40.f * i, MATH_Y + 4.f, targets[i], LM, mathTarget == i ? Y : kDim, 9.f);
	drawCells(vg, 0.f, MATH_Y + 8.f, tr().math, C_TRACK_MATH);
	static const char *words[6] = {"APPLY", "INVERT", "CLEAR", "REVERSE", "< ROT", "ROT >"};
	for (int i = 0; i < 6; i++)
		text(vg, 310.f + 64.f * (i % 3), MATH_Y + 21.f + 18.f * (i / 3), words[i], LM, Y, 9.f);
}

inline void RegistreScreen::drawTablePane(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow;
	Track &k = tr();
	const int ab = row == 1 ? 1 : 0;
	const float x0 = tableX(), w = W() - x0 - 2.f;
	rect(vg, x0 - 4.f, GRID_Y - 4.f, 0.6f, box.size.y - GRID_Y + 2.f, kLine);
	text(vg, x0, GRID_Y + 2.f, ab ? "TABLE B" : "TABLE A", LM, Y, 9.f);
	const int used = k.numSteps ? k.steps[cursor].v[ab ? CV_B : CV_A] : -1;
	if (focus != 2 && used >= 0 && (used < tableScroll || used >= tableScroll + 14))
		tableScroll = clamp(used - 6, 0, kTableSize - 14);
	const bool notes = k.flags & (ab ? NOTES_B : NOTES_A);
	for (int j = 0; j < 14; j++) {
		const int i = tableScroll + j;
		if (i >= kTableSize)
			break;
		const float y = GRID_Y + 8.f + j * 10.5f;
		const bool cur = i == used;
		const bool edit = focus == 2 && i == tableIndex && tableAB == ab;
		if (cur)
			rect(vg, x0 - 2.f, y, w + 2.f, 10.f, Y);
		else if (edit)
			rect(vg, x0 - 2.f, y, w + 2.f, 10.f, kShade);
		const NVGcolor c = cur ? theme::kScreenBlack : Y;
		text(vg, x0, y + 5.f, rack::string::f("%02d", i), LM, cur ? c : kDim, 8.5f);
		std::string vs = (edit && !typing.empty()) ? typing + "_" : rack::string::f("%+.3f", k.table[ab][i]);
		text(vg, x0 + 16.f, y + 5.f, vs, LM, c, 8.5f);
		if (notes) {
			char buf[16];
			noteName(k.table[ab][i], buf, sizeof(buf), false);
			text(vg, x0 + w - 1.f, y + 5.f, buf, RM, cur ? c : theme::kWavePink, 8.f);
		}
	}
}

inline void RegistreScreen::drawTables(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow;
	Track &k = tr();
	const float *tab = k.table[tableAB];
	text(vg, 4.f, 21.f, rack::string::f("TRACK %d TABLE", track + 1), LM, Y, 9.f);
	text(vg, 112.f, 21.f, "A", LM, tableAB == 0 ? Y : kDim, 10.f);
	text(vg, 132.f, 21.f, "B", LM, tableAB == 1 ? Y : kDim, 10.f);
	// the curve: -5 to 10 V
	auto yOf = [&](float v) { return CURVE_Y + CURVE_H - (v - kMinVolts) / (kMaxVolts - kMinVolts) * CURVE_H; };
	auto xOf = [&](int i) { return CURVE_X + 4.f + i * (CURVE_W - 8.f) / (kTableSize - 1); };
	for (int v = -4; v <= 10; v += 2) {
		rect(vg, CURVE_X, yOf((float)v), CURVE_W, 0.5f, v == 0 ? kDim : kLine);
		if (v < 10)   // 10 V is the frame's top, under the title
			text(vg, CURVE_X - 3.f, yOf((float)v), rack::string::f("%d", v), RM, kDim, 7.f);
	}
	frame(vg, CURVE_X, CURVE_Y, CURVE_W, CURVE_H, kLine);
	// which indices the track's steps use
	bool used[kTableSize] = {};
	for (int i = 0; i < k.numSteps; i++)
		used[k.steps[i].v[tableAB ? CV_B : CV_A]] = true;
	for (int i = 0; i < kTableSize; i++)
		if (used[i])
			rect(vg, xOf(i) - 0.5f, CURVE_Y + CURVE_H - 3.f, 1.f, 3.f, Y);
	nvgBeginPath(vg);
	for (int i = 0; i < kTableSize; i++) {
		if (i == 0)
			nvgMoveTo(vg, xOf(i), yOf(tab[i]));
		else
			nvgLineTo(vg, xOf(i), yOf(tab[i]));
	}
	nvgStrokeColor(vg, theme::kWavePink);
	nvgStrokeWidth(vg, 1.2f);
	nvgStroke(vg);
	for (int i = 0; i < kTableSize; i++) {
		nvgBeginPath(vg);
		nvgCircle(vg, xOf(i), yOf(tab[i]), i == tableIndex ? 2.2f : 1.f);
		nvgFillColor(vg, i == tableIndex ? Y : theme::kWavePink);
		nvgFill(vg);
	}
	rect(vg, xOf(tableIndex) - 0.25f, CURVE_Y, 0.5f, CURVE_H, kDim);
	char note[16];
	noteName(tab[tableIndex], note, sizeof(note));
	text(vg, CURVE_X + 4.f, CURVE_Y + CURVE_H + 8.f, rack::string::f("%02d  %+.3f V  %s", tableIndex, tab[tableIndex], note), LM, Y, 9.f);
	text(vg, CURVE_X + CURVE_W, CURVE_Y + CURVE_H + 8.f, "DRAG  SHIFT FINE  " RACK_MOD_CTRL_NAME " SEMITONES", RM, kDim, 7.f);
	// reference and user tables
	text(vg, REF_X, 18.f, "REFERENCE", LM, kDim, 8.f);
	for (int r = 0; r < NUM_REFS + kUserTables; r++) {
		const float y = 24.f + r * 9.f;
		if (r == refSel)
			rect(vg, REF_X - 2.f, y, LIST_X - REF_X - 6.f, 9.f, Y);
		const std::string name = r < NUM_REFS ? refName(r) : rack::string::f("USER %d", r - NUM_REFS + 1);
		text(vg, REF_X, y + 4.5f, name, LM, r == refSel ? theme::kScreenBlack : r < NUM_REFS ? Y : kDim, 8.f);
	}
	// the list
	const bool notes = k.flags & (tableAB ? NOTES_B : NOTES_A);
	for (int j = 0; j < 16; j++) {
		const int i = tableScroll + j;
		if (i >= kTableSize)
			break;
		const float y = 24.f + j * 10.f;
		const bool cur = i == tableIndex;
		if (cur)
			rect(vg, LIST_X - 2.f, y, W() - LIST_X, 10.f, focus == 2 ? Y : kShade);
		const NVGcolor c = cur && focus == 2 ? theme::kScreenBlack : Y;
		text(vg, LIST_X, y + 5.f, rack::string::f("%02d", i), LM, cur ? c : used[i] ? Y : kDim, 8.5f);
		std::string vs = (cur && focus == 2 && !typing.empty()) ? typing + "_" : rack::string::f("%+.3f V", tab[i]);
		text(vg, LIST_X + 18.f, y + 5.f, vs, LM, c, 8.5f);
		if (notes) {
			noteName(tab[i], note, sizeof(note));
			text(vg, W() - 4.f, y + 5.f, note, RM, cur && focus == 2 ? c : theme::kWavePink, 8.f);
		}
	}
	// the table words
	const std::string target = refSel < NUM_REFS ? "" : rack::string::f(" %d", refSel - NUM_REFS + 1);
	const std::string words[6] = {"LOAD > A", "LOAD > B", "SAVE A > USER" + target, "SAVE B > USER" + target, "ROUND", "GO TO STEP"};
	for (int i = 0; i < 6; i++)
		text(vg, i * 110.f + 4.f, SNAP_Y - 9.f, words[i], LM, (i == 2 || i == 3) && refSel < NUM_REFS ? kDim : Y, 8.5f);
	// snapshots, with the name of the one under the mouse
	rect(vg, 0, SNAP_Y + 1.f, W(), 0.6f, kLine);
	text(vg, 4.f, SNAP_Y + 17.f, "SNAPSHOTS", LM, kDim, 8.f);
	for (int i = 0; i < 16; i++) {
		const float x = 60.f + i * 34.f;
		const bool full = module && !module->snapshots[i].empty();
		frame(vg, x, SNAP_Y + 8.f, 31.f, 18.f, full ? Y : kLine);
		text(vg, x + 15.5f, SNAP_Y + 17.f, std::to_string(i + 1), CM, full ? Y : kDim, 9.f);
	}
	if (module && hoverPos.y >= SNAP_Y + 6.f && hoverPos.x >= 60.f && hoverPos.x < 60.f + 16 * 34.f) {
		const int i = clamp((int)((hoverPos.x - 60.f) / 34.f), 0, 15);
		const std::string name = module->snapshotNames[i].empty() ? (module->snapshots[i].empty() ? "EMPTY" : "NO NAME") : module->snapshotNames[i];
		text(vg, 60.f + 16 * 34.f + 8.f, SNAP_Y + 17.f, name, LM, Y, 8.5f);
	}
}

inline void RegistreScreen::drawGroups(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow, O = theme::kLitOrange;
	Song &s = song();
	Track &k = tr();
	// the list: members on the shown track, and a mark when the group has settings
	text(vg, 4.f, 20.f, rack::string::f("TRACK %d", track + 1), LM, kDim, 8.f);
	for (int g = 0; g < kGroups; g++) {
		const float y = GLIST_Y + g * 12.f;
		int n = 0;
		for (int i = 0; i < k.numSteps; i++)
			n += (k.steps[i].groups >> g) & 1;
		if (g == group)
			rect(vg, 2.f, y, GLIST_W - 6.f, 12.f, Y);
		const NVGcolor c = g == group ? theme::kScreenBlack : Y;
		text(vg, 4.f, y + 6.f, rack::string::f("G%02d", g + 1), LM, c, 9.f);
		text(vg, 40.f, y + 6.f, rack::string::f("%d", n), LM, g == group ? c : n ? Y : kDim, 8.5f);
		if (!s.groups[g].isDefault())
			text(vg, GLIST_W - 10.f, y + 6.f, "*", RM, g == group ? c : O, 9.f);
	}
	rect(vg, GLIST_W, 18.f, 0.6f, box.size.y - 20.f, kLine);
	// the selection tools
	static const char *words[8] = {"ADD SEL", "REMOVE SEL", "INVERT", "< ROT", "ROT >", "CLEAR", "COPY", "PASTE +"};
	for (int i = 0; i < 8; i++)
		text(vg, G_X + 64.f * i, G_SEL_Y + 7.f, words[i], LM, i == 7 && groupClip < 0 ? kDim : Y, 8.5f);
	// E(N, M)
	const bool curN = focus == 1 && cell.kind == C_EUCLID_N, curM = focus == 1 && cell.kind == C_EUCLID_M;
	if (curN) rect(vg, G_X, G_SEL_Y + 18.f, 38.f, 13.f, kShade);
	if (curM) rect(vg, G_X + 40.f, G_SEL_Y + 18.f, 38.f, 13.f, kShade);
	text(vg, G_X + 2.f, G_SEL_Y + 25.f, rack::string::f("E %s", curN && !typing.empty() ? (typing + "_").c_str() : std::to_string(euclidN).c_str()), LM, Y, 9.f);
	text(vg, G_X + 42.f, G_SEL_Y + 25.f, rack::string::f("/ %s", curM && !typing.empty() ? (typing + "_").c_str() : std::to_string(euclidM).c_str()), LM, Y, 9.f);
	text(vg, G_X + 84.f, G_SEL_Y + 25.f, "PAT", LM, euclidTarget == 0 ? Y : kDim, 9.f);
	text(vg, G_X + 122.f, G_SEL_Y + 25.f, "TRK", LM, euclidTarget == 1 ? Y : kDim, 9.f);
	text(vg, G_X + 162.f, G_SEL_Y + 25.f, "EUCLID", LM, Y, 9.f);
	// the mask, drawn
	for (int j = 0; j < std::min(euclidM, 32); j++)
		rect(vg, G_X + 224.f + j * 2.2f, G_SEL_Y + 21.f, 1.6f, 8.f, euclidHit(j, euclidN, euclidM) ? theme::kWavePink : kLine);
	text(vg, G_X + 300.f, G_SEL_Y + 25.f, "CLEAR SETTINGS", LM, Y, 8.5f);
	// the group's MATH
	text(vg, G_X + 310.f - 6.f, G_MATH_Y + 4.f, rack::string::f("G%02d MATH, ON ITS STEPS OF TRACK %d", group + 1, track + 1), LM, kDim, 8.f);
	drawCells(vg, G_X, G_MATH_Y, s.groups[group].math, C_GROUP_MATH);
	text(vg, G_X + 310.f, G_MATH_Y + 21.f, "APPLY", LM, Y, 9.f);
	text(vg, G_X + 380.f, G_MATH_Y + 21.f, "INVERT", LM, Y, 9.f);
	// the bus: channel tabs with their live gate and CV
	static const char *xyz[3] = {"X", "Y", "Z"};
	for (int c = 0; c < kChannels; c++) {
		const bool high = module && module->engine.shownMod[c].load();
		const float cv = module ? module->engine.shownModCv[c].load() : 0.f;
		text(vg, G_X + 60.f * c, G_BUS_Y + 6.f, rack::string::f("%s %s %+.1f", xyz[c], high ? "H" : "L", cv), LM, c == channel ? Y : kDim, 9.f);
	}
	rect(vg, G_X, G_BUS_Y + 12.f, W() - G_X - 4.f, 0.6f, kLine);
	const Group &gr = s.groups[group];
	drawCells(vg, G_X, G_HIGH_Y, gr.high[channel], C_HIGH);
	drawCells(vg, G_X + 4 * FIELD_W + 20.f, G_HIGH_Y, gr.low[channel], C_LOW);
	text(vg, G_X + 4.f, G_HIGH_Y - 6.f, rack::string::f("%s HIGH: WHILE THE %s GATE IS HIGH", xyz[channel], xyz[channel]), LM, O, 8.f);
	text(vg, G_X + 4 * FIELD_W + 24.f, G_HIGH_Y - 6.f, rack::string::f("%s LOW: WHILE IT IS LOW", xyz[channel]), LM, O, 8.f);
	// slopes
	text(vg, G_X, G_SLOPE_Y + 3.f, rack::string::f("%s SLOPE: ADDED PER VOLT OF %s CV (CV A, CV B IN VOLTS, DUR, GATE IN UNITS)", xyz[channel], xyz[channel]), LM, kDim, 7.5f);
	for (int f = 0; f < NUM_FIELDS; f++) {
		const float fx = G_X + f * FIELD_W;
		const bool cur = focus == 1 && cell == Cell{C_SLOPE, f, 0};
		if (cur)
			rect(vg, fx, G_SLOPE_Y + 10.f, FIELD_W - 4.f, 20.f, kShade);
		text(vg, fx + 4.f, G_SLOPE_Y + 15.f, kFieldName[f], LM, kDim, 7.5f);
		const float v = gr.slope[channel][f];
		std::string vs = (cur && !typing.empty()) ? typing + "_" : rack::string::f("%+.2f", v);
		text(vg, fx + 4.f, G_SLOPE_Y + 25.f, vs, LM, v != 0.f || cur ? Y : kDim, 9.f);
	}
	text(vg, G_X, box.size.y - 6.f, "GATES SWITCH HIGH/LOW AS EACH STEP STARTS; THEY CHANGE HOW IT PLAYS, NOT THE STEP. e: STEP IN/OUT OF THE GROUP", LM, kDim, 7.f);
}

inline void RegistreScreen::drawRec(NVGcontext *vg) {
	const NVGcolor Y = theme::kScreenYellow, O = theme::kLitOrange;
	const RecSettings &r = song().rec;
	text(vg, 4.f, 24.f, "MODE", LM, kDim, 8.f);
	static const char *modes[3] = {"REAL-TIME", "STEP", "ALTER"};
	for (int i = 0; i < 3; i++)
		text(vg, 60.f + 80.f * i, 24.f, modes[i], LM, r.mode == i ? Y : kDim, 9.f);
	text(vg, 4.f, 40.f, "INSERT AT", LM, kDim, 8.f);
	static const char *focuses[3] = {"TRACK END", "NEXT PATTERN", "CURSOR"};
	for (int i = 0; i < 3; i++)
		text(vg, 60.f + 80.f * i, 40.f, focuses[i], LM, r.focus == i ? Y : kDim, 9.f);
	text(vg, 320.f, 40.f, "WAIT FOR THE FIRST NOTE", LM, r.waitFirst ? Y : kDim, 9.f);
	static const char *heads[5] = {"ARM", "NEW ON A", "NEW ON B", "DUR GRID", "GATE GRID"};
	const float cx[5] = {70.f, 130.f, 200.f, 270.f, 340.f};
	for (int i = 0; i < 5; i++)
		text(vg, cx[i], 58.f, heads[i], LM, kDim, 7.5f);
	for (int t = 0; t < kTracks; t++) {
		const float y = 66.f + t * 16.f + 8.f;
		const bool armed = module && module->engine.armed[t].load();
		text(vg, 4.f, y, rack::string::f("TRACK %d", t + 1), LM, t == track ? Y : kDim, 9.f);
		nvgBeginPath(vg);
		nvgCircle(vg, cx[0] + 6.f, y, 3.5f);
		nvgFillColor(vg, armed ? O : kLine);
		nvgFill(vg);
		text(vg, cx[1], y, (r.trig[t] & 1) ? "YES" : "NO", LM, (r.trig[t] & 1) ? Y : kDim, 9.f);
		text(vg, cx[2], y, (r.trig[t] & 2) ? "YES" : "NO", LM, (r.trig[t] & 2) ? Y : kDim, 9.f);
		text(vg, cx[3], y, std::to_string(r.durQ[t]), LM, Y, 9.f);
		text(vg, cx[4], y, std::to_string(r.gateQ[t]), LM, Y, 9.f);
	}
	// the inputs, live
	const float iy = 140.f;
	rect(vg, 0, iy - 8.f, W(), 0.6f, kLine);
	const bool punched = module && module->engine.shownRecording.load();
	text(vg, 4.f, iy, punched ? "RECORDING" : "PUNCHED OUT", LM, punched ? O : kDim, 9.f);
	if (module) {
		static const char *names[4] = {"REC A", "REC B", "REC G", "REC D"};
		const int ins[4] = {REGISTRE::REC_A_INPUT, REGISTRE::REC_B_INPUT, REGISTRE::REC_GATE_INPUT, REGISTRE::REC_DUR_INPUT};
		for (int i = 0; i < 4; i++) {
			const bool on = module->inputs[ins[i]].isConnected();
			const float v = module->engine.shownRec[i].load();
			std::string s = on ? rack::string::f("%s %+.2f V", names[i], v) : rack::string::f("%s -", names[i]);
			if (on && i < 2) {
				const Track &k = tr();
				const int idx = nearestIndex(k.table[i], v);
				s += rack::string::f("  #%02d", idx);
			}
			if (on && i >= 2)
				s += rack::string::f("  = %d", clamp((int)std::floor(v * 20.f), 0, 99));
			text(vg, 110.f + 150.f * i, iy, s, LM, on ? Y : kDim, 8.5f);
		}
	}
	static const char *help[3] = {
		"REAL-TIME: ARMED TRACKS RECORD NOTES FROM REC G (PITCH REC A, VELOCITY REC B) WHILE PUNCHED IN, TIMED ON THEIR CLOCK; THEY PLAY THE INPUTS MEANWHILE",
		"STEP: INS INSERTS A STEP AFTER THE CURSOR FROM REC A, B, G (GATE) AND D (DURATION), FOLLOWING THEM WHILE HELD; DEL DELETES THE STEP AT THE CURSOR",
		"ALTER: EACH STEP OF THE ARMED TRACKS TAKES THE CONNECTED INPUTS' VALUES JUST BEFORE IT PLAYS, WHILE PUNCHED IN"};
	text(vg, 4.f, iy + 22.f, help[r.mode], LM, kDim, 7.f);
	text(vg, 4.f, iy + 34.f, "PUNCH: THE REC BUTTON OR A HIGH PUNCH GATE. a ARMS THE SHOWN TRACK. A TAKE IS ONE UNDO.", LM, kDim, 7.f);
	text(vg, 4.f, iy + 46.f, "NEW ON A / B: A CHANGE OF THAT CV WHILE THE GATE IS HELD STARTS A NEW STEP. GRIDS: DURATIONS AND GATES ROUNDED TO MULTIPLES. WHEEL TO CHANGE.", LM, kDim, 7.f);
}

} // namespace registre_ui
