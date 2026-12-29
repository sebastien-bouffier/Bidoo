#pragma once
#include "ZouSeq.hpp"

// zOu MAi and enCORE's editing operations, buttons, display, menus and panel (ZouSeqWidget).
// The module is ZouSeq.hpp, its data ZouSeqData.hpp.

// The edits a key or a menu item can ask for, written once: every button and
// menu item below goes through these. They run in the UI thread, under the
// module's edit lock (see ZouSeq::editMutex).
enum class ZouTrigOp { ERASE, COPY, PASTE, RAND_NOTE, RAND_NOTE_PLUS, RAND_PROB, FULL_RAND, RAND_CV1, RAND_CV2, UP, DOWN };
enum class ZouTrackOp { ERASE, COPY, PASTE, RAND, RAND_NOTES, RAND_NOTES_PLUS, RAND_PROBS, RAND_CV1, RAND_CV2, UP, DOWN, LEFT, RIGHT, SLIDE_MODE, CV_HOLD, EUCLID };
enum class ZouPageOp { ERASE, COPY, PASTE, RAND_NOTES, RAND_NOTES_PLUS, RAND_PROBS, RAND_CV1, RAND_CV2 };
enum class ZouPatternOp { ERASE, COPY, PASTE, RAND, FULL_RAND };

template <typename M>
void zouTrigEdit(M *mod, const ZouTrigOp op, const int trig) {
	const int track = mod->currentTrack;
	auto edit = [&](const char *name, auto change) {
		mod->edit(name, track, 1, trig, 1, false, change);
	};
	switch (op) {
		case ZouTrigOp::COPY:
			mod->copyTrigId = trig;
			mod->copyTrackId = track;
			mod->copyPatternId = mod->currentPattern;
			mod->copyPatternArmed = false;
			mod->copyTrackArmed = false;
			mod->copyTrigArmed = true;
			return;
		case ZouTrigOp::ERASE: edit("erase trig", [&]() {mod->trigInit(mod->currentPattern, track, trig);}); break;
		case ZouTrigOp::PASTE: edit("paste trig", [&]() {mod->pasteTrig(mod->copyPatternId, mod->copyTrackId, mod->copyTrigId, mod->currentPattern, track, trig);}); break;
		case ZouTrigOp::RAND_NOTE: edit("random note", [&]() {mod->randomizeTrigNote(track, trig);}); break;
		case ZouTrigOp::RAND_NOTE_PLUS: edit("random note+", [&]() {mod->randomizeTrigNotePlus(track, trig);}); break;
		case ZouTrigOp::RAND_PROB: edit("random condition", [&]() {mod->randomizeTrigProb(track, trig);}); break;
		case ZouTrigOp::FULL_RAND: edit("full random trig", [&]() {mod->fullRandomizeTrig(track, trig);}); break;
		case ZouTrigOp::RAND_CV1: edit("random CV1", [&]() {mod->randomizeTrigCV1(track, trig);}); break;
		case ZouTrigOp::RAND_CV2: edit("random CV2", [&]() {mod->randomizeTrigCV2(track, trig);}); break;
		case ZouTrigOp::UP: edit("trig up", [&]() {mod->trigUp(trig);}); break;
		case ZouTrigOp::DOWN: edit("trig down", [&]() {mod->trigDown(trig);}); break;
	}
	mod->updateTrigToParams();
}

template <typename M>
void zouTrackEdit(M *mod, const ZouTrackOp op, const int track) {
	auto edit = [&](const char *name, auto change) {
		mod->edit(name, track, 1, 0, M::NUM_TRIGS, true, change);
	};
	switch (op) {
		case ZouTrackOp::COPY:
			mod->copyTrackId = track;
			mod->copyPatternId = mod->currentPattern;
			mod->copyPatternArmed = false;
			mod->copyTrackArmed = true;
			mod->copyTrigArmed = false;
			return;
		case ZouTrackOp::SLIDE_MODE:
			edit("slide mode", [&]() {mod->slideMode[mod->currentPattern][track] = !mod->slideMode[mod->currentPattern][track];});
			return;
		case ZouTrackOp::CV_HOLD:
			edit("hold CV1 and CV2", [&]() {mod->cvHold[mod->currentPattern][track] = !mod->cvHold[mod->currentPattern][track];});
			return;
		case ZouTrackOp::UP: edit("track up", [&]() {mod->trackUp(track);}); mod->updateTrigToParams(); return;
		case ZouTrackOp::DOWN: edit("track down", [&]() {mod->trackDown(track);}); mod->updateTrigToParams(); return;
		case ZouTrackOp::LEFT: edit("track left", [&]() {mod->nTrackLeft(track, 1);}); mod->updateTrigToParams(); return;
		case ZouTrackOp::RIGHT: edit("track right", [&]() {mod->nTrackRight(track, 1);}); mod->updateTrigToParams(); return;
		case ZouTrackOp::EUCLID: edit("euclidean fill", [&]() {mod->euclidFill(track);}); mod->updateTrigToParams(); return;
		case ZouTrackOp::ERASE: edit("erase track", [&]() {mod->trackInit(mod->currentPattern, track);}); break;
		case ZouTrackOp::PASTE: edit("paste track", [&]() {mod->pasteTrack(mod->copyPatternId, mod->copyTrackId, mod->currentPattern, track);}); break;
		case ZouTrackOp::RAND: edit("random track", [&]() {mod->randomizeTrack(track);}); break;
		case ZouTrackOp::RAND_NOTES: edit("random track notes", [&]() {mod->randomizeTrackTrigsNotes(track);}); break;
		case ZouTrackOp::RAND_NOTES_PLUS: edit("random track notes+", [&]() {mod->randomizeTrackTrigsNotesPlus(track);}); break;
		case ZouTrackOp::RAND_PROBS: edit("random track conditions", [&]() {mod->randomizeTrackTrigsProbs(track);}); break;
		case ZouTrackOp::RAND_CV1: edit("random track CV1", [&]() {mod->randomizeTrackTrigsCV1(track);}); break;
		case ZouTrackOp::RAND_CV2: edit("random track CV2", [&]() {mod->randomizeTrackTrigsCV2(track);}); break;
	}
	mod->updateTrackToParams();
	mod->updateTrigToParams();
}

template <typename M>
void zouPageEdit(M *mod, const ZouPageOp op, const int page) {
	auto edit = [&](const char *name, auto change) {
		mod->edit(name, mod->currentTrack, 1, page * 16, 16, false, change);
	};
	switch (op) {
		case ZouPageOp::COPY:
			mod->copyPageId = page;
			mod->copyPatternArmed = false;
			mod->copyTrackArmed = false;
			mod->copyTrigArmed = false;
			mod->copyPageArmed = true;
			return;
		case ZouPageOp::ERASE: edit("erase page", [&]() {mod->pageInit(page);}); break;
		case ZouPageOp::PASTE: edit("paste page", [&]() {mod->pastePage(mod->copyPageId, page);}); break;
		case ZouPageOp::RAND_NOTES: edit("random page notes", [&]() {mod->randomizePageTrigsNotes(page);}); break;
		case ZouPageOp::RAND_NOTES_PLUS: edit("random page notes+", [&]() {mod->randomizePageTrigsNotesPlus(page);}); break;
		case ZouPageOp::RAND_PROBS: edit("random page conditions", [&]() {mod->randomizePageTrigsProbs(page);}); break;
		case ZouPageOp::RAND_CV1: edit("random page CV1", [&]() {mod->randomizePageTrigsCV1(page);}); break;
		case ZouPageOp::RAND_CV2: edit("random page CV2", [&]() {mod->randomizePageTrigsCV2(page);}); break;
	}
	mod->updateTrigToParams();
}

template <typename M>
void zouPatternEdit(M *mod, const ZouPatternOp op) {
	auto edit = [&](const char *name, auto change) {
		mod->edit(name, 0, M::NUM_TRACKS, 0, M::NUM_TRIGS, true, change);
	};
	switch (op) {
		case ZouPatternOp::COPY:
			mod->copyPatternId = mod->currentPattern;
			mod->copyPatternArmed = true;
			mod->copyTrackArmed = false;
			mod->copyTrigArmed = false;
			return;
		case ZouPatternOp::ERASE:
			edit("erase pattern", [&]() {
				for (int i=0; i<M::NUM_TRACKS; i++) {
					mod->trackInit(mod->currentPattern, i);
				}
			});
			break;
		case ZouPatternOp::PASTE: edit("paste pattern", [&]() {mod->pastePattern();}); break;
		case ZouPatternOp::RAND: edit("random pattern", [&]() {mod->randomizePattern();}); break;
		case ZouPatternOp::FULL_RAND: edit("full random pattern", [&]() {mod->fullRandomizePattern();}); break;
	}
	mod->updateTrackToParams();
	mod->updateTrigToParams();
}

// The keys over a SEL or ON/OFF button.
template <typename M>
void zouTrackKey(M *mod, const int key, const int track) {
	switch (key) {
		case GLFW_KEY_C: zouTrackEdit(mod, ZouTrackOp::COPY, track); break;
		case GLFW_KEY_V: zouTrackEdit(mod, ZouTrackOp::PASTE, track); break;
		case GLFW_KEY_E: zouTrackEdit(mod, ZouTrackOp::ERASE, track); break;
		case GLFW_KEY_R: zouTrackEdit(mod, ZouTrackOp::RAND, track); break;
		case GLFW_KEY_T: zouTrackEdit(mod, ZouTrackOp::RAND_NOTES, track); break;
		case GLFW_KEY_Y: zouTrackEdit(mod, ZouTrackOp::RAND_NOTES_PLUS, track); break;
		case GLFW_KEY_U: zouTrackEdit(mod, ZouTrackOp::RAND_PROBS, track); break;
		case GLFW_KEY_F: zouTrackEdit(mod, ZouTrackOp::RAND_CV1, track); break;
		case GLFW_KEY_G: zouTrackEdit(mod, ZouTrackOp::RAND_CV2, track); break;
		case GLFW_KEY_W: zouTrackEdit(mod, ZouTrackOp::UP, track); break;
		case GLFW_KEY_S: zouTrackEdit(mod, ZouTrackOp::DOWN, track); break;
		case GLFW_KEY_A: zouTrackEdit(mod, ZouTrackOp::LEFT, track); break;
		case GLFW_KEY_D: zouTrackEdit(mod, ZouTrackOp::RIGHT, track); break;
		case GLFW_KEY_B: zouTrackEdit(mod, ZouTrackOp::EUCLID, track); break;
		default: break;
	}
}

// The octave buttons: BidooRoundButtons, momentary as the old bezels, lit on the trig's octave (ZouSeqWidget sets litBy).
template <typename M>
struct ZouOctaveBtn : BidooRoundButton {
	ZouOctaveBtn() {
		momentary = true;
	}

	void onButton(const event::Button &e) override {
		M *mod = static_cast<M*>(getParamQuantity()->module);
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			for (int i = 0; i < 7; i++) {
				if (i != getParamQuantity()->paramId - M::OCTAVE_PARAMS) {
					mod->params[M::OCTAVE_PARAMS+i].setValue(0.0f);
				}
				else {
					mod->edit("change octave", mod->currentTrack, 1, mod->currentTrig, 1, false, [&]() {
						mod->nTrigsAttibutes[mod->currentPattern][mod->currentTrack][mod->currentTrig].setTrigOctave(i);
					});
				}
			}
			e.consume(this);
			return;
		}
		BidooRoundButton::onButton(e);
	}
};

// The P2 button in the corner of a screen, in the colours of the screen; lit, its page
// is on. It shows another page and writes nothing to the module's data.
template <typename M>
struct ZouScreenBtn : ParamWidget {
	ZouScreenBtn() {
		box.size = Vec(14.0f, 14.0f);
	}

	bool &page(M *mod) {
		return paramId == M::TRACKPAGE2_PARAM ? mod->trackPage2 : mod->trigPage2;
	}

	void onButton(const event::Button &e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			if (module) {
				bool &on = page(static_cast<M*>(module));
				on = !on;
			}
			e.consume(this);
			return;
		}
		ParamWidget::onButton(e);
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			const bool on = module && page(static_cast<M*>(module));
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.0f, 1.0f, 12.0f, 12.0f, 2.5f);
			nvgFillColor(args.vg, on ? YELLOW_BIDOO : nvgRGBA(0, 0, 0, 255));
			nvgFill(args.vg);
			nvgStrokeWidth(args.vg, 1.0f);
			nvgStrokeColor(args.vg, YELLOW_BIDOO);
			nvgStroke(args.vg);
			nvgFontSize(args.vg, 9.0f);
			nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			nvgFillColor(args.vg, on ? nvgRGBA(0, 0, 0, 255) : YELLOW_BIDOO);
			nvgText(args.vg, 7.0f, 7.5f, "P2", NULL);
		}
		ParamWidget::drawLayer(args, layer);
	}
};

template <typename M>
struct ZouPageBtn : SmallLEDLightBezel<RedGreenBlueLight> {
	void onButton(const event::Button &e) override {
		M *mod = static_cast<M*>(getParamQuantity()->module);
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			mod->trigPage = getParamQuantity()->paramId - M::TRIGPAGE_PARAM;
			mod->currentTrig = mod->trigPage*16 + mod->currentTrig%16;
			mod->updateTrigToParams();
			e.consume(this);
		}
		SmallLEDLightBezel<RedGreenBlueLight>::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			const int page = getParamQuantity()->paramId - M::TRIGPAGE_PARAM;
			switch (e.key) {
				case GLFW_KEY_C: zouPageEdit(mod, ZouPageOp::COPY, page); break;
				case GLFW_KEY_V: zouPageEdit(mod, ZouPageOp::PASTE, page); break;
				case GLFW_KEY_E: zouPageEdit(mod, ZouPageOp::ERASE, page); break;
				case GLFW_KEY_T: zouPageEdit(mod, ZouPageOp::RAND_NOTES, page); break;
				case GLFW_KEY_Y: zouPageEdit(mod, ZouPageOp::RAND_NOTES_PLUS, page); break;
				case GLFW_KEY_U: zouPageEdit(mod, ZouPageOp::RAND_PROBS, page); break;
				case GLFW_KEY_F: zouPageEdit(mod, ZouPageOp::RAND_CV1, page); break;
				case GLFW_KEY_G: zouPageEdit(mod, ZouPageOp::RAND_CV2, page); break;
				default: break;
			}
		}
		SmallLEDLightBezel<RedGreenBlueLight>::onHoverKey(e);
	}
};

// The select buttons: BidooRoundButtons, momentary as the old bezels, lit on the selected track (ZouSeqWidget sets litBy).
template <typename M>
struct ZouTrackSelectBtn : BidooRoundButton {
	ZouTrackSelectBtn() {
		momentary = true;
	}

	void onButton(const event::Button &e) override {
		M *mod = static_cast<M*>(getParamQuantity()->module);
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			for (int i = 0; i < M::NUM_TRACKS; i++) {
				if (i != (getParamQuantity()->paramId - M::TRACKSELECT_PARAMS)) {
					mod->params[M::TRACKSELECT_PARAMS+i].setValue(0.0f);
				}
				else {
					mod->params[M::TRACKSELECT_PARAMS+i].setValue(1.0f);
					mod->currentTrack=i;
					mod->updateTrackToParams();
					mod->updateTrigToParams();
				}
			}
			e.consume(this);
		}
		BidooRoundButton::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT)
			zouTrackKey(static_cast<M*>(getParamQuantity()->module), e.key, getParamQuantity()->paramId - M::TRACKSELECT_PARAMS);
		BidooRoundButton::onHoverKey(e);
	}
};

template <typename M>
struct ZouTrackOnOffBtn : LEDLightBezel<RedGreenBlueLight> {
	void onButton(const event::Button &e) override {
		M *mod = static_cast<M*>(getParamQuantity()->module);
		const int track = getParamQuantity()->paramId - M::TRACKSONOFF_PARAMS;

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT) {
			for (int i = 0; i < M::NUM_TRACKS; i++) {
				if (i != track) {
					if (mod->params[M::TRACKSELECT_PARAMS+i].getValue() == 1.0f) {
						mod->params[M::TRACKSELECT_PARAMS+i].setValue(0.0f);
					}
				}
				else {
					mod->edit("track solo", i, 1, 0, 0, true, [&]() {
						mod->nTracksAttibutes[mod->currentPattern][i].toggleTrackSolo();
						mod->params[M::TRACKSONOFF_PARAMS+i].setValue(mod->nTracksAttibutes[mod->currentPattern][track].getTrackSolo() ? 2.0f : 0.0f);
					});
					mod->params[M::TRACKSELECT_PARAMS+i].setValue(1.0f);
					mod->currentTrack=i;
					mod->updateTrackToParams();
					mod->updateTrigToParams();
				}
			}
			e.consume(this);
			return;
		}
		else if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			if (!mod->solo) {
				mod->edit("track on/off", track, 1, 0, 0, true, [&]() {
					mod->nTracksAttibutes[mod->currentPattern][track].toggleTrackActive();
					mod->params[M::TRACKSONOFF_PARAMS+track].setValue(mod->nTracksAttibutes[mod->currentPattern][track].getTrackActive() ? 1.0f : 0.0f);
				});
			}
			e.consume(this);
			return;
		}
		LEDLightBezel<RedGreenBlueLight>::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT)
			zouTrackKey(static_cast<M*>(getParamQuantity()->module), e.key, getParamQuantity()->paramId - M::TRACKSONOFF_PARAMS);
		LEDLightBezel<RedGreenBlueLight>::onHoverKey(e);
	}
};

template <typename M>
struct ZouNoteBtn : LEDLightBezel<RedGreenBlueLight> {
	void onButton(const event::Button &e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			TrigAttibutes &t = mod->nTrigsAttibutes[mod->currentPattern][mod->currentTrack][mod->currentTrig];
			const int note = getParamQuantity()->paramId - M::NOTE_PARAMS;
			if (t.getTrigSemiTones() == note) {
				mod->edit("trig on/off", mod->currentTrack, 1, mod->currentTrig, 1, false, [&]() {
					t.toggleTrigActive();
				});
			}
			else {
				mod->edit("change note", mod->currentTrack, 1, mod->currentTrig, 1, false, [&]() {
					t.setTrigSemiTones(note);
					t.setTrigActive(true);
				});
			}
			e.consume(this);
			return;
		}
		LEDLightBezel<RedGreenBlueLight>::onButton(e);
	}
};

template <typename M>
struct ZouStepBtn : LEDLightBezel<RedGreenBlueLight> {
	void onButton(const event::Button &e) override {
		if (getParamQuantity() && getParamQuantity()->module && e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == (GLFW_MOD_SHIFT)) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			const int trig = getParamQuantity()->paramId - M::STEPS_PARAMS + mod->trigPage*16;
			mod->edit("trig on/off", mod->currentTrack, 1, trig, 1, false, [&]() {
				mod->nTrigsAttibutes[mod->currentPattern][mod->currentTrack][trig].toggleTrigActive();
			});
			mod->currentTrig = trig;
			mod->updateTrigToParams();
		}
		else if (e.button == GLFW_MOUSE_BUTTON_LEFT && e.action == GLFW_PRESS) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			mod->currentTrig = getParamQuantity()->paramId - M::STEPS_PARAMS + mod->trigPage*16;
			mod->updateTrigToParams();
		}

		LEDLightBezel<RedGreenBlueLight>::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			const int trig = getParamQuantity()->paramId - M::STEPS_PARAMS + mod->trigPage*16;
			switch (e.key) {
				case GLFW_KEY_C: zouTrigEdit(mod, ZouTrigOp::COPY, trig); break;
				case GLFW_KEY_V: zouTrigEdit(mod, ZouTrigOp::PASTE, trig); break;
				case GLFW_KEY_E: zouTrigEdit(mod, ZouTrigOp::ERASE, trig); break;
				case GLFW_KEY_R: zouTrigEdit(mod, ZouTrigOp::RAND_NOTE, trig); break;
				case GLFW_KEY_T: zouTrigEdit(mod, ZouTrigOp::RAND_NOTE_PLUS, trig); break;
				case GLFW_KEY_Y: zouTrigEdit(mod, ZouTrigOp::RAND_PROB, trig); break;
				case GLFW_KEY_U: zouTrigEdit(mod, ZouTrigOp::FULL_RAND, trig); break;
				case GLFW_KEY_F: zouTrigEdit(mod, ZouTrigOp::RAND_CV1, trig); break;
				case GLFW_KEY_G: zouTrigEdit(mod, ZouTrigOp::RAND_CV2, trig); break;
				case GLFW_KEY_W: zouTrigEdit(mod, ZouTrigOp::UP, trig); break;
				case GLFW_KEY_S: zouTrigEdit(mod, ZouTrigOp::DOWN, trig); break;
				default: break;
			}
		}
		LEDLightBezel<RedGreenBlueLight>::onHoverKey(e);
	}
};

template <typename M>
struct ZouPatternBtn : BidooRoundBlackSnapKnob {
	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			M *mod = static_cast<M*>(getParamQuantity()->module);
			switch (e.key) {
				case GLFW_KEY_C: zouPatternEdit(mod, ZouPatternOp::COPY); break;
				case GLFW_KEY_V: zouPatternEdit(mod, ZouPatternOp::PASTE); break;
				case GLFW_KEY_E: zouPatternEdit(mod, ZouPatternOp::ERASE); break;
				case GLFW_KEY_R: zouPatternEdit(mod, ZouPatternOp::RAND); break;
				case GLFW_KEY_T: zouPatternEdit(mod, ZouPatternOp::FULL_RAND); break;
				default: break;
			}
		}
		BidooRoundBlackSnapKnob::onHoverKey(e);
	}
};

template <typename M>
struct ZouSeqDisplay : TransparentWidget {
	M *module;

	// The title stays clear of the P2 button: a label too long loses its end.
	static std::string fitTitle(NVGcontext *vg, const std::string &before, const std::string &label, const std::string &after) {
		static const float WIDEST = 188.0f;
		std::string title = before + label + after;
		std::string shown = label;
		while (!shown.empty() && nvgTextBounds(vg, 0.0f, 0.0f, title.c_str(), NULL, NULL) > WIDEST) {
			char c;
			do {
				c = shown.back();
				shown.pop_back();
			} while (!shown.empty() && (c & 0xC0) == 0x80);
			title = before + shown + ".." + after;
		}
		return title;
	}

	// The two screens, drawn here and not in the panel: the track screen at the top, the trig screen below it.
	// Each is a table, one column per knob of the row under it, a label cell over a value cell.
	// The grey border lies outside the black (stroked, then filled over); the header band holds the P2 button.
	static constexpr float W = 225.0f, BORDER = 2.0f;
	static constexpr float TRACK_TOP = 0.0f, TRACK_BOTTOM = 37.0f, TRIG_TOP = 77.0f, TRIG_BOTTOM = 140.0f;
	static constexpr float HEADER = 17.0f, LABEL = 9.0f;	// the P2 button spans 2..14, the rule stays clear of it

	// Column centres: the knobs' centres (ZouSeqWidget: corner - 140 + half the knob), the CV1 switch's for the last track column.
	static constexpr float TRACK_X[6] = {16.76f, 49.76f, 82.76f, 115.76f, 158.76f, 209.0f};
	static constexpr float TRIG_X[6] = {21.76f, 58.76f, 95.76f, 132.76f, 169.76f, 206.76f};
	// Column edges: half-way between knobs, the scale's column wider for its long names.
	static constexpr float TRACK_EDGES[7] = {0.0f, 33.26f, 66.26f, 99.26f, 130.0f, 190.0f, W};
	static constexpr float TRIG_EDGES[7] = {0.0f, 40.26f, 77.26f, 114.26f, 151.26f, 188.26f, W};

	struct Cell {
		const char *label = nullptr;	// nullptr: no knob under this column on this page, the cell stays empty
		std::string value;
	};

	// The size that fits the cell, down to minSize; then the end goes.
	static std::string fitText(NVGcontext *vg, const std::string &text, const float width, const float size, const float minSize) {
		float s = size;
		nvgFontSize(vg, s);
		while (s > minSize && nvgTextBounds(vg, 0.0f, 0.0f, text.c_str(), NULL, NULL) > width) {
			s -= 0.5f;
			nvgFontSize(vg, s);
		}
		std::string shown = text;
		while (shown.size() > 1 && nvgTextBounds(vg, 0.0f, 0.0f, (shown + ".").c_str(), NULL, NULL) > width) {
			char c;
			do {
				c = shown.back();
				shown.pop_back();
			} while (!shown.empty() && (c & 0xC0) == 0x80);
			if (nvgTextBounds(vg, 0.0f, 0.0f, (shown + ".").c_str(), NULL, NULL) <= width)
				return shown + ".";
		}
		return shown;
	}

	// Over its knob, moved into its cell when it is wider than the knob's side of the cell.
	static void cellText(NVGcontext *vg, const std::string &text, const float centre, const float left, const float right, const float y, const float size, const float minSize) {
		static const float PAD = 1.5f;
		const std::string shown = fitText(vg, text, right - left - 2.0f * PAD, size, minSize);
		const float half = nvgTextBounds(vg, 0.0f, 0.0f, shown.c_str(), NULL, NULL) * 0.5f;
		const float x = clamp(centre, left + PAD + half, right - PAD - half);
		nvgText(vg, x, y, shown.c_str(), NULL);
	}

	static void screen(NVGcontext *vg, const float top, const float bottom) {
		nvgBeginPath(vg);
		nvgRect(vg, 0.0f, top, W, bottom - top);
		nvgLineJoin(vg, NVG_MITER);
		nvgStrokeWidth(vg, 2.0f * BORDER);
		nvgStrokeColor(vg, nvgRGBA(180, 180, 180, 255));
		nvgStroke(vg);
		nvgFillColor(vg, nvgRGBA(0, 0, 0, 255));
		nvgFill(vg);
	}

	static void hRule(NVGcontext *vg, const float y, const float alpha) {
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.0f, y);
		nvgLineTo(vg, W, y);
		nvgStrokeWidth(vg, 1.0f);
		nvgStrokeColor(vg, nvgRGBA(255, 233, 0, alpha));
		nvgStroke(vg);
	}

	// A table row from top to bottom: the label band, the column rules, then the six cells.
	static void tableRow(NVGcontext *vg, const float *edges, const float *centres, const float top, const float bottom, const Cell *cells) {
		nvgBeginPath(vg);
		nvgRect(vg, 0.0f, top, W, LABEL);
		nvgFillColor(vg, nvgRGBA(255, 233, 0, 30));
		nvgFill(vg);
		hRule(vg, top, 110);
		nvgBeginPath(vg);
		for (int i = 1; i < 6; i++) {
			nvgMoveTo(vg, edges[i], top);
			nvgLineTo(vg, edges[i], bottom);
		}
		nvgStrokeWidth(vg, 1.0f);
		nvgStrokeColor(vg, nvgRGBA(255, 233, 0, 70));
		nvgStroke(vg);
		nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		const float valueY = (top + LABEL + bottom) * 0.5f + 0.5f;
		for (int i = 0; i < 6; i++) {
			if (!cells[i].label)
				continue;
			nvgFillColor(vg, nvgRGBA(255, 233, 0, 175));
			cellText(vg, cells[i].label, centres[i], edges[i], edges[i + 1], top + LABEL * 0.5f + 0.5f, 8.5f, 7.0f);
			nvgFillColor(vg, YELLOW_BIDOO);
			cellText(vg, cells[i].value, centres[i], edges[i], edges[i + 1], valueY, 10.0f, 7.0f);
		}
	}

	static void header(NVGcontext *vg, const float top, const std::string &title) {
		nvgFontSize(vg, 12.0f);
		nvgFillColor(vg, YELLOW_BIDOO);
		nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgText(vg, W * 0.5f, top + 8.5f, title.c_str(), NULL);	// level with the P2 button
	}

	static std::string fixed2(const float v) {
		char s[16];
		snprintf(s, sizeof(s), "%.2f", v);
		return s;
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			NVGcontext *vg = args.vg;
			Cell track[6], trigA[6], trigB[6];
			std::string trackTitle, trigTitle;
			bool trigRowB = true;

			if (module) {
				const int p = module->currentPattern, t = module->currentTrack, g = module->currentTrig;
				TrigAttibutes &trig = module->nTrigsAttibutes[p][t][g];

				if (module->trackPage2) {
					char value[16];
					snprintf(value, sizeof(value), "%.4g%%", module->trackSwing[p][t] / 100.0);
					track[0] = {"Swing", value};
				}
				else {
					track[0] = {"Steps", to_string(module->nTracksAttibutes[p][t].getTrackLength())};
					track[1] = {"Speed", zouSpeedLabels[module->nTracksAttibutes[p][t].getTrackSpeed()]};
					track[2] = {"Read", displayReadMode(module->nTracksAttibutes[p][t].getTrackReadMode())};
					track[3] = {"Root", quantizer::rootNotes[module->rootNote[p][t]+1].label};
					track[4] = {"Scale", quantizer::scales[module->scale[p][t]].label};
					track[5] = {"CV1", module->quantizeCV1[p][t] == 0 ? "Free" : M::Traits::QUANTIZED_LABEL};
				}

				if (module->trigPage2) {
					char value[16];
					trigA[0] = {"CV1 End", fixed2(module->trigCV1End[p][t][g])};
					trigA[1] = {"CV2 End", fixed2(module->trigCV2End[p][t][g])};
					snprintf(value, sizeof(value), "%+d", module->trigPitchRamp[p][t][g]);
					trigA[2] = {"Pitch", value};
					snprintf(value, sizeof(value), "%.3g%%", module->trigDistRamp[p][t][g] / 100.0);
					trigA[3] = {"Dist.", value};
					trigRowB = false;
				}
				else {
					trigA[0] = {"Len.", M::timeName(module->trigLength[p][t][g], false)};
					trigA[1] = {"Puls.", to_string(trig.getTrigPulseCount())};
					trigA[2] = {"Dist.", M::timeName(module->trigPulseDistance[p][t][g], true)};
					trigA[3] = {"Type", displayTrigType(trig.getTrigType())};
					trigA[4] = {"Trim", fixed2(module->trigTrim[p][t][g] / (float)M::TICKS)};
					trigA[5] = {"Slide", fixed2(module->trigSlide[p][t][g])};
					trigB[0] = {"CV1", fixed2(module->trigCV1[p][t][g])};
					trigB[1] = {"CV2", fixed2(module->trigCV2[p][t][g])};
					trigB[2] = {"Prob.", displayProba(trig.getTrigProba())};
					if (trig.getTrigProba() < 2)
						trigB[3] = {"Val.", to_string(trig.getTrigCount())};
					if (trig.getTrigProba() == 1)
						trigB[4] = {"Base", to_string(trig.getTrigCountReset())};
					trigB[5] = {"Type", module->trigSlideType[p][t][g] ? "1" : "FULL"};
				}

				const int swingNow = module->trackSwing[p][t];
				std::string after;
				if (module->trackPage2)
					after = " - page 2";
				else if (swingNow != 5000) {
					char swing[24];
					snprintf(swing, sizeof(swing), "  swing %.4g%%", swingNow / 100.0);
					after = swing;
				}
				if (module->fastClock)
					after += "  fast clock";
				nvgFontSize(vg, 12.0f);
				trackTitle = fitTitle(vg, "Pattern " + to_string(p + 1) + " : ", module->labels[t], after);
				trigTitle = "Trig " + to_string(g + 1) + (module->trigPage2 ? " - page 2" : "");
			}
			else {
				track[0] = {"Steps", "16"};
				track[1] = {"Speed", "x1"};
				track[2] = {"Read", "►"};
				track[3] = {"Root", "None"};
				track[4] = {"Scale", "None"};
				track[5] = {"CV1", "Free"};
				trigA[0] = {"Len.", fixed2(M::Traits::PREVIEW_LENGTH)};
				trigA[1] = {"Puls.", "1"};
				trigA[2] = {"Dist.", fixed2(M::Traits::PREVIEW_DISTANCE)};
				trigA[3] = {"Type", "INT."};
				trigA[4] = {"Trim", "0"};
				trigA[5] = {"Slide", fixed2(0.0f)};
				trigB[0] = {"CV1", fixed2(0.0f)};
				trigB[1] = {"CV2", fixed2(0.0f)};
				trigB[2] = {"Prob.", "DICE"};
				trigB[5] = {"Type", "1"};
				trackTitle = "Pattern 0 : Track 0";
				trigTitle = "Trig 1";
			}

			// Track screen: the header, then one row over the knob row.
			screen(vg, TRACK_TOP, TRACK_BOTTOM);
			header(vg, TRACK_TOP, trackTitle);
			tableRow(vg, TRACK_EDGES, TRACK_X, TRACK_TOP + HEADER, TRACK_BOTTOM, track);

			// Trig screen: the header, then a row per knob row; page 2 has one knob row.
			screen(vg, TRIG_TOP, TRIG_BOTTOM);
			header(vg, TRIG_TOP, trigTitle);
			const float rowsTop = TRIG_TOP + HEADER, rowsBottom = TRIG_BOTTOM, middle = (rowsTop + rowsBottom) * 0.5f;
			tableRow(vg, TRIG_EDGES, TRIG_X, rowsTop, middle, trigA);
			if (trigRowB)
				tableRow(vg, TRIG_EDGES, TRIG_X, middle, rowsBottom, trigB);
		}
		Widget::drawLayer(args, layer);
	}

	std::string displayReadMode(int value) {
		switch(value){
			case 0: return "►";
			case 1: return "◄";
			case 2: return "►◄";
			case 3: return "►*";
			case 4: return "►?";
			default: return "";
		}
	}

	std::string displayTrigType(int value) {
		switch(value){
			case 0: return "INT.";
			case 1: return "GATE1";
			case 2: return "GATE2";
			default: return "";
		}
	}

	std::string displayProba(int value) {
		if (value < 1) {
			return "DICE";
		}
		else if (value < 2) {
			return "COUNT";
		}
		else if (value < 3) {
			return "FILL";
		}
		else if (value < 4) {
			return "!FILL";
		}
		else if (value < 5) {
			return "PRE";
		}
		else if (value < 6) {
			return "!PRE";
		}
		else if (value < 7) {
			return "NEI";
		}
		else if (value < 8) {
			return "!NEI";
		}
		else if (value < 9) {
			return "FIRST";
		}
		else {
			return "LAST";
		}
	}

	std::string displayNote(int semitones, int octave) {
		std::string result = "";
		if (semitones == 0)
			return "C" + to_string(octave+1);
		else if (semitones == 1)
			return "C#" + to_string(octave+1);
		else if (semitones == 2)
			return "D" + to_string(octave+1);
		else if (semitones == 3)
			return "D#" + to_string(octave+1);
		else if (semitones == 4)
			return "E" + to_string(octave+1);
		else if (semitones == 5)
			return "F" + to_string(octave+1);
		else if (semitones == 6)
			return "F#" + to_string(octave+1);
		else if (semitones == 7)
			return "G" + to_string(octave+1);
		else if (semitones == 8)
			return "G#" + to_string(octave+1);
		else if (semitones == 9)
			return "A" + to_string(octave+1);
		else if (semitones == 10)
			return "A#" + to_string(octave+1);
		else
			return "B" + to_string(octave+1);
	}
};


struct ZouProbKnob : BidooBlueSnapKnob {
	Widget *ref, *refReset;

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			if (ref && this->getParamQuantity() && (this->getParamQuantity()->getValue() < 1.0f)) {
				ref->visible = true;
				refReset->visible = false;
			}
			else if (ref && this->getParamQuantity() && (this->getParamQuantity()->getValue() < 2.0f)) {
				ref->visible = true;
				refReset->visible = true;
			}
			else {
				ref->visible = false;
				refReset->visible = false;
			}
		}
		Widget::drawLayer(args, layer);
	}
};


template <typename M>
struct ZouSeqWidget : BidooWidget {
	// Every button and key handler on the panel edits the module from the UI
	// thread: run them under the module's edit lock (see ZouSeq::editMutex).
	void onButton(const ButtonEvent &e) override {
		M *m = dynamic_cast<M*>(module);
		if (!m) {
			BidooWidget::onButton(e);
			return;
		}
		std::lock_guard<std::recursive_mutex> lock(m->editMutex);
		BidooWidget::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent &e) override {
		M *m = dynamic_cast<M*>(module);
		if (!m) {
			BidooWidget::onHoverKey(e);
			return;
		}
		std::lock_guard<std::recursive_mutex> lock(m->editMutex);
		BidooWidget::onHoverKey(e);
	}

	std::vector<Widget*> trackKnobsPage1, trackKnobsPage2, trigKnobsPage1, trigKnobsPage2;
	bool shownTrackPage2 = false, shownTrigPage2 = false;

	void showPages(const bool track, const bool trig) {
		if (track != shownTrackPage2) {
			shownTrackPage2 = track;
			for (Widget *w : trackKnobsPage1)
				w->visible = !track;
			for (Widget *w : trackKnobsPage2)
				w->visible = track;
		}
		if (trig != shownTrigPage2) {
			shownTrigPage2 = trig;
			for (Widget *w : trigKnobsPage1)
				w->visible = !trig;
			for (Widget *w : trigKnobsPage2)
				w->visible = trig;
		}
	}

	void step() override {
		BidooWidget::step();
		if (module) {
			M *m = static_cast<M*>(module);
			m->adoptKnobHistory();
			showPages(m->trackPage2, m->trigPage2);
		}
	}

	ZouSeqWidget(M *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, M::Traits::PANEL));
		// zOu MAi's and enCORE's widget. The panel is tools/panels/zouseq_panel.py (sequencer), which draws the boxes and
		// labels at the places below (its names for them in brackets in the comments). The arrangement is the old
		// hand-drawn one; the knobs under the screens, the steps, the keyboard and the page buttons keep their old corners.
		// The LED bezels that show several colours (steps, notes, track on/off, pages) stay as they were; the buttons that
		// show one state are BidooRoundButtons lit by it.

		theme::addScrews(this);

		// The two screens, drawn by the widget where they were
		{
			ZouSeqDisplay<M> *display = new ZouSeqDisplay<M>();
			display->module = module;
			display->box = theme::specificRect(140.0f, 30.0f, 200.0f, 225.0f);
			addChild(display);
		}

		// The global inputs down the left (old corner x 10, y 30 to 210, 45 px apart: LEFT_Y0, LEFT_PITCH), the pattern
		// knob under them at its old corner
		const float kLeftPitch = 45.0f;
		const theme::Pos left = theme::specificCorner(10.0f, 30.0f, theme::kJackSize);
		const int leftIds[5] = {M::EXTCLOCK_INPUT, M::RESET_INPUT, M::G1_INPUT, M::G2_INPUT, M::PATTERN_INPUT};
		for (int i = 0; i < 5; i++)
			addInput(theme::input<PJ301MPort>(left.down(kLeftPitch * i), module, leftIds[i]));
		addParam(theme::atCorner(createParam<ZouPatternBtn<M>>(Vec(), module, M::PATTERN_PARAM), 7.0f, 242.0f));

		// The knobs under the screens, at their old corners (the screens' columns are their centres, ZouSeqDisplay)
		static const float portY0[7] = {30.0f, 75.0f, 120.0f, 165.0f, 210.0f, 255.0f, 294.0f};
		static const float portX0Controls[6] = {142.0f, 175.0f, 208.0f, 241.0f, 284.0f, 336.0f};
		static const float portX1Controls[6] = {147.0f, 184.0f, 221.0f, 258.0f, 295.0f, 332.0f};

		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRACKLENGTH_PARAM), portX0Controls[0], portY0[1]-3));
		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRACKSPEED_PARAM), portX0Controls[1], portY0[1]-3));
		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRACKREADMODE_PARAM), portX0Controls[2], portY0[1]-3));
		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRACKROOTNOTE_PARAM), portX0Controls[3], portY0[1]-3));
		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRACKSCALE_PARAM), portX0Controls[4], portY0[1]-3));
		addParam(theme::atCorner(createParam<CKSS>(Vec(), module, M::TRACKQUANTIZECV1_PARAM), portX0Controls[5]+6, portY0[1]+2));

		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGLENGTH_PARAM), portX1Controls[0], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGPULSECOUNT_PARAM), portX1Controls[1], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGPULSEDISTANCE_PARAM), portX1Controls[2], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, M::TRIGTYPE_PARAM), portX1Controls[3], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGTRIM_PARAM), portX1Controls[4], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGSLIDE_PARAM), portX1Controls[5], portY0[3]+10));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGCV1_PARAM), portX1Controls[0], portY0[4]));
		addParam(theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGCV2_PARAM), portX1Controls[1], portY0[4]));
    addParam(theme::atCorner(createParam<CKSS>(Vec(), module, M::TRIGSLIDETYPE_PARAM), portX1Controls[5]+7, portY0[4]+5));

		ParamWidget *probCountKnob = theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGPROBACOUNT_PARAM), portX1Controls[3], portY0[4]);
		addParam(probCountKnob);
		ParamWidget *probCountResetKnob = theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRIGPROBACOUNTRESET_PARAM), portX1Controls[4], portY0[4]);
		addParam(probCountResetKnob);

		ParamWidget *probKnob = theme::atCorner(createParam<ZouProbKnob>(Vec(), module, M::TRIGPROBA_PARAM), portX1Controls[2], portY0[4]);
		ZouProbKnob *tProbKnob = dynamic_cast<ZouProbKnob*>(probKnob);
		tProbKnob->ref = probCountKnob;
		tProbKnob->refReset = probCountResetKnob;
		addParam(tProbKnob);

		// Page 2: the top row of the trig section, the rest hides.
		for (int id : {M::TRIGLENGTH_PARAM, M::TRIGPULSECOUNT_PARAM, M::TRIGPULSEDISTANCE_PARAM, M::TRIGTYPE_PARAM, M::TRIGTRIM_PARAM, M::TRIGSLIDE_PARAM, M::TRIGCV1_PARAM, M::TRIGCV2_PARAM, M::TRIGPROBA_PARAM, M::TRIGPROBACOUNT_PARAM, M::TRIGPROBACOUNTRESET_PARAM, M::TRIGSLIDETYPE_PARAM})
			trigKnobsPage1.push_back(getParam(id));
		{
			static const int ids[4] = {M::TRIGCV1END_PARAM, M::TRIGCV2END_PARAM, M::TRIGPITCHRAMP_PARAM, M::TRIGDISTRAMP_PARAM};
			for (int i = 0; i < 4; i++) {
				ParamWidget *w = i == 2 ? (ParamWidget*)theme::atCorner(createParam<BidooBlueSnapKnob>(Vec(), module, ids[i]), portX1Controls[i], portY0[3]+10) : (ParamWidget*)theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, ids[i]), portX1Controls[i], portY0[3]+10);
				w->visible = false;
				addParam(w);
				trigKnobsPage2.push_back(w);
			}
		}
		// Track page 2: the swing, the rest hides.
		for (int id : {M::TRACKLENGTH_PARAM, M::TRACKSPEED_PARAM, M::TRACKREADMODE_PARAM, M::TRACKROOTNOTE_PARAM, M::TRACKSCALE_PARAM, M::TRACKQUANTIZECV1_PARAM})
			trackKnobsPage1.push_back(getParam(id));
		{
			ParamWidget *w = theme::atCorner(createParam<BidooBlueKnob>(Vec(), module, M::TRACKSWING_PARAM), portX0Controls[0], portY0[1]-3);
			w->visible = false;
			addParam(w);
			trackKnobsPage2.push_back(w);
		}
		// In the top left corner of each screen.
		addParam(theme::atCorner(createParam<ZouScreenBtn<M>>(Vec(), module, M::TRACKPAGE2_PARAM), 141.0f, 31.0f));
		addParam(theme::atCorner(createParam<ZouScreenBtn<M>>(Vec(), module, M::TRIGPAGE2_PARAM), 141.0f, 108.0f));

		// FILL and RUN in their boxes (old corners y 298, x 10 and 74: FILL_Y, RUN_X), each with its button at the end of
		// its line: BidooRoundButtons at the old CKD6s' centres (FILL_BUTTON_X, RUN_BUTTON_X), on their jack's row (0.15 px
		// up), momentary as before, lit while fill is on (the old blue light's state) and while running
		const float kFillButtonX = 54.0f, kRunButtonX = 118.0f;
		const theme::Pos fill = theme::specificCorner(10.0f, 298.0f, theme::kJackSize);
		const theme::Pos run = theme::specificCorner(74.0f, 298.0f, theme::kJackSize);
		addInput(theme::input<PJ301MPort>(fill, module, M::FILL_INPUT));
		BidooRoundButton *fillButton = theme::param<BidooRoundButton>(theme::sameRow(fill, kFillButtonX), module, M::FILL_PARAM);
		fillButton->momentary = true;
		fillButton->litBy = [=]() { return module && module->lights[M::FILL_LIGHT].getBrightness() > 0.5f; };
		addParam(fillButton);
		addInput(theme::input<PJ301MPort>(run, module, M::RUN_INPUT));
		BidooRoundButton *runButton = theme::param<BidooRoundButton>(theme::sameRow(run, kRunButtonX), module, M::RUN_PARAM);
		runButton->momentary = true;
		runButton->litBy = [=]() { return module && module->run; };
		addParam(runButton);

		// The page buttons (red: the playhead's page, blue: the page shown), at their old corners
		for (int i = 0; i < 4; i++)
			addParam(theme::atCorner(createLightParam<ZouPageBtn<M>>(Vec(), module, M::TRIGPAGE_PARAM + i, M::TRIGPAGE_LIGHTS + 3 * i), 378.5f + 19.0f * i, 314.5f));

		// The tracks, 28 px apart (TRACK_PITCH): the reset and on/off inputs at their old corners (50 and 70, 67: RST_X,
		// ACT_X, TRACK_Y0), the on/off button on their row (old corner x 90, 0.13 px up: ONOFF_X; green on, blue solo),
		// the select button a BidooRoundButton lit on the selected track, 2.2 px right of the old one (SEL_X)
		const float kTrackPitch = 28.0f, kSelX = 125.0f;
		const theme::Size kBezelSize = {21.26028f, 21.25987f};   // LEDLightBezel (VCVBezel.svg)
		const theme::Pos rst = theme::specificCorner(50.0f, 67.0f, theme::kTinyJackSize);
		const theme::Pos act = theme::specificCorner(70.0f, 67.0f, theme::kTinyJackSize);
		const theme::Pos onOff = theme::colRow(theme::specificCorner(90.0f, 64.0f, kBezelSize), rst);
		const theme::Pos sel = theme::sameRow(rst, kSelX);
		for (int i = 0; i < 8; i++) {
			const float dy = kTrackPitch * i;
			addInput(theme::input<TinyPJ301MPort>(rst.down(dy), module, M::TRACKRESET_INPUTS + i));
			addInput(theme::input<TinyPJ301MPort>(act.down(dy), module, M::TRACKACTIVE_INPUTS + i));
			addParam(theme::place(createLightParam<ZouTrackOnOffBtn<M>>(Vec(), module, M::TRACKSONOFF_PARAMS + i, M::TRACKSONOFF_LIGHTS + 3 * i), onOff.down(dy)));
			ZouTrackSelectBtn<M> *b = theme::param<ZouTrackSelectBtn<M>>(sel.down(dy), module, M::TRACKSELECT_PARAMS + i);
			b->litBy = [=]() { return module && module->currentTrack == i; };
			addParam(b);
		}

		// The outputs, 20 px apart both ways from their old first corner (375, 65: OUT_X0, OUT_Y0, OUT_PITCH), the poly
		// outputs as a ninth row
		const float kOutPitch = 20.0f;
		const theme::Pos out = theme::specificCorner(375.0f, 65.0f, theme::kTinyJackSize);
		const int outIds[4] = {M::GATE_OUTPUTS, M::VO_OUTPUTS, M::CV1_OUTPUTS, M::CV2_OUTPUTS};
		const int polyIds[4] = {M::POLY_GATE_OUTPUT, M::POLY_VO_OUTPUT, M::POLY_CV1_OUTPUT, M::POLY_CV2_OUTPUT};
		for (int j = 0; j < 4; j++) {
			for (int i = 0; i < 8; i++)
				addOutput(theme::output<TinyPJ301MPort>(out.right(kOutPitch * j).down(kOutPitch * i), module, outIds[j] + i));
			addOutput(theme::output<TinyPJ301MPort>(out.right(kOutPitch * j).down(kOutPitch * 8), module, polyIds[j]));
		}

		// The steps at their old corners (their colours are their states)
		for (int i = 0; i < 16; i++)
			addParam(theme::atCorner(createLightParam<ZouStepBtn<M>>(Vec(), module, M::STEPS_PARAMS + i, M::STEPS_LIGHTS + i * 3), 12.0f + 28.0f * i, 330.0f));

		// The octaves: BidooRoundButtons lit on the trig's octave, 22 px apart (OCTAVE_PITCH; the old 10.6 px bezels were
		// 19 apart) and centred where the old row was (OCTAVE_X0), 1 px lower (OCTAVE_Y) so that their numbers clear the knobs
		const float kOctavePitch = 22.0f;
		const theme::Pos octave = theme::specific(175.8f, 262.8f);
		for (int i = 0; i < 7; i++) {
			ZouOctaveBtn<M> *b = theme::param<ZouOctaveBtn<M>>(octave.right(kOctavePitch * i), module, M::OCTAVE_PARAMS + i);
			b->litBy = [=]() { return module && module->lights[M::OCTAVE_LIGHTS + 3 * i + 2].getBrightness() > 0.5f; };
			addParam(b);
		}

		// The keyboard at its old corners (white keys white, the trig's note green)
		const float xKeyboardAnchor = 140.0f;
		const float yKeyboardAnchor = 255.0f;
		static const float keyX[12] = {0.0f, 15.0f, 30.0f, 45.0f, 60.0f, 90.0f, 105.0f, 120.0f, 135.0f, 150.0f, 165.0f, 180.0f};
		static const float keyY[12] = {40.0f, 20.0f, 40.0f, 20.0f, 40.0f, 40.0f, 20.0f, 40.0f, 20.0f, 40.0f, 20.0f, 40.0f};
		for (int i = 0; i < 12; i++)
			addParam(theme::atCorner(createLightParam<ZouNoteBtn<M>>(Vec(), module, M::NOTE_PARAMS + i, M::NOTE_LIGHTS + 3 * i), xKeyboardAnchor + keyX[i], yKeyboardAnchor + keyY[i]));

		// The record section: its inputs at their old corners (327 and 356, 360: GATE_X, VO_X, REC_Y), REC and QNT
		// BidooRoundButtons, latched as before, at the old LED buttons' centres on the inputs' row (1 px lower: REC_X, QNT_X)
		const float kRecX = 305.5f, kQntX = 393.5f;
		const theme::Pos recGate = theme::specificCorner(327.0f, 360.0f, theme::kTinyJackSize);
		addParam(theme::param<BidooRoundButton>(theme::sameRow(recGate, kRecX), module, M::RECORD_PARAM));
		addInput(theme::input<TinyPJ301MPort>(recGate, module, M::GATE_INPUT));
		addInput(theme::input<TinyPJ301MPort>(theme::specificCorner(356.0f, 360.0f, theme::kTinyJackSize), module, M::VO_INPUT));
		addParam(theme::param<BidooRoundButton>(theme::sameRow(recGate, kQntX), module, M::QUANTIZE_PARAM));
	}

	struct labelTextField : TextField {
		M *module;

		labelTextField() {
			this->box.pos.x = 50;
			this->box.size.x = 160;
			this->multiline = false;
		}

		void onChange(const event::Change& e) override {
			std::lock_guard<std::recursive_mutex> lock(module->editMutex);
			module->editLabel(module->currentTrack, text);
		};
	};

	// A slider of the euclidean fill: hits up to the track's Steps, rotation below them.
	struct EuclidQuantity : Quantity {
		M *module;
		bool rotation;

		float *value() {return rotation ? &module->euclidRotation : &module->euclidHits;}
		void setValue(float v) override {*value() = clamp(v, getMinValue(), getMaxValue());}
		float getValue() override {return *value();}
		float getMinValue() override {return 0.0f;}
		float getMaxValue() override {
			const int len = module->nTracksAttibutes[module->currentPattern][module->currentTrack].getTrackLength();
			return rotation ? len - 1 : len;
		}
		float getDefaultValue() override {return rotation ? 0.0f : 4.0f;}
		std::string getLabel() override {return rotation ? "Rotation" : "Hits";}
		std::string getDisplayValueString() override {return to_string((int)getValue());}
	};

	struct SwingQuantity : Quantity {
		M *module;
		void setValue(float v) override {module->editSwing(module->currentTrack, (int)std::lround(clamp(v, 50.f, 75.f) * 100.f));}
		float getValue() override {return module->trackSwing[module->currentPattern][module->currentTrack] / 100.f;}
		float getMinValue() override {return 50.f;}
		float getMaxValue() override {return 75.f;}
		float getDefaultValue() override {return 50.f;}
		std::string getLabel() override {return "Swing";}
		std::string getUnit() override {return " %";}
	};

	struct SwingSlider : ui::Slider {
		SwingSlider(M *module) {
			SwingQuantity *q = new SwingQuantity;
			q->module = module;
			quantity = q;
			box.size.x = 200.0f;
		}
		~SwingSlider() {
			delete quantity;
		}
	};

	struct EuclidSlider : ui::Slider {
		EuclidSlider(M *module, const bool rotation) {
			EuclidQuantity *q = new EuclidQuantity;
			q->module = module;
			q->rotation = rotation;
			quantity = q;
			box.size.x = 200.0f;
		}
		~EuclidSlider() {
			delete quantity;
		}
	};

	// A menu line: runs the edit under the module's edit lock.
	template <typename F>
	static MenuItem *item(M *module, const std::string &text, F edit) {
		return createMenuItem(text, "", [=]() {
			std::lock_guard<std::recursive_mutex> lock(module->editMutex);
			edit();
		});
	}

	void appendContextMenu(Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		M *module = dynamic_cast<M*>(this->module);
		assert(module);

		menu->addChild(new MenuSeparator());

		menu->addChild(createBoolMenuItem("Free trig lengths and distances (off: musical values)", "",
			[=]() {return module->freeTimes;},
			[=](bool on) {
				module->freeTimes = on;
				module->updateTrigToParams();
			}));
		if constexpr (M::INTERPOLATE) {
			menu->addChild(createIndexSubmenuItem("Clock mode", {
					"Step: one pulse a step, the head moves between clocks",
					"Fast: 32 pulses a step (tOCAnTe's /128 output), the head moves on clocks only"},
				[=]() {return module->fastClock ? 1 : 0;},
				[=](size_t mode) {
					std::lock_guard<std::recursive_mutex> lock(module->editMutex);
					module->fastClock = mode == 1;
					module->updateClockInfo();
				}));
		}

		InstantiateExpanderItem *expItem = createMenuItem<InstantiateExpanderItem>("Add expander", "");
		expItem->module = module;
		expItem->model = M::Traits::expanderModel();
		expItem->posit = box.pos.plus(math::Vec(box.size.x,0));
		menu->addChild(expItem);

		menu->addChild(new MenuSeparator());

		menu->addChild(createSubmenuItem("Trig", "", [=](ui::Menu* menu) {
			static const std::pair<const char*, ZouTrigOp> items[] = {
				{"Erase (over+E)", ZouTrigOp::ERASE}, {"Copy (over+C)", ZouTrigOp::COPY}, {"Paste (over+V)", ZouTrigOp::PASTE},
				{"Rand Note (over+R)", ZouTrigOp::RAND_NOTE}, {"Rand Note+ (over+T)", ZouTrigOp::RAND_NOTE_PLUS}, {"Rand Prob (over+Y)", ZouTrigOp::RAND_PROB},
				{"Full Rand (over+U)", ZouTrigOp::FULL_RAND}, {"Rand CV1 (over+F)", ZouTrigOp::RAND_CV1}, {"Rand CV2 (over+G)", ZouTrigOp::RAND_CV2},
				{"Move Up (over+W)", ZouTrigOp::UP}, {"Move Down (over+S)", ZouTrigOp::DOWN}};
			for (const auto &it : items) {
				const ZouTrigOp op = it.second;
				menu->addChild(item(module, it.first, [=]() { zouTrigEdit(module, op, module->currentTrig); }));
			}
		}));

		menu->addChild(createSubmenuItem("Track", "", [=](ui::Menu* menu) {
			static const std::pair<const char*, ZouTrackOp> items[] = {
				{"Erase (over+E)", ZouTrackOp::ERASE}, {"Copy (over+C)", ZouTrackOp::COPY}, {"Paste (over+V)", ZouTrackOp::PASTE},
				{"Rand (over+R)", ZouTrackOp::RAND}, {"Rand Notes (over+T)", ZouTrackOp::RAND_NOTES}, {"Rand Notes+ (over+Y)", ZouTrackOp::RAND_NOTES_PLUS},
				{"Rand Probs (over+U)", ZouTrackOp::RAND_PROBS}, {"Rand CV1 (over+F)", ZouTrackOp::RAND_CV1}, {"Rand CV2 (over+G)", ZouTrackOp::RAND_CV2},
				{"Move Up (over+W)", ZouTrackOp::UP}, {"Move Down (over+S)", ZouTrackOp::DOWN}, {"Move Left (over+A)", ZouTrackOp::LEFT}, {"Move Right (over+D)", ZouTrackOp::RIGHT}};
			menu->addChild(item(module, module->slideMode[module->currentPattern][module->currentTrack] ? "Slide time✓/rate const." : "Slide time/rate✓ const.", [=]() { zouTrackEdit(module, ZouTrackOp::SLIDE_MODE, module->currentTrack); }));
			menu->addChild(createMenuItem("Hold CV1 and CV2 between notes", CHECKMARK(module->cvHold[module->currentPattern][module->currentTrack]), [=]() {
				std::lock_guard<std::recursive_mutex> lock(module->editMutex);
				zouTrackEdit(module, ZouTrackOp::CV_HOLD, module->currentTrack);
			}));
			for (const auto &it : items) {
				const ZouTrackOp op = it.second;
				menu->addChild(item(module, it.first, [=]() { zouTrackEdit(module, op, module->currentTrack); }));
			}

			menu->addChild(new SwingSlider(module));
			menu->addChild(createSubmenuItem("Euclidean", "", [=](ui::Menu* menu) {
				menu->addChild(new EuclidSlider(module, false));
				menu->addChild(new EuclidSlider(module, true));
				menu->addChild(item(module, "Fill on the track's Steps (over+B)", [=]() { zouTrackEdit(module, ZouTrackOp::EUCLID, module->currentTrack); }));
			}));

			// Add label input
			auto holder = new rack::Widget;
			holder->box.size.x = 220; // This value will determine the width of the menu
			holder->box.size.y = 20;

			auto lab = new rack::Label;
			lab->text = "Label: ";
			lab->box.size = 50; // label box size determins the bounding box around #1, #2, #3 etc.
			holder->addChild(lab);

			auto textfield = new labelTextField();
			textfield->module = module;
			textfield->text = module->labels[module->currentTrack];
			holder->addChild(textfield);

			menu->addChild(holder);
		}));

		menu->addChild(createSubmenuItem("Pattern", "", [=](ui::Menu* menu) {
			static const std::pair<const char*, ZouPatternOp> items[] = {
				{"Erase (over+E)", ZouPatternOp::ERASE}, {"Copy (over+C)", ZouPatternOp::COPY}, {"Paste (over+V)", ZouPatternOp::PASTE},
				{"Rand (over+R)", ZouPatternOp::RAND}, {"Full Rand (over+T)", ZouPatternOp::FULL_RAND}};
			for (const auto &it : items) {
				const ZouPatternOp op = it.second;
				menu->addChild(item(module, it.first, [=]() { zouPatternEdit(module, op); }));
			}
		}));

		menu->addChild(createSubmenuItem("Page", "", [=](ui::Menu* menu) {
			static const std::pair<const char*, ZouPageOp> items[] = {
				{"Erase (over+E)", ZouPageOp::ERASE}, {"Copy (over+C)", ZouPageOp::COPY}, {"Paste (over+V)", ZouPageOp::PASTE},
				{"Rand Notes (over+T)", ZouPageOp::RAND_NOTES}, {"Rand Notes+ (over+Y)", ZouPageOp::RAND_NOTES_PLUS}, {"Rand Probs (over+U)", ZouPageOp::RAND_PROBS},
				{"Rand CV1 (over+F)", ZouPageOp::RAND_CV1}, {"Rand CV2 (over+G)", ZouPageOp::RAND_CV2}};
			for (const auto &it : items) {
				const ZouPageOp op = it.second;
				menu->addChild(item(module, it.first, [=]() { zouPageEdit(module, op, module->trigPage); }));
			}
		}));
	}
};
