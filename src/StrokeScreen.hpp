#pragma once
#include <rack.hpp>

using namespace rack;

// The screen a module is painted on with the mouse (EMILE's canvas, PRISME's
// bars): a stroke follows the mouse while it drags, also outside the screen,
// and `mouse` is where the brush is shown while the mouse hovers. S gives
// `module` (stroking, moveStroke(x, y), endStroke()) and toStroke(p, x, y), the
// screen's point in the module's coordinates; its onButton begins the stroke.
template <class S>
struct StrokeScreen : OpaqueWidget {
	bool hovering = false;
	Vec mouse;            // where the brush is, in the screen's coordinates

	S &self() { return static_cast<S&>(*this); }

	// the mouse in the screen's coordinates, also while it drags outside
	Vec mouseHere() {
		return APP->scene->getMousePos().minus(getAbsoluteOffset(Vec(0, 0))).div(getAbsoluteZoom());
	}

	// The wheel over the screen: the next of the n sizes (the menu's) up or down from v.
	static float nextSize(const float *sizes, int n, float v, bool up) {
		int i = 0;
		while (i < n - 1 && sizes[i] < v)
			i++;
		return sizes[clamp(i + (up ? 1 : -1), 0, n - 1)];
	}

	void onDragMove(const DragMoveEvent &e) override {
		auto *module = self().module;
		if (module && module->stroking) {
			mouse = mouseHere();
			float x, y;
			self().toStroke(mouse, x, y);
			module->moveStroke(x, y);
			return;
		}
		OpaqueWidget::onDragMove(e);
	}

	void onDragEnd(const DragEndEvent &e) override {
		auto *module = self().module;
		if (module && module->stroking) {
			module->endStroke();
			return;
		}
		OpaqueWidget::onDragEnd(e);
	}

	void onHover(const HoverEvent &e) override {
		OpaqueWidget::onHover(e);
		hovering = true;
		mouse = e.pos;
	}

	void onLeave(const LeaveEvent &e) override {
		hovering = false;
		OpaqueWidget::onLeave(e);
	}
};
