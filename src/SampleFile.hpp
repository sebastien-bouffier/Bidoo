#pragma once
#include <rack.hpp>
#include "plugin.hpp"
#include "BidooComponents.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include "osdialog.h"

using namespace rack;

// What the modules that play one sample file share: the thread that loads the
// file (eDsaroS, OUAIve), the screen that zooms on it (eDsaroS, OUAIve, cANARd)
// and the "Load sample" menu item and file drop (those and POUPRE, maGma, oAï).

// The loader of eDsaroS and OUAIve: one file, loaded on a thread of its own at
// the engine's rate, and again when that rate changes (the audio thread sets
// reloadRate). M gives `retired`, the sample the audio thread let go of, which
// the worker frees, and decode(path, rate), which reads the file on the worker
// and hands the sample over with publish(). With MARK_RELOAD a reload sets
// `loading` while it runs, so the audio thread stops asking (OUAIve); without
// it, only a load from the UI does (eDsaroS).
template <class M, bool MARK_RELOAD>
struct SampleWorker {
	std::string lastPath;   // the file asked for: written under jobMutex, by the UI thread
	std::thread worker;
	std::mutex jobMutex;
	std::condition_variable jobCv;
	std::string jobPath;
	float jobRate = 0.f;
	bool jobRequested = false;
	std::atomic<bool> quit{false};
	std::atomic<float> reloadRate{0.f};  // set by the audio thread when the engine rate changes
	std::atomic<bool> loading{false};

	M &self() { return static_cast<M&>(*this); }

	static float engineRate() {
		return (APP && APP->engine) ? APP->engine->getSampleRate() : 48000.f;
	}

	// The module's constructor starts the worker, and its destructor stops it
	// before freeing the samples.
	void startWorker() {
		worker = std::thread(&SampleWorker::workerLoop, this);
	}

	void stopWorker() {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			quit = true;
		}
		jobCv.notify_all();
		if (worker.joinable())
			worker.join();
	}

	// Any thread but the audio thread.
	void requestLoad(const std::string &path, float rate) {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			jobPath = path;
			jobRate = rate;
			jobRequested = true;
		}
		loading = true;
		jobCv.notify_all();
	}

	// UI thread: load a file.
	void loadFile(const std::string &path) {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			lastPath = path;
			jobPath = path;
			jobRate = engineRate();
			jobRequested = true;
		}
		loading = true;
		jobCv.notify_all();
	}

	std::string getPath() {
		std::lock_guard<std::mutex> lock(jobMutex);
		return lastPath;
	}

	void workerLoop() {
		std::unique_lock<std::mutex> lock(jobMutex);
		while (!quit) {
			// The audio thread cannot notify without locking: poll for its requests.
			jobCv.wait_for(lock, std::chrono::milliseconds(50));
			delete self().retired.exchange(nullptr, std::memory_order_acq_rel);
			float rr = reloadRate.exchange(0.f);
			if (rr > 0.f && !jobRequested && !lastPath.empty()) {
				jobPath = lastPath;
				jobRate = rr;
				jobRequested = true;
				if (MARK_RELOAD)
					loading = true;   // the audio thread stops asking while this reload runs
			}
			if (!jobRequested || quit)
				continue;
			std::string path = jobPath;
			float rate = jobRate;
			jobRequested = false;
			lock.unlock();
			self().decode(path, rate);
			loading = false;
			lock.lock();
		}
	}

	// Worker thread: waits until the audio thread has taken the previous sample, then hands it this one.
	template <class S>
	void publish(std::atomic<S*> &pending, S *s) {
		while (pending.load() && !quit)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		delete pending.exchange(s, std::memory_order_acq_rel);
	}
};

// The sample screen of eDsaroS, OUAIve and cANARd: drag up zooms in, drag down
// out (by 1.1, by 2 with shift), around the point clicked (refX, set by the
// screen's onButton). width and height are the screen's size, zoomWidth the
// width the whole sample is drawn on and zoomLeftAnchor where it starts (0 or less).
struct SampleZoomScreen : OpaqueWidget {
	float width;
	float height;
	float zoomWidth;
	float zoomLeftAnchor = 0.0f;
	int refIdx = 0;
	float refX = 0.0f;

	SampleZoomScreen(float w, float h) : width(w), height(h), zoomWidth(w) {}

	void onDragStart(const event::DragStart &e) override {
		APP->window->cursorLock();
		OpaqueWidget::onDragStart(e);
	}

	void onDragMove(const event::DragMove &e) override {
		float zoom = 1.0f;
		if (e.mouseDelta.y > 0.0f) {
			zoom = 1.0f/(((APP->window->getMods() & RACK_MOD_MASK) == (GLFW_MOD_SHIFT)) ? 2.0f : 1.1f);
		}
		else if (e.mouseDelta.y < 0.0f) {
			zoom = ((APP->window->getMods() & RACK_MOD_MASK) == (GLFW_MOD_SHIFT)) ? 2.0f : 1.1f;
		}
		zoomWidth = clamp(zoomWidth*zoom,width,zoomWidth*((APP->window->getMods() & RACK_MOD_MASK) == (GLFW_MOD_SHIFT) ? 2.0f : 1.1f));
		zoomLeftAnchor = clamp(refX - (refX - zoomLeftAnchor)*zoom + e.mouseDelta.x, width - zoomWidth,0.0f);
		OpaqueWidget::onDragMove(e);
	}

	void onDragEnd(const event::DragEnd &e) override {
		APP->window->cursorUnlock();
		OpaqueWidget::onDragEnd(e);
	}
};

// "Load sample" in the context menu, and a file dropped on the panel: M gives
// getPath(), the file loaded now (the dialog opens in its folder), and loadFile(path).
template <class M>
struct SampleFileWidget : BidooWidget {
	struct LoadItem : MenuItem {
		M *module;
		void onAction(const event::Action &e) override {
			// the last folder a sample came from, kept between openings and sessions (plugin.hpp)
			std::string dir = sampleDialogDir(module->getPath());
			char *path = osdialog_file(OSDIALOG_OPEN, dir.c_str(), NULL, NULL);
			if (path) {
				rememberSampleFolder(path);
				module->loadFile(path);
				free(path);
			}
		}
	};

	void appendContextMenu(ui::Menu *menu) override {
		BidooWidget::appendContextMenu(menu);
		M *module = dynamic_cast<M*>(this->module);
		if (!module)
			return;
		menu->addChild(new MenuSeparator());
		menu->addChild(construct<LoadItem>(&MenuItem::text, "Load sample", &LoadItem::module, module));
	}

	void onPathDrop(const PathDropEvent& e) override {
		Widget::onPathDrop(e);
		M *module = dynamic_cast<M*>(this->module);
		if (module && !e.paths.empty()) {
			rememberSampleFolder(e.paths[0]);
			module->loadFile(e.paths[0]);
		}
	}
};
