#pragma once

// A pattern change sent on a clock edge is taken on that clock edge (F-105).
//
// In Rack every cable carries its voltage to the next sample. A pattern controller (HUITRE, SAISON) that changes its
// pattern CV on a clock (its MEASURE input) therefore reaches a sequencer clocked by the same clock one sample after
// that clock: the sequencer took the step, or ended its pattern, on the old pattern and played one step (or, where
// the change waits for the pattern's end, one whole pattern) of it. A sequencer whose pattern input is patched hears
// its clock, reset and run inputs, and the gates it passes through with the clock's timing, kPatternLead samples late
// instead, so a change reaching it up to kPatternLead samples after the clock is in place when the step is taken
// (HUITRE fed straight by the clock: 1 sample; each module more on the way, a divider before MEASURE, a mult: one
// more). Unpatched, the inputs pass at once, as before.
//
// kPatternLead is in samples, not time: the cables' delay is one sample at any rate (4 samples: 0.09 ms at 44.1 kHz).
static constexpr int kPatternLead = 4;

// One input heard kPatternLead samples late while `late` is set. Turning `late` on (a pattern cable plugged in) starts
// from the input as it is now, so an edge already taken in the last samples is not heard a second time; turning it
// off jumps to the input as it is, so no edge is lost. Not late it only passes the input on: without a pattern cable,
// or on an unpatched jack (0 V needs no delay), it costs a test and a branch.
struct PatternLateInput {
	float past[kPatternLead] = {};
	int pos = 0;
	bool wasLate = false;

	float process(const float v, const bool late) {
		if (!late) {
			wasLate = false;
			return v;
		}
		if (!wasLate) {
			wasLate = true;
			for (float &p : past)
				p = v;
		}
		const float old = past[pos];
		past[pos] = v;
		pos = pos + 1 == kPatternLead ? 0 : pos + 1;
		return old;
	}

	// a jack: late only while it is patched
	template <typename INPUT>
	float process(INPUT &in, const bool late) {
		return process(in.getVoltage(), late && in.isConnected());
	}
};

// cOPIA's play position, kPatternLead samples late while its SCENE input is patched (F-107). The engine works in blocks
// and takes the scene CV at a block's end: a bar line on a block's last samples, the CV reaching it a sample after the
// clock, was missed and the scene came a whole bar (or beat) late. The grid late by up to kPatternLead samples puts the
// line inside the block that also sees the CV. Not patched it only passes the position on.
struct PatternLatePosition {
	double past[kPatternLead] = {};
	int pos = 0;
	bool wasLate = false;

	double process(const double v, const bool late) {
		if (!late) {
			wasLate = false;
			return v;
		}
		if (!wasLate) {
			wasLate = true;
			for (double &p : past)
				p = v;
		}
		const double old = past[pos];
		past[pos] = v;
		pos = pos + 1 == kPatternLead ? 0 : pos + 1;
		return old;
	}
};
