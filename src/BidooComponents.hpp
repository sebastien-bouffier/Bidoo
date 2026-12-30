#pragma once
#include "componentlibrary.hpp"
#include "random.hpp"
#include <vector>
#include <jansson.h>
#include "widget/Widget.hpp"
#include "ui/Slider.hpp"
#include <iostream>
#include "BidooTheme.hpp"
#include "WaveStyle.hpp"

using namespace std;

namespace rack {

// A Bidoo knob: its face res/ComponentLibrary/<name>.svg and its background
// <name>-bg.svg, without Rack's shadow.
template <class K>
inline void bidooKnobLook(K *knob, const std::string &name) {
	knob->setSvg(Svg::load(asset::plugin(pluginInstance, "res/ComponentLibrary/" + name + ".svg")));
	knob->bg->setSvg(Svg::load(asset::plugin(pluginInstance, "res/ComponentLibrary/" + name + "-bg.svg")));
	knob->shadow->opacity = 0.0f;
}

// A Bidoo push button: res/ComponentLibrary/<name>_0.svg up, <name>_1.svg
// held, without Rack's shadow.
inline void bidooButtonLook(app::SvgSwitch *button, const std::string &name) {
	button->momentary = true;
	button->addFrame(APP->window->loadSvg(asset::plugin(pluginInstance, "res/ComponentLibrary/" + name + "_0.svg")));
	button->addFrame(APP->window->loadSvg(asset::plugin(pluginInstance, "res/ComponentLibrary/" + name + "_1.svg")));
	button->shadow->opacity = 0.0f;
}

struct BidooRoundBlackSnapKnob : RoundBlackSnapKnob {
	BidooRoundBlackSnapKnob() { bidooKnobLook(this, "BlackKnobBidoo"); }
};

struct BidooRoundBlackKnob : RoundBlackKnob {
	BidooRoundBlackKnob() { bidooKnobLook(this, "BlackKnobBidoo"); }
};

struct BidooBlueKnob : RoundKnob {
	BidooBlueKnob() { bidooKnobLook(this, "BlueKnobBidoo"); }
};

struct BidooGreenKnob : RoundKnob {
	BidooGreenKnob() { bidooKnobLook(this, "GreenKnobBidoo"); }
};

struct BidooRedKnob : RoundKnob {
	BidooRedKnob() { bidooKnobLook(this, "RedKnobBidoo"); }
};

struct BidooHugeRedKnob : RoundKnob {
	BidooHugeRedKnob() { bidooKnobLook(this, "HugeRedKnobBidoo"); }
};

struct BidooHugeBlueKnob : RoundKnob {
	BidooHugeBlueKnob() { bidooKnobLook(this, "HugeBlueKnobBidoo"); }
};

struct BidooLargeBlueKnob : RoundKnob {
	BidooLargeBlueKnob() { bidooKnobLook(this, "LargeBlueKnobBidoo"); }
};

struct BidooSmallBlueKnob : RoundKnob {
	BidooSmallBlueKnob() { bidooKnobLook(this, "SmallBlueKnobBidoo"); }
};

struct BidooSmallSnapBlueKnob : RoundBlackSnapKnob {
	BidooSmallSnapBlueKnob() { bidooKnobLook(this, "SmallBlueKnobBidoo"); }
};

struct BidooBlueSnapKnob : RoundBlackSnapKnob  {
	BidooBlueSnapKnob() { bidooKnobLook(this, "BlueKnobBidoo"); }
};

struct BidooBlueSnapTrimpot : Trimpot  {
	BidooBlueSnapTrimpot() {
		bidooKnobLook(this, "BlueTrimpotBidoo");
		snap = true;
		smooth = false;
	}
};

struct BidooBlueTrimpot : Trimpot {
	BidooBlueTrimpot() { bidooKnobLook(this, "BlueTrimpotBidoo"); }
};

struct BlueCKD6 : app::SvgSwitch {
	BlueCKD6() { bidooButtonLook(this, "BlueCKD6"); }
};

struct BlueBtn : app::SvgSwitch {
	std::string caption;

	BlueBtn() { bidooButtonLook(this, "BlueBtn"); }

	void draw(const DrawArgs &args) override {
		SvgSwitch::draw(args);
		nvgFontSize(args.vg, 12.0f);
		nvgTextAlign(args.vg, NVG_ALIGN_CENTER);
		nvgText(args.vg, 8.0f, 12.0f, (caption).c_str(), NULL);
	}
};

struct RedBtn : app::SvgSwitch {
	std::string caption;

	RedBtn() { bidooButtonLook(this, "RedBtn"); }

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1) {
			nvgFontSize(args.vg, 12.0f);
			nvgTextAlign(args.vg, NVG_ALIGN_CENTER);
			nvgText(args.vg, 8.0f, 12.0f, (caption).c_str(), NULL);
		}
		Widget::drawLayer(args, layer);
	}

};

struct SaveBtn : app::SvgSwitch {
	SaveBtn() { bidooButtonLook(this, "SaveBtn"); }
};

struct Rnd2Btn : app::SvgSwitch {
	Rnd2Btn() { bidooButtonLook(this, "Rnd2Btn"); }
};

struct MuteBtn : app::SvgSwitch {
	MuteBtn() { bidooButtonLook(this, "MuteBtn"); }
};

struct SoloBtn : app::SvgSwitch {
	SoloBtn() { bidooButtonLook(this, "SoloBtn"); }
};

struct RndBtn : app::SvgSwitch {
	RndBtn() { bidooButtonLook(this, "RndBtn"); }
};

struct LeftBtn : app::SvgSwitch {
	LeftBtn() { bidooButtonLook(this, "LeftBtn"); }
};

struct RightBtn : app::SvgSwitch {
	RightBtn() { bidooButtonLook(this, "RightBtn"); }
};

struct UpBtn : app::SvgSwitch {
	UpBtn() { bidooButtonLook(this, "UpBtn"); }
};

struct DownBtn : app::SvgSwitch {
	DownBtn() { bidooButtonLook(this, "DownBtn"); }
};

struct BidooColoredKnob : RoundKnob {
	BidooColoredKnob() { bidooKnobLook(this, "ColoredKnobBidoo"); }

	// Rack caches the SVG, so every knob shares its shapes: the colour must be set right
	// before this knob's framebuffer renders (inside draw), not after it (drawLayer)
	void draw(const DrawArgs& args) override {
		if (getParamQuantity() && sw->svg && sw->svg->handle) {
			for (NSVGshape *shape = sw->svg->handle->shapes; shape != NULL; shape = shape->next) {
				if (std::string(shape->id) == "bidooKnob") {
					shape->fill.color = (((unsigned int)42+(unsigned int)getParamQuantity()->getValue()*21) | (((unsigned int)87-(unsigned int)getParamQuantity()->getValue()*8) << 8) | (((unsigned int)117-(unsigned int)getParamQuantity()->getValue()) << 16));
					shape->fill.color |= (unsigned int)(255) << 24;
				}
			}
		}
		RoundKnob::draw(args);
	}

};

struct BidooMorphKnob : RoundKnob {
	BidooMorphKnob() { bidooKnobLook(this, "SpiralKnobBidoo"); }
};

struct BidooColoredTrimpot : RoundKnob {
	NSVGshape *tShape = NULL;
	NSVGshape *tShapeInterior = NULL;

	BidooColoredTrimpot() {
		minAngle = -0.75f*M_PI;
		maxAngle = 0.75f*M_PI;
		bidooKnobLook(this, "TrimpotBidoo");

		if (bg->svg && bg->svg->handle && bg->svg->handle->shapes) {
			for (NSVGshape *shape = bg->svg->handle->shapes; shape != NULL; shape = shape->next) {
				std::string str(shape->id);
				if (str == "bidooKnob") {
					tShape = shape;
				}
				if (str == "bidooInterior") {
					tShapeInterior = shape;
				}
			}
		}
	}

	// blue at 0, pink at 1. The shapes belong to Rack's shared SVG: set them right before
	// this knob's framebuffer renders (inside draw); drawLayer came after it, so every
	// trimpot showed the colour of whichever knob was drawn last
	void draw(const DrawArgs& args) override {
		if (getParamQuantity()) {
			float v = clamp(getParamQuantity()->getValue(), 0.f, 1.f);
			unsigned int c = (unsigned int)(42 + v * 210) | (unsigned int)(87 - v * 80) << 8 | (unsigned int)(117 - v * 10) << 16 | 255u << 24;
			if (tShape)
				tShape->fill.color = c;
			if (tShapeInterior)
				tShapeInterior->fill.color = c;
		}
		RoundKnob::draw(args);
	}

};

struct BidooSlidePotLong : app::SvgSlider {
	BidooSlidePotLong() {
		snap = true;
		maxHandlePos = Vec(0.0f, 0.0f);
		minHandlePos = Vec(0.0f, 84.0f);
		background->svg = APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/bidooSlidePotLong.svg"));
		background->wrap();
		background->box.pos = Vec(0.0f, 0.0f);
		box.size = background->box.size;
		handle->svg = APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/bidooSlidePotHandle.svg"));
		handle->wrap();
	}
};

struct BidooSlidePotShort : app::SvgSlider {
	BidooSlidePotShort() {
		snap = true;
		maxHandlePos = Vec(0.0f, 0.0f);
		minHandlePos = Vec(0.0f, 60.0f);
		background->svg = APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/bidooSlidePotShort.svg"));
		background->wrap();
		background->box.pos = Vec(0.0f, 0.0f);
		box.size = background->box.size;
		handle->svg = APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/bidooSlidePotHandle.svg"));
		handle->wrap();
	}
};

struct CKSS8 : app::SvgSwitch {
	CKSS8() {
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_0.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_1.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_2.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_3.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_4.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_5.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_6.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS8_7.svg")));
		sw->wrap();
		box.size = sw->box.size;
		shadow->opacity = 0.0f;
	}
};

struct CKSS4 : app::SvgSwitch {
	CKSS4() {
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS4_0.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS4_1.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS4_2.svg")));
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/CKSS4_3.svg")));
		sw->wrap();
		box.size = sw->box.size;
		shadow->opacity = 0.0f;
	}
};

struct TinyPJ301MPort : app::SvgPort {
	TinyPJ301MPort() {
		setSvg(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/TinyPJ301M.svg")));
		sw->wrap();
		box.size = sw->box.size;
	}
};

struct MiniLEDButton : app::SvgSwitch {
	MiniLEDButton() {
		momentary = true;
		addFrame(APP->window->loadSvg(asset::plugin(pluginInstance,"res/ComponentLibrary/miniLEDButton.svg")));
	}
};

// A round panel button drawn in the screens' orange when on; inner is the size of its centre; faded when dimmed says so.
struct BidooRoundButton : app::Switch {
	float inner = 0.68f;
	std::function<bool()> dimmed;
	std::function<bool()> litBy;   // a state the module shows here (a radio choice), instead of the param's value
	NVGcolor litColor = theme::kLitOrange;   // another colour only where the button names a colour (fLAME's schemes)
	std::function<NVGcolor()> litColorBy;   // a colour the module's state picks (HUITRE: red waiting, green taken)
	NVGcolor unlitColor = theme::kButtonWhite;   // off: white, or black where off means "not selected" (HUITRE, SAISON)
	BidooRoundButton() {
		box.size = Vec(20, 20);
	}
	void draw(const DrawArgs &args) override {
		if (dimmed && dimmed())
			nvgGlobalAlpha(args.vg, 0.3f);
		const float c = box.size.x / 2;
		engine::ParamQuantity *pq = getParamQuantity();
		const bool lit = litBy ? litBy() : pq && pq->getValue() > 0.5f;
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, c, c, c - 0.5f);
		nvgFillColor(args.vg, theme::kScreenBlack);
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, c, c, c * inner);
		nvgFillColor(args.vg, lit ? (litColorBy ? litColorBy() : litColor) : unlitColor);
		nvgFill(args.vg);
	}
};

struct BidooLEDButton : LEDButton {
	BidooLEDButton() {

	}
};

template <typename TBase>
struct SmallLEDBezelLight : VCVBezelLight<TBase> {
	SmallLEDBezelLight() {
		this->borderColor = color::BLACK_TRANSPARENT;
		this->bgColor = color::BLACK_TRANSPARENT;
		this->box.size = math::Vec(8, 8);
	}
};

// Rack's own bezel (VCVBezel.svg, VCV's drawing under CC BY-NC 4.0: loaded from Rack, never copied into res, F-1556),
// drawn at half its size, as the copy we shipped was.
inline void addHalfVCVBezel(app::SvgSwitch *w) {
	w->addFrame(Svg::load(asset::system("res/ComponentLibrary/VCVBezel.svg")));
	math::Vec size = w->sw->box.size.div(2.f);
	widget::TransformWidget *half = new widget::TransformWidget;
	half->box.size = size;
	half->scale(math::Vec(0.5f, 0.5f));
	w->fb->removeChild(w->sw);
	half->addChild(w->sw);
	w->fb->addChild(half);
	w->box.size = w->fb->box.size = w->shadow->box.size = size;
	w->shadow->box.pos = math::Vec(0, size.y * 0.10f);
}

struct SmallLEDBezel : app::SvgSwitch {
	SmallLEDBezel() {
		momentary = true;
		addHalfVCVBezel(this);
		this->box.size = math::Vec(10.63f, 10.63f);
	}
};

struct SmallLEDBezelSwitch : app::SvgSwitch {
	SmallLEDBezelSwitch() {
		momentary = false;
		addHalfVCVBezel(this);
		this->box.size = math::Vec(10.63f, 10.63f);
	}
};

template <typename TLightBase = WhiteLight>
struct SmallLEDLightBezel : SmallLEDBezel {
	app::ModuleLightWidget* light;

	SmallLEDLightBezel() {
		light = new SmallLEDBezelLight<TLightBase>;
		// Move center of light to center of box
		light->box.pos = box.size.div(2).minus(light->box.size.div(2));
		addChild(light);
	}

	app::ModuleLightWidget* getLight() { return light;}
};

template <typename TLightBase = WhiteLight>
struct SmallLEDLightBezelSwitch : SmallLEDBezelSwitch {
	app::ModuleLightWidget* light;

	SmallLEDLightBezelSwitch() {
		light = new SmallLEDBezelLight<TLightBase>;
		// Move center of light to center of box
		light->box.pos = box.size.div(2).minus(light->box.size.div(2));
		addChild(light);
	}

	app::ModuleLightWidget* getLight() { return light;}
};

// A context menu slider that owns its quantity: Rack's ui::Slider never deletes it, so a `new` quantity
// given to a plain ui::Slider is lost each time the menu closes.
struct OwningSlider : ui::Slider {
	OwningSlider(Quantity *q, float width) {
		quantity = q;
		box.size.x = width;
	}
	~OwningSlider() override {
		delete quantity;
	}
};

} // namespace rack
