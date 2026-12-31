RACK_DIR ?= G:/Rack-SDK

DISTRIBUTABLES += $(wildcard LICENSE*) res presets
# third-party licence texts, at the paths the README gives: their terms ask for them beside the binary
DISTRIBUTABLES += src/dep/bidoo-dsp/third_party/pffft/LICENSE.txt $(wildcard src/dep/signalsmith/*/LICENSE.txt) \
	src/dep/minimp3/LICENSE src/dep/faad2/COPYING src/dep/opus/COPYING src/dep/resampler/license.txt

FLAGS += -Idep/include -I./src/dep/bidoo-dsp -I./src/dep/dr_wav -I./src/dep/filters -I./src/dep/minimp3 -I./src/dep/lodepng -I./src/dep/bidoo-dsp/third_party/pffft -I./src/dep/signalsmith -I./src/dep/resampler -I./src/dep

SOURCES = $(wildcard src/*.cpp src/dep/filters/*.cpp src/dep/lodepng/*.cpp src/dep/resampler/*.cpp src/dep/*.cpp src/dep/faad2/libfaad/*.c) src/dep/stb_vorbis/stb_vorbis_impl.c
SOURCES := $(filter-out src/dep/resampler/main.cpp src/dep/resampler/StopWatch.cpp src/dep/lodepng/pngdetail.cpp src/dep/lodepng/lodepng_util.cpp, $(SOURCES))

# pffft: one copy, bidoo-dsp's, also used by rack.hpp's dsp/fft.hpp (its header comes before the SDK's). STATIC_DEFINE:
# no dllimport on Windows; ENABLE_NEON: its NEON path on arm64 is opt-in (scalar without it)
FLAGS += -DPFFFT_STATIC_DEFINE -DPFFFT_ENABLE_NEON
SOURCES += $(wildcard src/dep/bidoo-dsp/third_party/pffft/*.c)

# bidoo-dsp's compiled sources (tools/sync-vcv.py copies them): before plugin.mk, which lists the objects
SOURCES += $(wildcard src/dep/bidoo-dsp/src/*.cpp)
# bidoo-dsp's BackgroundWorker (cOPIA's Vocoder designer) wakes on a condition variable everywhere: the C++17 modules
# have no std::counting_semaphore, and the C++20 sources below would otherwise see another class
FLAGS += -DBIDOO_DSP_NO_SEMAPHORE

# antN's stream readers (HLS, MPEG-TS, MP4, Ogg, FLAC, WAV): plain C++, no Rack
SOURCES += $(wildcard src/antn/*.cpp)
# libopus (antN's Opus decoder), float build, no SIMD, no deep-learning parts
SOURCES += $(filter-out %_demo.c %opus_compare.c, $(wildcard src/dep/opus/celt/*.c src/dep/opus/silk/*.c src/dep/opus/silk/float/*.c src/dep/opus/src/*.c))

include $(RACK_DIR)/plugin.mk

# FAAD2 (antN's AAC decoder): its own config header and include paths, IEEE-exact maths,
# upstream code left as is (its warnings muted, its cfft* renamed: fftpack, which comes with some pffft
# builds, has the same names)
build/src/dep/faad2/%: CFLAGS += -DHAVE_CONFIG_H -Isrc/dep/faad2/include -Isrc/dep/faad2/libfaad -fno-unsafe-math-optimizations -w \
	-Dcfftf=faad_cfftf -Dcfftb=faad_cfftb -Dcffti=faad_cffti -Dcfftu=faad_cfftu \
	'-D__declspec(x)='
# (neaacdec.h marks its API dllexport on Windows: with one explicit export the linker stops
# exporting everything else, init() included, and Rack cannot load the plugin)
# hidden: Rack's libRack exports its own, older pffft_* names; on Linux they would take the place of some of ours and not
# of others, with different setup structs
build/src/dep/bidoo-dsp/third_party/%: CFLAGS += -fvisibility=hidden
# stb_vorbis (antN's Ogg Vorbis decoder)
build/src/dep/stb_vorbis/%: CFLAGS += -fno-unsafe-math-optimizations -w
# libopus: its build defines in place of config.h, IEEE-exact maths, upstream code left as is,
# its API hidden like the rest of the plugin
build/src/dep/opus/%: CFLAGS += -DOPUS_BUILD -DVAR_ARRAYS -DHAVE_LRINTF -DHAVE_LRINT '-DOPUS_EXPORT=' \
	-Isrc/dep/opus/include -Isrc/dep/opus/celt -Isrc/dep/opus/silk -Isrc/dep/opus/silk/float -Isrc/dep/opus/src \
	-fno-unsafe-math-optimizations -w -fvisibility=hidden

# The plugin needs C++17 (if constexpr in the sequencers, among others)
CXXFLAGS := $(filter-out -std=c++11,$(CXXFLAGS)) -std=c++17

# FiLTRe: Potion's Filter.h, kept unchanged, needs C++20; only this file sees it
build/src/FiltreEngine.cpp.o: CXXFLAGS += -std=c++20 -Isrc/dep/bidoo-dsp

# mIXeTTe: bidoo-dsp's VoiceFilters.h needs C++20; only the engine's file sees it
build/src/MixetteEngine.cpp.o: CXXFLAGS += -std=c++20 -Isrc/dep/bidoo-dsp

# rICOcHEt: bidoo-dsp headers (delay/WowFlutter.h) include from the library root
build/src/RICOCHET.cpp.o: CXXFLAGS += -Isrc/dep/bidoo-dsp
build/src/PARTICULES.cpp.o: CXXFLAGS += -Isrc/dep/bidoo-dsp

# bidoo-dsp's compiled sources: Fft.cpp and Prism.cpp (REI's shimmer), BackgroundWorker.cpp (cOPIA's Vocoder)
build/src/dep/bidoo-dsp/src/%: CXXFLAGS += -std=c++20 -Isrc/dep/bidoo-dsp
