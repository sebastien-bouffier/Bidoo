// curl pulls in windows.h: include it before any "using namespace std" (C++17 std::byte clash)
#include "curl/curl.h"
#include "plugin.hpp"
#include "dsp/digital.hpp"
#include "dsp/resampler.hpp"
#include "BidooComponents.hpp"
#include "dep/bidoo-dsp/bidoo/dsp/delay/FractionalReads.h"
#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#define MINIMP3_IMPLEMENTATION
#include "dep/minimp3/minimp3.h"
// FAAD2 decodes the AAC streams. Code from FAAD2 is copyright (c) Nero AG, www.nero.com
#include "dep/faad2/include/neaacdec.h"
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#include "dep/stb_vorbis/stb_vorbis.c"

#include "dep/dr_flac/dr_flac.h"
#include "dep/opus/include/opus_multistream.h"
#include "antn/Sniff.hpp"
#include "antn/Ogg.hpp"
#include "antn/MpegTs.hpp"
#include "antn/IsoBmff.hpp"
#include "antn/Hls.hpp"

using namespace std;

// Decoded audio waiting to be played: 3 MB, about 5 s at 48 kHz.
const size_t AUDIOSIZE = 1 << 18;

// ---- AntnRing begin (tools: a standalone check extracts this part)
// Decoded frames, tagged with the stream generation that made them. Single producer (the worker pushes),
// single consumer (the audio thread reads and drops: a station change bumps the generation and the audio
// thread drops the older frames when it sees them; the worker never resets the ring). The counters only grow.
struct AntnFrame {
  float l, r;
  uint32_t gen;
};

template <size_t N>
struct AntnRing {
  static_assert((N & (N - 1)) == 0, "a power of two");
  std::unique_ptr<AntnFrame[]> buf{new AntnFrame[N]};
  std::atomic<size_t> w{0}, r{0};

  // any thread: the frames held (r first, so w is never older than it)
  size_t size() const {
    const size_t rr = r.load(std::memory_order_acquire);
    return w.load(std::memory_order_acquire) - rr;
  }
  bool empty() const {
    return size() == 0;
  }
  // producer
  size_t space() const {
    return N - (w.load(std::memory_order_relaxed) - r.load(std::memory_order_acquire));
  }
  void push(const float *l, const float *rt, int n, uint32_t gen) {
    const size_t at = w.load(std::memory_order_relaxed);
    for (int i = 0; i < n; i++)
      buf[(at + i) & (N - 1)] = {l[i], rt[i], gen};
    w.store(at + n, std::memory_order_release);
  }
  // consumer
  const AntnFrame &front() const {
    return buf[r.load(std::memory_order_relaxed) & (N - 1)];
  }
  void pop() {
    r.store(r.load(std::memory_order_relaxed) + 1, std::memory_order_release);
  }
  void dropAll() {
    r.store(w.load(std::memory_order_acquire), std::memory_order_release);
  }
  // drops up to `most` frames of another generation from the front; true when the front is a frame of `gen`:
  // then every frame behind it is too (the worker's generations only grow, and `gen` is the newest). Empty
  // gives false: what the worker pushes next may still be of the old stream.
  bool dropStale(uint32_t gen, int most) {
    size_t rr = r.load(std::memory_order_relaxed);
    const size_t ww = w.load(std::memory_order_acquire);
    while (rr != ww && buf[rr & (N - 1)].gen != gen && most-- > 0)
      rr++;
    r.store(rr, std::memory_order_release);
    return rr != ww && buf[rr & (N - 1)].gen == gen;
  }
};

// The audio thread's read of the ring at a ratio a hair off 1, so the fill stays near its target whatever the
// drift between the station's clock and the audio interface's: a slow PI loop on the fill (critically damped,
// about 1000 s; within +-0.5 %), the frames read through bidoo-dsp's 16-tap windowed sinc (flat to about 18 kHz
// at 44.1 kHz, the same at every fraction) 9 frames behind the newest. At a ratio of exactly 1 it gives the
// frames as they are. Above twice the target (a burst, a file: the worker is held back) the loop lets go and
// its integral relaxes to 0, so a file plays at its speed.
struct AntnReader {
  static constexpr int H = 64;
  float hl[H] = {}, hr[H] = {};
  int hpos = 0;
  double phase = 0.0;
  double integ = 0.0;
  double ratio = 1.0;

  struct Tap {
    const float *h;
    int pos;
    float at(int age) const {
      return h[(pos - 1 - age) & (H - 1)];
    }
    int maxDelay() const {
      return H;
    }
  };

  void reset() {
    std::fill(hl, hl + H, 0.f);
    std::fill(hr, hr + H, 0.f);
    hpos = 0;
    phase = 0.0;
    integ = 0.0;
    ratio = 1.0;
  }
  // once a sample, while it plays: the fill and its target in frames
  void track(size_t fill, size_t target, double sampleRate) {
    const double t = (double)std::max<size_t>(target, 1);
    const double f = (double)fill;
    const double dt = 1.0 / std::max(sampleRate, 1.0);
    if (f > 2.0 * t) {
      integ -= integ * dt / 20.0;   // let go, the integral back to 0 in about 20 s
    }
    else {
      const double e = (f - t) / t;   // -1..1
      integ = std::clamp(integ + 1e-6 * e * dt, -0.005, 0.005);
      ratio = 1.0 + std::clamp(0.002 * e + integ, -0.005, 0.005);
      return;
    }
    ratio = 1.0 + std::clamp(integ, -0.005, 0.005);
  }
  // the next output frame; false (nothing taken) when the ring has too few frames of `gen`
  template <typename Ring>
  bool next(Ring &ring, float &l, float &r) {
    double p = phase + ratio;
    const int need = (int)p;
    if (need > 0) {
      if (ring.size() < (size_t)need)
        return false;
      for (int k = 0; k < need; k++) {
        const AntnFrame &fr = ring.front();
        hl[hpos & (H - 1)] = fr.l;
        hr[hpos & (H - 1)] = fr.r;
        hpos++;
        ring.pop();
      }
      p -= need;
    }
    phase = p;
    const float d = 8.f + (float)(1.0 - p);
    l = bidoo::dsp::readSinc(Tap{hl, hpos}, d);
    r = bidoo::dsp::readSinc(Tap{hr, hpos}, d);
    return true;
  }
};
// ---- AntnRing end
// Compressed bytes needed before decoding, so minimp3 and FAAD2 always see whole frames.
const size_t DECODE_MIN_BYTES = 16384;
// Bytes looked at to tell the format (and a playlist or web page from audio).
const size_t DETECT_BYTES = 4096;
// Give up on a stream that delivers this much without one decoded frame.
const size_t NOT_SUPPORTED_BYTES = 512 * 1024;
// The same where the first sample may come later: MPEG-TS, HLS, FLAC (pictures in its header).
const size_t DEMUX_NOT_SUPPORTED_BYTES = 4 * 1024 * 1024;
// An MP4 file may keep its index (moov) after the samples.
const size_t MP4_NOT_SUPPORTED_BYTES = 40 * 1024 * 1024;
// ID3v2 tags skipped before the first audio: past this (no cover weighs it), a stream of tags alone is refused.
const size_t ID3_MAX_BYTES = 32 * 1024 * 1024;
// An Ogg packet larger than this is not audio we can use.
const size_t OGG_MAX_BUFFER = 1024 * 1024;
// Bytes kept ahead of the FLAC decoder, so it never reads half a frame.
const size_t FLAC_MIN_MARGIN = 64 * 1024;
// Size the panel's top bar is scaled to.
const size_t PENDING_DISPLAY_BYTES = 256 * 1024;
// A live HLS playlist lists many segments.
const size_t PLAYLIST_MAX_BYTES = 1024 * 1024;
const int PLAYLIST_MAX_DEPTH = 3;
// HLS: the largest segment fetched, the segments a live stream starts behind its end,
// the failures in a row that end it.
const size_t HLS_SEGMENT_MAX_BYTES = 32 * 1024 * 1024;
const int HLS_LIVE_SEGMENTS = 3;
const int HLS_MAX_FAILURES = 5;
const auto STALL_TIMEOUT = std::chrono::seconds(15);
const double HLS_STALL_MAX = 90.0; // seconds without a new segment, whatever the target duration says

using antn::lowercase;
using antn::trim;
using antn::urlExtension;
using antn::isAdtsSync;
using antn::adtsFrameLength;

static bool isPlaylistUrl(const std::string &url) {
  std::string ext = urlExtension(url);
  return ext == ".pls" || ext == ".m3u" || ext == ".m3u8";
}

static bool isHlsText(const std::string &body) {
  return body.find("#EXT-X-") != std::string::npos;
}

// First http(s) URL in a .pls or .m3u body.
static std::string parsePlaylist(const std::string &body) {
  istringstream iss(body);
  for (std::string line; std::getline(iss, line); ) {
    if (!line.empty() && line[0] == '#') continue;
    std::size_t found = line.find("http");
    if (found == std::string::npos) continue;
    std::string url = line.substr(found);
    url.erase(std::remove_if(url.begin(), url.end(), [](unsigned char x){ return std::isspace(x); }), url.end());
    return url;
  }
  return "";
}

static std::string formatRate(int hz) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%g kHz", hz / 1000.0);
  return buf;
}

enum StreamKind { KIND_UNDECIDED, KIND_AUDIO, KIND_PLAYLIST, KIND_UNSUPPORTED };
// The codec bytes in StreamCtx::pending.
enum StreamFormat { FMT_MP3, FMT_AAC, FMT_OGG, FMT_FLAC, FMT_WAV };
// A container read first: its demuxer puts the codec bytes in pending.
enum StreamDemux { DEMUX_NONE, DEMUX_MP4, DEMUX_TS };
enum OggCodec { OGG_NONE, OGG_VORBIS, OGG_OPUS, OGG_FLAC };

struct ANTN;

// Everything the worker needs for one transfer (one HLS session). Lives on the worker's stack.
struct StreamCtx {
  ANTN *module;
  uint32_t gen;
  std::chrono::steady_clock::time_point lastData;
  bool aborted = false;
  // HTTP headers (of the last response when redirected)
  std::string contentType;
  std::string icyName;
  StreamKind kind = KIND_UNDECIDED;
  StreamFormat format = FMT_MP3;
  std::string why; // why it is not played
  // playlist body
  std::string text;
  // compressed stream
  std::vector<uint8_t> pending;
  size_t pos = 0;
  size_t received = 0;
  // ID3v2 tags, dropped as they arrive whatever their size (F-1954)
  antn::Id3Drop id3;
  bool decodedAny = false;
  // since the decoders last started again (an HLS discontinuity): the limit on undecodable bytes
  size_t receivedAtRestart = 0;
  bool decodedSinceRestart = false;
  // HLS: the segments come one after another into the same context.
  bool hls = false;
  // "HLS " or "MP4 " before the codec on the status line
  std::string labelPrefix;
  // MP4 or MPEG-TS
  StreamDemux demux = DEMUX_NONE;
  antn::Mp4Demuxer mp4;
  antn::TsDemuxer ts;
  std::vector<uint8_t> es;
  // MP3
  mp3dec_t mp3d;
  // AAC (ADTS)
  NeAACDecHandle aac = NULL;
  bool aacInit = false;
  int aacErrors = 0;
  // Ogg: the packets of one logical stream, and its codec
  antn::OggPackets oggPackets;
  std::vector<antn::OggPackets::Packet> packets;
  OggCodec oggCodec = OGG_NONE;
  uint32_t oggSerial = 0;
  // Vorbis: whole pages are fed to stb_vorbis from oggBuf.
  stb_vorbis *vorbis = NULL;
  std::vector<uint8_t> oggBuf;
  size_t oggPos = 0;
  // Opus
  OpusMSDecoder *opus = NULL;
  antn::OpusHead opusHead;
  int opusSkip = 0;
  float opusGain = 1.f;
  bool opusTags = false;
  // decoded channels (Opus, FLAC) and their gains to stereo
  std::vector<float> pcm;
  float gainL[8] = {}, gainR[8] = {};
  // FLAC, native or from Ogg: dr_flac reads flacBuf through callbacks.
  drflac *flac = NULL;
  std::vector<uint8_t> flacBuf;
  size_t flacPos = 0;      // dr_flac's read position in flacBuf
  uint64_t flacErased = 0; // bytes dropped from the front of flacBuf
  size_t flacMargin = FLAC_MIN_MARGIN;
  std::vector<uint8_t> flacHead; // the header, to open the decoder again
  int flacFails = 0;
  // WAV
  antn::WavFormat wav;
  bool wavReady = false;
  uint64_t wavLeft = 0;
  std::vector<float> left, right;
  // Stats for the status line
  std::string label;
  int rate = 0;
  double codedBytes = 0.0;
  double seconds = 0.0;
  double statusAt = -1.0;
  dsp::SampleRateConverter<2> conv;
  std::vector<dsp::Frame<2>> in;
  std::vector<dsp::Frame<2>> out;

  ~StreamCtx() {
    if (aac)
      NeAACDecClose(aac);
    if (vorbis)
      stb_vorbis_close(vorbis);
    if (opus)
      opus_multistream_decoder_destroy(opus);
    if (flac)
      drflac_close(flac);
  }
};

// A station from res/stations.json, loaded once at plugin init.
struct AntnStation {
  std::string name, country, continent, category, format, url;
};
static std::vector<AntnStation> antnStations;
static const char *const ANTN_CONTINENTS[] = {"Europe", "North America", "Latin America", "Africa", "Asia", "Oceania"};
static const char *const ANTN_CATEGORIES[] = {"News & talk", "Music"};

void antnLoadStations() {
  antnStations.clear();
  std::string path = asset::plugin(pluginInstance, "res/stations.json");
  std::vector<uint8_t> data;
  try {
    data = rack::system::readFile(path);
  }
  catch (Exception &e) {
    WARN("antN: cannot read %s: %s", path.c_str(), e.what());
    return;
  }
  json_error_t error;
  json_t *rootJ = json_loadb((const char*) data.data(), data.size(), 0, &error);
  if (!rootJ) {
    WARN("antN: %s line %d: %s", path.c_str(), error.line, error.text);
    return;
  }
  auto str = [](json_t *o, const char *key) {
    const char *s = json_string_value(json_object_get(o, key));
    return std::string(s ? s : "");
  };
  size_t i;
  json_t *stationJ;
  json_array_foreach(json_object_get(rootJ, "stations"), i, stationJ) {
    AntnStation s;
    s.name = str(stationJ, "name");
    s.country = str(stationJ, "country");
    s.continent = str(stationJ, "continent");
    s.category = str(stationJ, "category");
    s.format = str(stationJ, "format");
    s.url = str(stationJ, "url");
    if (!s.name.empty() && !s.url.empty())
      antnStations.push_back(s);
  }
  json_decref(rootJ);
}

struct ANTN : BidooModule {
	enum ParamIds {
		URL_PARAM,
		TRIG_PARAM,
    GAIN_PARAM,
		NUM_PARAMS
	};
	enum InputIds {
		NUM_INPUTS
	};
	enum OutputIds {
		OUTL_OUTPUT,
		OUTR_OUTPUT,
		NUM_OUTPUTS
	};
	enum LightIds {
    ON_LIGHT,
		NUM_LIGHTS = ON_LIGHT+3
	};

  // Shared between the UI and the worker, never touched by the audio thread.
  std::mutex urlMutex;
  std::string url;
  std::string stationName;
  std::atomic<bool> dirty{false};
  std::mutex statusMutex;
  std::string statusText;
  std::string icyName;
  std::atomic<bool> failed{false};

  // Audio thread -> worker
  std::atomic<bool> playing{false};
  std::atomic<uint32_t> startCount{0};
  std::atomic<float> sampleRate{44100.f};
  std::atomic<bool> quit{false};
  // UI -> audio thread: (re)start with the current URL (station menu).
  std::atomic<bool> startRequest{false};
  // Worker -> audio thread: the stream of that generation has ended or failed.
  std::atomic<uint32_t> doneGen{0};
  std::atomic<uint32_t> errorGen{0};
  // Worker -> panel
  std::atomic<size_t> pendingBytes{0};

  // Single producer (worker), single consumer (audio thread): only the audio thread reads or drops.
  AntnRing<AUDIOSIZE> audio;
  AntnReader reader;   // audio thread only

  // Audio thread only
	dsp::SchmittTrigger trigTrigger;
  uint32_t gen = 0;
  bool buffered = false;
  float blinkPhase = 0.f;
  // LISTEN's light, for the UI: on while it plays, blinking while it waits for the network (connecting, filling the
  // buffer, or the buffer running low), off when stopped or after a failure (the screen says which)
  std::atomic<bool> listenLit{false};
  // Declicking: a 5 ms fade in when the audio starts or comes back, a 5 ms fade
  // out on stop (on the frames still buffered), at the end of the stream and on
  // an underrun (on the last frame held); the gain knob glides over 5 ms.
  float env = 0.f;
  float lastL = 0.f, lastR = 0.f;
  float smoothGain = -1.f;
  float smoothRate = 0.f;
  float smoothCoef = 1.f;

  std::thread worker;

	ANTN() {
    config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		configParam(GAIN_PARAM, 0.0f, 3.f, 1.f, "Gain");
    configButton(TRIG_PARAM, "Play/stop");
    configOutput(OUTL_OUTPUT, "Left");
    configOutput(OUTR_OUTPUT, "Right");
    worker = std::thread(&ANTN::workerLoop, this);
	}

  ~ANTN() {
    quit = true;
    if (worker.joinable())
      worker.join();
  }

  bool shouldAbort(uint32_t g) const {
    return quit || !playing || startCount != g;
  }

  size_t prebufferFrames() const {
    return std::min((size_t)sampleRate.load(), AUDIOSIZE / 2);
  }

  void setUrl(const std::string &u) {
    std::lock_guard<std::mutex> lock(urlMutex);
    url = u;
  }

  std::string getUrl() {
    std::lock_guard<std::mutex> lock(urlMutex);
    return url;
  }

  void setStationName(const std::string &name) {
    std::lock_guard<std::mutex> lock(urlMutex);
    stationName = name;
  }

  std::string getStationName() {
    std::lock_guard<std::mutex> lock(urlMutex);
    return stationName;
  }

  // Station menu: set the URL and play it at once.
  void chooseStation(const AntnStation &s) {
    {
      std::lock_guard<std::mutex> lock(urlMutex);
      url = s.url;
      stationName = s.name;
    }
    dirty = true;
    startRequest = true;
  }

  void setStatus(const std::string &s) {
    std::lock_guard<std::mutex> lock(statusMutex);
    statusText = s;
  }

  void setIcyName(const std::string &s) {
    std::lock_guard<std::mutex> lock(statusMutex);
    icyName = s;
  }

  // The display's two lines: station (chosen, else announced by the server) and status.
  void getDisplayLines(std::string &name, std::string &status) {
    std::string u;
    {
      std::lock_guard<std::mutex> lock(urlMutex);
      name = stationName;
      u = url;
    }
    std::lock_guard<std::mutex> lock(statusMutex);
    if (name.empty())
      name = icyName;
    if (u.empty())
      status = "right-click: Stations";
    else if (playing || failed)
      status = statusText;
    else
      status = "stopped";
  }

  json_t *dataToJson() override {
    json_t *rootJ = BidooModule::dataToJson();
    json_object_set_new(rootJ, "url", json_string(getUrl().c_str()));
    json_object_set_new(rootJ, "station", json_string(getStationName().c_str()));
    return rootJ;
  }

  void dataFromJson(json_t *rootJ) override {
    BidooModule::dataFromJson(rootJ);
    json_t *urlJ = json_object_get(rootJ, "url");
  	if (const char *url = json_string_value(urlJ))
  		setUrl(url);
    json_t *stationJ = json_object_get(rootJ, "station");
    setStationName(json_string_value(stationJ) ? json_string_value(stationJ) : "");
    dirty = true;
  }

	void process(const ProcessArgs &args) override;

  void onSampleRateChange(const SampleRateChangeEvent &e) override {
    // What is buffered was resampled for the old rate. The engine does not run process() meanwhile: this
    // stands in for the consumer.
    audio.dropAll();
    reader.reset();
    buffered = false;
  }

  void onReset(const ResetEvent &e) override {
    // the params back to their defaults first, then the stream
    BidooModule::onReset(e);
    playing = false;
		setUrl("");
    setStationName("");
		dirty = true;
	}

  void workerLoop();
  bool runStream(std::string u, uint32_t g);
  bool runHls(std::string u, std::string text, uint32_t g);
  std::string fetch(uint32_t g, const std::string &u, int64_t start, int64_t length, size_t max, std::string &body, std::string *effectiveUrl);
  CURL *createCurl(StreamCtx &ctx, const std::string &u);
  void detect(StreamCtx &ctx, bool flush);
  void unsupported(StreamCtx &ctx, const std::string &why);
  void feedDemux(StreamCtx &ctx, const uint8_t *d, size_t n);
  void restartDecoders(StreamCtx &ctx);
  void decode(StreamCtx &ctx, bool flush);
  void decodeMp3(StreamCtx &ctx, bool flush);
  void decodeAac(StreamCtx &ctx, bool flush);
  void decodeOgg(StreamCtx &ctx, bool flush);
  void startOgg(StreamCtx &ctx, const std::vector<uint8_t> &packet, uint32_t serial);
  void decodeVorbisPage(StreamCtx &ctx, const uint8_t *page, size_t len);
  void decodeOpus(StreamCtx &ctx, const uint8_t *d, size_t n);
  void decodeFlac(StreamCtx &ctx, bool flush);
  void decodeWav(StreamCtx &ctx, bool flush);
  void emit(StreamCtx &ctx, int frames, int rate, const char *label, size_t codedBytes);
  void pushFrames(StreamCtx &ctx, const dsp::Frame<2> *frames, int n);
};

static int xferInfoCallback(void *userp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  StreamCtx *ctx = (StreamCtx*) userp;
  if (ctx->module->shouldAbort(ctx->gen) || std::chrono::steady_clock::now() - ctx->lastData > STALL_TIMEOUT) {
    ctx->aborted = true;
    return 1;
  }
  return 0;
}

static size_t headerCallback(char *buffer, size_t size, size_t nitems, void *userp) {
  StreamCtx *ctx = (StreamCtx*) userp;
  size_t n = size * nitems;
  std::string line = trim(std::string(buffer, n));
  std::string low = lowercase(line);
  if (low.compare(0, 5, "http/") == 0 || low.compare(0, 4, "icy ") == 0) {
    // a new response (redirect): forget the previous one's headers
    ctx->contentType.clear();
    ctx->icyName.clear();
  }
  else if (low.compare(0, 13, "content-type:") == 0) {
    ctx->contentType = trim(low.substr(13, low.find(';') == std::string::npos ? std::string::npos : low.find(';') - 13));
  }
  else if (low.compare(0, 9, "icy-name:") == 0) {
    ctx->icyName = trim(line.substr(9));
  }
  return n;
}

// Bytes for the decoders: what of an ID3v2 tag is still arriving is dropped, never kept (F-1954).
static void keep(StreamCtx &ctx, const uint8_t *d, size_t n) {
  size_t k = ctx.id3.arriving(n);
  ctx.pending.insert(ctx.pending.end(), d + k, d + n);
}

// The ID3v2 tags at the read position (between two songs), or an ID3v1 one: dropped, the rest as it arrives. minimp3
// and the ADTS resync would hunt through them for a sync, and a cover art may hold false ones; mp3Span stops minimp3
// at the frames before one, so the tag stays at the read position. True if bytes were dropped.
static bool dropId3(StreamCtx &ctx) {
  size_t k = ctx.id3.atFront(ctx.pending.data() + ctx.pos, ctx.pending.size() - ctx.pos);
  if (k == 0)
    k = ctx.id3.v1AtFront(ctx.pending.data() + ctx.pos, ctx.pending.size() - ctx.pos);
  ctx.pos += k;
  return k > 0;
}

static size_t writeStreamCallback(void *contents, size_t size, size_t nmemb, void *userp) {
  StreamCtx *ctx = (StreamCtx*) userp;
  size_t realsize = size * nmemb;
  const uint8_t *bytes = (const uint8_t*) contents;
  ctx->lastData = std::chrono::steady_clock::now();
  ctx->received += realsize;
  if (ctx->kind == KIND_PLAYLIST) {
    if (ctx->text.size() + realsize > PLAYLIST_MAX_BYTES)
      return 0;
    ctx->text.append((const char*) bytes, realsize);
    return realsize;
  }
  if (ctx->demux != DEMUX_NONE)
    ctx->module->feedDemux(*ctx, bytes, realsize);
  else
    keep(*ctx, bytes, realsize);
  ctx->module->decode(*ctx, false);
  if (ctx->kind == KIND_PLAYLIST) {
    ctx->text.assign((const char*) ctx->pending.data() + ctx->pos, ctx->pending.size() - ctx->pos);
    ctx->pending.clear();
    ctx->pos = 0;
  }
  // Returning less than realsize makes curl stop the transfer.
  if (ctx->aborted || ctx->kind == KIND_UNSUPPORTED)
    return 0;
  return realsize;
}

// The options every transfer shares: a station's stream, an HLS playlist or segment.
static CURL *newCurl(const std::string &u) {
  CURL *curl = curl_easy_init();
  if (!curl)
    return NULL;
  std::string caPath = asset::system("cacert.pem");
  curl_easy_setopt(curl, CURLOPT_URL, u.c_str());
  curl_easy_setopt(curl, CURLOPT_CAINFO, caPath.c_str());
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "VCV Rack Bidoo antN");
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  // SHOUTcast v1 servers answer "ICY 200 OK", which curl only passes on as HTTP/0.9:
  // their headers then arrive with the body and detect() reads them.
  curl_easy_setopt(curl, CURLOPT_HTTP09_ALLOWED, 1L);
  return curl;
}

CURL *ANTN::createCurl(StreamCtx &ctx, const std::string &u) {
  CURL *curl = newCurl(u);
  if (!curl)
    return NULL;
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferInfoCallback);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headerCallback);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeStreamCallback);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
  ctx.lastData = std::chrono::steady_clock::now();
  return curl;
}

void ANTN::pushFrames(StreamCtx &ctx, const dsp::Frame<2> *frames, int n) {
  // Back-pressure: wait for the audio thread to make room. Not reading from
  // the socket meanwhile lets TCP slow the server down.
  while (audio.space() < (size_t)n) {
    if (shouldAbort(ctx.gen)) {
      ctx.aborted = true;
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  float l[64], r[64];
  for (int i = 0; i < n;) {
    const int k = std::min(n - i, 64);
    for (int j = 0; j < k; j++) {
      l[j] = frames[i + j].samples[0];
      r[j] = frames[i + j].samples[1];
    }
    audio.push(l, r, k, ctx.gen);
    i += k;
  }
  // Waiting for room is not a stalled connection.
  ctx.lastData = std::chrono::steady_clock::now();
}

void ANTN::unsupported(StreamCtx &ctx, const std::string &why) {
  ctx.kind = KIND_UNSUPPORTED;
  ctx.why = why;
  setStatus(why);
}

// Picks the decoder from the first bytes, then the Content-Type.
void ANTN::detect(StreamCtx &ctx, bool flush) {
  const uint8_t *d = ctx.pending.data() + ctx.pos;
  size_t n = ctx.pending.size() - ctx.pos;

  // SHOUTcast v1 headers in the body: read them, then drop them.
  if (n >= 4 && memcmp(d, "ICY ", 4) == 0) {
    std::string text((const char*) d, std::min(n, DETECT_BYTES));
    size_t end = text.find("\r\n\r\n");
    if (end == std::string::npos) {
      if (n < DETECT_BYTES && !flush)
        return; // wait for the end of the headers
      unsupported(ctx, "not a supported format");
      return;
    }
    istringstream iss(text.substr(0, end));
    for (std::string line; std::getline(iss, line); )
      headerCallback(&line[0], 1, line.size(), &ctx);
    ctx.pos += end + 4;
    d = ctx.pending.data() + ctx.pos;
    n = ctx.pending.size() - ctx.pos;
    if (n < DETECT_BYTES && !flush)
      return; // decide on the audio itself
  }
  const std::string &ct = ctx.contentType;

  std::string head = lowercase(trim(std::string((const char*) d, std::min(n, (size_t)256))));
  if (head.compare(0, 3, "\xef\xbb\xbf") == 0)
    head = head.substr(3);
  if (ct == "audio/x-mpegurl" || ct == "audio/mpegurl" || ct == "application/x-mpegurl" || ct == "application/vnd.apple.mpegurl"
      || ct == "audio/x-scpls" || ct == "audio/scpls" || ct == "application/pls+xml"
      || head.compare(0, 7, "#extm3u") == 0 || head.compare(0, 10, "[playlist]") == 0
      || head.compare(0, 7, "http://") == 0 || head.compare(0, 8, "https://") == 0) {
    ctx.kind = KIND_PLAYLIST;
    return;
  }
  if (ct == "text/html" || head.compare(0, 9, "<!doctype") == 0 || head.compare(0, 5, "<html") == 0) {
    unsupported(ctx, "not a supported format (web page)");
    return;
  }

  // ID3v2 tags in front, whatever their size (a cover art can weigh megabytes): dropped as they arrive, then wait
  // for some audio after them.
  size_t off = ctx.id3.atFront(d, n);
  ctx.pos += off;
  d += off;
  n -= off;
  if (n < DETECT_BYTES && !flush)
    return;
  antn::Container c = antn::sniffAudio(d, n, flush);
  if (c == antn::Container::NeedMore)
    return;
  if (c == antn::Container::Unknown)
    c = antn::containerFromType(ct);

  ctx.kind = KIND_AUDIO;
  switch (c) {
    case antn::Container::Ogg: ctx.format = FMT_OGG; break;
    case antn::Container::Flac: ctx.format = FMT_FLAC; break;
    case antn::Container::Wav: ctx.format = FMT_WAV; break;
    case antn::Container::Adts: ctx.format = FMT_AAC; break;
    case antn::Container::Mp4:
    case antn::Container::Ts: {
      ctx.demux = c == antn::Container::Mp4 ? DEMUX_MP4 : DEMUX_TS;
      if (c == antn::Container::Mp4 && !ctx.hls)
        ctx.labelPrefix = "MP4 ";
      // From now on the container's bytes go through its demuxer.
      std::vector<uint8_t> raw(ctx.pending.begin() + ctx.pos, ctx.pending.end());
      ctx.pending.clear();
      ctx.pos = 0;
      feedDemux(ctx, raw.data(), raw.size());
      break;
    }
    default: ctx.format = FMT_MP3; // audio/mpeg, or unknown: minimp3 finds its own sync
  }
}

// Container bytes in, codec bytes (ADTS AAC or MP3 frames) appended to ctx.pending.
void ANTN::feedDemux(StreamCtx &ctx, const uint8_t *d, size_t n) {
  ctx.es.clear();
  bool ok = ctx.demux == DEMUX_MP4 ? ctx.mp4.push(d, n, ctx.es) : ctx.ts.push(d, n, ctx.es);
  if (!ok) {
    unsupported(ctx, ctx.demux == DEMUX_MP4 ? ctx.mp4.error() : ctx.ts.error());
    return;
  }
  keep(ctx, ctx.es.data(), ctx.es.size());
  bool mpeg = ctx.demux == DEMUX_MP4 ? ctx.mp4.codec() == antn::Mp4Demuxer::Codec::Mpeg
    : ctx.ts.codec() == antn::TsDemuxer::Codec::Mpeg;
  ctx.format = mpeg ? FMT_MP3 : FMT_AAC;
}

// An HLS discontinuity or a lost segment: what follows may change codec, rate or container.
void ANTN::restartDecoders(StreamCtx &ctx) {
  if (ctx.kind == KIND_AUDIO)
    decode(ctx, true);
  ctx.pending.clear();
  ctx.pos = 0;
  ctx.receivedAtRestart = ctx.received;
  ctx.decodedSinceRestart = false;
  ctx.id3.reset();
  ctx.kind = KIND_UNDECIDED;
  ctx.demux = DEMUX_NONE;
  ctx.mp4.reset();
  ctx.ts.reset();
  if (ctx.aac)
    NeAACDecClose(ctx.aac);
  ctx.aac = NULL;
  ctx.aacInit = false;
  ctx.aacErrors = 0;
  mp3dec_init(&ctx.mp3d);
}

void ANTN::decode(StreamCtx &ctx, bool flush) {
  if (ctx.kind == KIND_UNDECIDED && (ctx.pending.size() - ctx.pos >= DETECT_BYTES || flush)) {
    detect(ctx, flush);
    // the name the server announces (shown when no station was chosen from the menu)
    if (ctx.kind == KIND_AUDIO && !ctx.icyName.empty())
      setIcyName(ctx.icyName);
  }

  if (ctx.kind == KIND_AUDIO) {
    switch (ctx.format) {
      case FMT_MP3: decodeMp3(ctx, flush); break;
      case FMT_AAC: decodeAac(ctx, flush); break;
      case FMT_OGG: decodeOgg(ctx, flush); break;
      case FMT_FLAC:
        // dr_flac reads from its own buffer
        ctx.flacBuf.insert(ctx.flacBuf.end(), ctx.pending.begin() + ctx.pos, ctx.pending.end());
        ctx.pos = ctx.pending.size();
        decodeFlac(ctx, flush);
        break;
      case FMT_WAV: decodeWav(ctx, flush); break;
    }
  }

  // Drop consumed bytes now and then rather than on every frame.
  if (ctx.pos > 65536 || (ctx.pos > 0 && ctx.pos == ctx.pending.size())) {
    ctx.pending.erase(ctx.pending.begin(), ctx.pending.begin() + ctx.pos);
    ctx.pos = 0;
  }
  size_t limit = ctx.demux == DEMUX_MP4 ? MP4_NOT_SUPPORTED_BYTES
    : (ctx.demux == DEMUX_TS || ctx.hls || ctx.format == FMT_FLAC || ctx.format == FMT_OGG) ? DEMUX_NOT_SUPPORTED_BYTES : NOT_SUPPORTED_BYTES;
  // ID3v2 tags are not audio that does not decode (F-1954), up to ID3_MAX_BYTES of them
  size_t counted = ctx.received - ctx.receivedAtRestart;
  if (ctx.id3.dropped <= ID3_MAX_BYTES)
    counted -= std::min(counted, ctx.id3.dropped);
  if (!ctx.decodedSinceRestart && ctx.kind != KIND_PLAYLIST && ctx.kind != KIND_UNSUPPORTED && counted > limit)
    unsupported(ctx, "not a supported format");
  pendingBytes = ctx.pending.size() - ctx.pos + ctx.flacBuf.size() - ctx.flacPos;
}

void ANTN::decodeMp3(StreamCtx &ctx, bool flush) {
  mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
  mp3dec_frame_info_t info;

  while (!ctx.aborted && ctx.pending.size() - ctx.pos >= (flush ? 1 : DECODE_MIN_BYTES)) {
    if (dropId3(ctx))
      continue;
    size_t span = antn::mp3Span(ctx.pending.data() + ctx.pos, ctx.pending.size() - ctx.pos);
    int samples = mp3dec_decode_frame(&ctx.mp3d, ctx.pending.data() + ctx.pos, (int) span, pcm, &info);
    if (info.frame_bytes == 0)
      break; // needs more data
    ctx.pos += info.frame_bytes;
    if (samples <= 0)
      continue; // skipped ID3 tag or garbage

    ctx.in.resize(samples);
    for (int i = 0; i < samples; i++) {
      ctx.in[i].samples[0] = pcm[i * info.channels] * (1.f / 32768.f);
      ctx.in[i].samples[1] = pcm[i * info.channels + info.channels - 1] * (1.f / 32768.f);
    }
    emit(ctx, samples, info.hz, "MP3", info.frame_bytes);
  }
}

void ANTN::decodeAac(StreamCtx &ctx, bool flush) {
  if (!ctx.aac) {
    ctx.aac = NeAACDecOpen();
    if (!ctx.aac) {
      unsupported(ctx, "AAC decoder unavailable");
      return;
    }
    NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(ctx.aac);
    cfg->outputFormat = FAAD_FMT_FLOAT;
    cfg->downMatrix = 1; // 5.1 to stereo
    cfg->defObjectType = LC;
    NeAACDecSetConfiguration(ctx.aac, cfg);
  }

  while (!ctx.aborted) {
    size_t avail = ctx.pending.size() - ctx.pos;
    if (avail < (flush ? 7 : DECODE_MIN_BYTES))
      break;
    if (dropId3(ctx))
      continue;
    uint8_t *p = ctx.pending.data() + ctx.pos;
    if (!isAdtsSync(p)) {
      size_t i = 1;
      while (i + 1 < avail && !isAdtsSync(p + i))
        i++;
      ctx.pos += i;
      continue;
    }
    size_t frameLen = adtsFrameLength(p);
    if (frameLen < 7) {
      ctx.pos++;
      continue;
    }
    if (frameLen > avail)
      break; // the last, incomplete frame of a finite file

    if (!ctx.aacInit) {
      unsigned long rate = 0;
      unsigned char channels = 0;
      long skip = NeAACDecInit(ctx.aac, p, (unsigned long) avail, &rate, &channels);
      if (skip < 0) {
        ctx.pos++;
        continue;
      }
      ctx.pos += skip;
      ctx.aacInit = true;
      continue;
    }

    NeAACDecFrameInfo fi;
    float *pcm = (float*) NeAACDecDecode(ctx.aac, &fi, p, (unsigned long) avail);
    if (fi.error || !pcm) {
      // Corrupt frame: skip it. Many in a row: start the decoder again.
      ctx.pos += frameLen;
      if (++ctx.aacErrors > 32) {
        NeAACDecClose(ctx.aac);
        ctx.aac = NULL;
        ctx.aacInit = false;
        ctx.aacErrors = 0;
        return;
      }
      continue;
    }
    ctx.aacErrors = 0;
    size_t consumed = fi.bytesconsumed ? fi.bytesconsumed : frameLen;
    ctx.pos += consumed;
    if (fi.samples == 0 || fi.channels == 0 || fi.samplerate == 0)
      continue;

    int ch = fi.channels;
    int frames = (int)(fi.samples / ch);
    ctx.in.resize(frames);
    for (int i = 0; i < frames; i++) {
      ctx.in[i].samples[0] = pcm[i * ch];
      ctx.in[i].samples[1] = pcm[i * ch + (ch > 1 ? 1 : 0)];
    }
    bool he = fi.sbr == SBR_UPSAMPLED || fi.sbr == SBR_DOWNSAMPLED || fi.ps;
    emit(ctx, frames, (int) fi.samplerate, he ? "AAC+" : "AAC", consumed);
  }
}

// Ogg pages in, packets of one logical stream out: Vorbis gets whole pages, Opus and FLAC their packets.
void ANTN::decodeOgg(StreamCtx &ctx, bool flush) {
  antn::OggPage page;
  while (!ctx.aborted && ctx.kind == KIND_AUDIO) {
    size_t avail = ctx.pending.size() - ctx.pos;
    const uint8_t *p = ctx.pending.data() + ctx.pos;
    size_t len = 0;
    antn::ParseResult r = antn::readOggPage(p, avail, page, len);
    if (r == antn::ParseResult::NeedMore)
      break;
    if (r == antn::ParseResult::Bad) {
      // lost sync: look for the next page
      size_t i = 1;
      while (i + 4 <= avail && memcmp(p + i, "OggS", 4) != 0)
        i++;
      ctx.pos += std::min(i, avail);
      continue;
    }
    ctx.pos += len;

    ctx.packets.clear();
    ctx.oggPackets.add(page, ctx.packets);
    for (antn::OggPackets::Packet &pk : ctx.packets) {
      if (pk.first) {
        startOgg(ctx, pk.data, page.serial);
        if (ctx.kind != KIND_AUDIO)
          return;
      }
      else if (ctx.oggCodec == OGG_OPUS)
        decodeOpus(ctx, pk.data.data(), pk.data.size());
      else if (ctx.oggCodec == OGG_FLAC && pk.data.size() >= 2 && pk.data[0] == 0xFF && (pk.data[1] & 0xFE) == 0xF8)
        ctx.flacBuf.insert(ctx.flacBuf.end(), pk.data.begin(), pk.data.end());
      if (ctx.aborted || ctx.kind != KIND_AUDIO)
        return;
    }
    // stb_vorbis reads whole pages of its own stream
    if (ctx.oggCodec == OGG_VORBIS && page.serial == ctx.oggSerial)
      decodeVorbisPage(ctx, p, len);
    else if (ctx.oggCodec == OGG_FLAC)
      decodeFlac(ctx, false);
  }
  if (flush && ctx.oggCodec == OGG_FLAC && ctx.kind == KIND_AUDIO)
    decodeFlac(ctx, true);
}

// The first packet of a logical stream: the start, or a new chained stream (server restart, new song). Start over.
void ANTN::startOgg(StreamCtx &ctx, const std::vector<uint8_t> &packet, uint32_t serial) {
  if (ctx.vorbis)
    stb_vorbis_close(ctx.vorbis);
  ctx.vorbis = NULL;
  if (ctx.opus)
    opus_multistream_decoder_destroy(ctx.opus);
  ctx.opus = NULL;
  if (ctx.flac)
    drflac_close(ctx.flac);
  ctx.flac = NULL;
  ctx.oggBuf.clear();
  ctx.oggPos = 0;
  ctx.flacBuf.clear();
  ctx.flacPos = 0;
  ctx.flacErased = 0;
  ctx.flacFails = 0;
  ctx.oggCodec = OGG_NONE;
  ctx.oggSerial = serial;

  const uint8_t *d = packet.data();
  size_t n = packet.size();
  if (n >= 7 && d[0] == 1 && memcmp(d + 1, "vorbis", 6) == 0) {
    ctx.oggCodec = OGG_VORBIS;
    return;
  }
  if (n >= 8 && memcmp(d, "OpusHead", 8) == 0) {
    antn::OpusHead &h = ctx.opusHead;
    if (!antn::parseOpusHead(d, n, h)) {
      unsupported(ctx, "broken Ogg Opus header");
      return;
    }
    if (h.channels > 8) {
      unsupported(ctx, "Opus with more than 8 channels: not supported");
      return;
    }
    int err = 0;
    ctx.opus = opus_multistream_decoder_create(48000, h.channels, h.streams, h.coupled, h.mapping, &err);
    if (!ctx.opus || err != OPUS_OK) {
      if (ctx.opus)
        opus_multistream_decoder_destroy(ctx.opus);
      ctx.opus = NULL;
      unsupported(ctx, "broken Ogg Opus header");
      return;
    }
    ctx.opusSkip = h.preSkip;
    // the header's output gain (Q7.8 dB), kept within -24..+12 dB
    ctx.opusGain = std::pow(10.f, std::clamp((int) h.gainQ8, -24 * 256, 12 * 256) / (20.f * 256.f));
    ctx.opusTags = false;
    antn::downmixGains(h.channels, true, ctx.gainL, ctx.gainR);
    ctx.oggCodec = OGG_OPUS;
    return;
  }
  if (antn::flacFromOggHead(d, n, ctx.flacBuf)) {
    ctx.oggCodec = OGG_FLAC;
    return;
  }
  unsupported(ctx, "Ogg, but not Vorbis, Opus or FLAC: not supported");
}

void ANTN::decodeVorbisPage(StreamCtx &ctx, const uint8_t *page, size_t len) {
  ctx.oggBuf.insert(ctx.oggBuf.end(), page, page + len);

  if (!ctx.vorbis) {
    int used = 0, error = 0;
    ctx.vorbis = stb_vorbis_open_pushdata(ctx.oggBuf.data(), (int) ctx.oggBuf.size(), &used, &error, NULL);
    if (!ctx.vorbis) {
      if (error != VORBIS_need_more_data || ctx.oggBuf.size() > OGG_MAX_BUFFER) {
        // broken headers: wait for the next stream
        ctx.oggBuf.clear();
        ctx.oggCodec = OGG_NONE;
      }
      return;
    }
    ctx.oggPos = used;
  }

  int rate = stb_vorbis_get_info(ctx.vorbis).sample_rate;
  while (!ctx.aborted) {
    int channels = 0, samples = 0;
    float **outputs = NULL;
    int used = stb_vorbis_decode_frame_pushdata(ctx.vorbis, ctx.oggBuf.data() + ctx.oggPos, (int)(ctx.oggBuf.size() - ctx.oggPos), &channels, &outputs, &samples);
    if (used == 0)
      break; // needs the next page
    ctx.oggPos += used;
    if (samples <= 0 || channels <= 0 || rate <= 0)
      continue;
    ctx.in.resize(samples);
    for (int i = 0; i < samples; i++) {
      ctx.in[i].samples[0] = outputs[0][i];
      ctx.in[i].samples[1] = outputs[channels > 1 ? 1 : 0][i];
    }
    emit(ctx, samples, rate, "Vorbis", used);
  }
  if (ctx.oggPos > 65536) {
    ctx.oggBuf.erase(ctx.oggBuf.begin(), ctx.oggBuf.begin() + ctx.oggPos);
    ctx.oggPos = 0;
  }
  if (ctx.oggBuf.size() - ctx.oggPos > OGG_MAX_BUFFER) {
    // no packet ends: resynchronise on the next pages
    stb_vorbis_flush_pushdata(ctx.vorbis);
    ctx.oggBuf.clear();
    ctx.oggPos = 0;
  }
}

// One Opus packet (RFC 7845): always 48 kHz.
void ANTN::decodeOpus(StreamCtx &ctx, const uint8_t *d, size_t n) {
  if (!ctx.opusTags) {
    ctx.opusTags = true;
    if (n >= 8 && memcmp(d, "OpusTags", 8) == 0)
      return;
  }
  if (n == 0 || n > 0x7FFFFFFF)
    return;
  const int ch = ctx.opusHead.channels;
  ctx.pcm.resize(5760 * ch);
  int frames = opus_multistream_decode_float(ctx.opus, d, (opus_int32) n, ctx.pcm.data(), 5760, 0);
  if (frames <= 0)
    return; // a broken packet: skip it
  int skip = std::min(ctx.opusSkip, frames);
  ctx.opusSkip -= skip;
  int out = frames - skip;
  if (out <= 0)
    return;
  ctx.in.resize(out);
  const float *s = ctx.pcm.data() + skip * ch;
  for (int i = 0; i < out; i++, s += ch) {
    float l = 0.f, r = 0.f;
    for (int c = 0; c < ch; c++) {
      l += s[c] * ctx.gainL[c];
      r += s[c] * ctx.gainR[c];
    }
    ctx.in[i].samples[0] = l * ctx.opusGain;
    ctx.in[i].samples[1] = r * ctx.opusGain;
  }
  emit(ctx, out, 48000, "Opus", n);
}

// dr_flac pulls from flacBuf; flacErased bytes before it are gone.
static size_t flacRead(void *user, void *out, size_t bytes) {
  StreamCtx &ctx = *(StreamCtx*) user;
  size_t k = std::min(bytes, ctx.flacBuf.size() - ctx.flacPos);
  memcpy(out, ctx.flacBuf.data() + ctx.flacPos, k);
  ctx.flacPos += k;
  return k;
}

static drflac_bool32 flacSeek(void *user, int offset, drflac_seek_origin origin) {
  StreamCtx &ctx = *(StreamCtx*) user;
  int64_t to;
  if (origin == DRFLAC_SEEK_SET)
    to = (int64_t) offset - (int64_t) ctx.flacErased;
  else if (origin == DRFLAC_SEEK_CUR)
    to = (int64_t) ctx.flacPos + offset;
  else
    return DRFLAC_FALSE; // a live stream has no end
  if (to < 0 || to > (int64_t) ctx.flacBuf.size())
    return DRFLAC_FALSE;
  ctx.flacPos = (size_t) to;
  return DRFLAC_TRUE;
}

static drflac_bool32 flacTell(void *user, drflac_int64 *cursor) {
  StreamCtx &ctx = *(StreamCtx*) user;
  *cursor = (drflac_int64)(ctx.flacErased + ctx.flacPos);
  return DRFLAC_TRUE;
}

// FLAC frames from flacBuf, native or from Ogg. dr_flac takes a short read for the end of the stream, so it only
// decodes with a margin of whole frames ahead of it.
void ANTN::decodeFlac(StreamCtx &ctx, bool flush) {
  if (!ctx.flac) {
    size_t audioOffset = 0, maxFrame = 0;
    std::string why;
    antn::ParseResult r = antn::parseFlacMetadata(ctx.flacBuf.data(), ctx.flacBuf.size(), audioOffset, maxFrame, why);
    if (r == antn::ParseResult::Bad) {
      unsupported(ctx, why);
      return;
    }
    if (r == antn::ParseResult::NeedMore) {
      if (flush)
        unsupported(ctx, "broken FLAC header");
      return;
    }
    ctx.flacMargin = std::max(FLAC_MIN_MARGIN, 2 * maxFrame + 8192);
    if (ctx.flacBuf.size() - audioOffset < ctx.flacMargin && !flush)
      return;
    ctx.flacHead.assign(ctx.flacBuf.begin(), ctx.flacBuf.begin() + audioOffset);
    ctx.flacPos = 0;
    ctx.flacErased = 0;
    ctx.flac = drflac_open(flacRead, flacSeek, flacTell, &ctx, NULL);
    if (!ctx.flac) {
      unsupported(ctx, "broken FLAC header");
      return;
    }
    if (ctx.flac->channels > 8) {
      unsupported(ctx, "FLAC with more than 8 channels: not supported");
      return;
    }
    if (ctx.flac->channels < 1 || ctx.flac->sampleRate == 0) {
      unsupported(ctx, "broken FLAC header");
      return;
    }
    antn::downmixGains(ctx.flac->channels, false, ctx.gainL, ctx.gainR);
  }

  while (!ctx.aborted && ctx.kind == KIND_AUDIO && (flush || ctx.flacBuf.size() - ctx.flacPos >= ctx.flacMargin)) {
    const int ch = ctx.flac->channels;
    const int rate = (int) ctx.flac->sampleRate;
    const size_t want = std::min<size_t>(4096, std::max<size_t>(16, ctx.flac->maxBlockSizeInPCMFrames));
    ctx.pcm.resize(want * ch);
    size_t before = ctx.flacPos;
    size_t got = (size_t) drflac_read_pcm_frames_f32(ctx.flac, want, ctx.pcm.data());
    if (got == 0) {
      if (flush)
        break;
      // The decoder has stopped (the header's length is reached, or it lost its way): open it again on what follows.
      if (++ctx.flacFails > 16) {
        unsupported(ctx, "broken FLAC stream");
        return;
      }
      drflac_close(ctx.flac);
      ctx.flac = NULL;
      std::vector<uint8_t> rest(ctx.flacHead);
      rest.insert(rest.end(), ctx.flacBuf.begin() + ctx.flacPos, ctx.flacBuf.end());
      ctx.flacBuf.swap(rest);
      ctx.flacPos = 0;
      ctx.flacErased = 0;
      ctx.flac = drflac_open(flacRead, flacSeek, flacTell, &ctx, NULL);
      if (!ctx.flac) {
        unsupported(ctx, "broken FLAC stream");
        return;
      }
      continue;
    }
    ctx.flacFails = 0;
    ctx.in.resize(got);
    const float *s = ctx.pcm.data();
    for (size_t i = 0; i < got; i++, s += ch) {
      float l = 0.f, r = 0.f;
      for (int c = 0; c < ch; c++) {
        l += s[c] * ctx.gainL[c];
        r += s[c] * ctx.gainR[c];
      }
      ctx.in[i].samples[0] = l;
      ctx.in[i].samples[1] = r;
    }
    emit(ctx, (int) got, rate, "FLAC", ctx.flacPos > before ? ctx.flacPos - before : 0);
  }
  if (ctx.flacPos > OGG_MAX_BUFFER) {
    ctx.flacBuf.erase(ctx.flacBuf.begin(), ctx.flacBuf.begin() + ctx.flacPos);
    ctx.flacErased += ctx.flacPos;
    ctx.flacPos = 0;
  }
}

// PCM in a RIFF/RF64 WAVE: a live one has no length.
void ANTN::decodeWav(StreamCtx &ctx, bool flush) {
  if (!ctx.wavReady) {
    size_t off = 0;
    std::string why;
    antn::ParseResult r = antn::parseWavHeader(ctx.pending.data() + ctx.pos, ctx.pending.size() - ctx.pos, ctx.wav, off, why);
    if (r == antn::ParseResult::NeedMore) {
      if (flush)
        unsupported(ctx, "broken WAV header");
      return;
    }
    if (r == antn::ParseResult::Bad) {
      unsupported(ctx, why);
      return;
    }
    ctx.pos += off;
    ctx.wavReady = true;
    ctx.wavLeft = ctx.wav.dataBytes;
  }
  const size_t block = ctx.wav.blockAlign;
  while (!ctx.aborted) {
    size_t frames = std::min<size_t>((ctx.pending.size() - ctx.pos) / block, 4096);
    if (ctx.wav.dataBytes > 0)
      frames = (size_t) std::min<uint64_t>(frames, ctx.wavLeft / block);
    if (frames == 0)
      break;
    ctx.left.resize(frames);
    ctx.right.resize(frames);
    antn::wavToFloat(ctx.wav, ctx.pending.data() + ctx.pos, frames, ctx.left.data(), ctx.right.data());
    ctx.pos += frames * block;
    if (ctx.wav.dataBytes > 0)
      ctx.wavLeft -= frames * block;
    ctx.in.resize(frames);
    for (size_t i = 0; i < frames; i++) {
      ctx.in[i].samples[0] = ctx.left[i];
      ctx.in[i].samples[1] = ctx.right[i];
    }
    emit(ctx, (int) frames, ctx.wav.rate, "WAV", frames * block);
  }
  if (ctx.wav.dataBytes > 0 && ctx.wavLeft < block)
    ctx.pos = ctx.pending.size(); // chunks after the samples
}

// Resamples the frames in ctx.in to the engine rate and queues them.
void ANTN::emit(StreamCtx &ctx, int frames, int rate, const char *label, size_t codedBytes) {
  ctx.decodedAny = true;
  ctx.decodedSinceRestart = true;
  ctx.codedBytes += codedBytes;
  ctx.seconds += (double) frames / rate;
  if (ctx.label != label || ctx.rate != rate || ctx.seconds - ctx.statusAt >= 2.0) {
    if (ctx.label.empty())
      INFO("antN: playing %s%s %d Hz", ctx.labelPrefix.c_str(), label, rate);
    ctx.label = label;
    ctx.rate = rate;
    ctx.statusAt = ctx.seconds;
    std::string s = ctx.labelPrefix + label;
    if (ctx.seconds >= 1.0) {
      char buf[32];
      snprintf(buf, sizeof(buf), " %d kbps", (int) std::round(ctx.codedBytes * 8.0 / 1000.0 / ctx.seconds));
      s += buf;
    }
    setStatus(s + " " + formatRate(rate));
  }

  int outRate = (int)sampleRate.load();
  ctx.conv.setRates(rate, outRate);
  int inPos = 0;
  while (inPos < frames && !ctx.aborted) {
    int inFrames = frames - inPos;
    int outFrames = (int)((int64_t) inFrames * outRate / rate) + 64;
    ctx.out.resize(outFrames);
    ctx.conv.process(ctx.in.data() + inPos, &inFrames, ctx.out.data(), &outFrames);
    if (inFrames == 0 && outFrames == 0)
      break;
    inPos += inFrames;
    pushFrames(ctx, ctx.out.data(), outFrames);
  }
}

// One whole HTTP body (an HLS playlist, init section or segment), at most `max` bytes.
struct FetchCtx {
  ANTN *module;
  uint32_t gen;
  std::chrono::steady_clock::time_point lastData;
  size_t max = 0;
  bool tooBig = false;
  std::string body;
};

static int fetchProgress(void *userp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  FetchCtx *f = (FetchCtx*) userp;
  return f->module->shouldAbort(f->gen) || std::chrono::steady_clock::now() - f->lastData > STALL_TIMEOUT ? 1 : 0;
}

static size_t fetchWrite(void *contents, size_t size, size_t nmemb, void *userp) {
  FetchCtx *f = (FetchCtx*) userp;
  size_t n = size * nmemb;
  f->lastData = std::chrono::steady_clock::now();
  if (n > f->max - f->body.size()) {
    f->tooBig = true;
    return 0;
  }
  f->body.append((const char*) contents, n);
  return n;
}

// "" when body holds the resource (bytes start..start+length-1 when start >= 0), else why not.
std::string ANTN::fetch(uint32_t g, const std::string &u, int64_t start, int64_t length, size_t max, std::string &body, std::string *effectiveUrl) {
  FetchCtx f;
  f.module = this;
  f.gen = g;
  f.max = max;
  f.lastData = std::chrono::steady_clock::now();
  CURL *curl = newCurl(u);
  if (!curl)
    return "network unavailable";
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, fetchProgress);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &f);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fetchWrite);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &f);
  std::string range;
  if (start >= 0) {
    range = std::to_string(start) + "-" + (length > 0 ? std::to_string(start + length - 1) : std::string());
    curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
  }
  CURLcode res = curl_easy_perform(curl);
  long code = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
  if (effectiveUrl) {
    char *eff = NULL;
    *effectiveUrl = curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff) == CURLE_OK && eff ? std::string(eff) : u;
  }
  curl_easy_cleanup(curl);
  if (res != CURLE_OK) {
    if (f.tooBig)
      return "too large";
    if (code >= 400)
      return "HTTP error " + std::to_string(code);
    return curl_easy_strerror(res);
  }
  if (start >= 0 && code == 200) {
    // the server sent the whole resource: keep the range
    if ((uint64_t) start >= f.body.size())
      return "byte range past the end";
    f.body = f.body.substr((size_t) start, length > 0 ? (size_t) length : std::string::npos);
  }
  body.swap(f.body);
  return "";
}

// Returns false if nothing could be played (bad URL, unsupported format, network error).
bool ANTN::runStream(std::string u, uint32_t g) {
  setIcyName("");
  setStatus("connecting...");
  for (int depth = 0; ; depth++) {
    StreamCtx ctx;
    ctx.module = this;
    ctx.gen = g;
    if (isPlaylistUrl(u))
      ctx.kind = KIND_PLAYLIST;
    mp3dec_init(&ctx.mp3d);
    ctx.conv.setQuality(10);
    CURL *curl = createCurl(ctx, u);
    if (!curl)
      return false;
    INFO("antN: opening %s", u.c_str());
    CURLcode res = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    // relative URLs in an HLS playlist are relative to where the redirects led
    char *eff = NULL;
    std::string effectiveUrl = curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &eff) == CURLE_OK && eff ? std::string(eff) : u;
    curl_easy_cleanup(curl);
    if (shouldAbort(g))
      return ctx.decodedAny;

    if (ctx.kind == KIND_UNDECIDED && res == CURLE_OK)
      decode(ctx, true); // a short body: decide on what came

    if (ctx.kind == KIND_PLAYLIST) {
      if (ctx.text.empty()) {
        setStatus(res == CURLE_OK ? "empty playlist" : (httpCode >= 400 ? "HTTP error " + std::to_string(httpCode) : std::string(curl_easy_strerror(res))));
        WARN("antN: cannot fetch playlist %s: %s", u.c_str(), curl_easy_strerror(res));
        return false;
      }
      if (isHlsText(ctx.text))
        return runHls(effectiveUrl, ctx.text, g);
      std::string next = parsePlaylist(ctx.text);
      if (next.empty()) {
        setStatus("no stream in the playlist");
        WARN("antN: no stream URL in playlist %s", u.c_str());
        return false;
      }
      if (depth + 1 >= PLAYLIST_MAX_DEPTH) {
        setStatus("too many nested playlists");
        return false;
      }
      setStatus("reading playlist...");
      u = next;
      continue;
    }

    if (ctx.kind == KIND_UNSUPPORTED)
      WARN("antN: %s: not played: %s (%s)", u.c_str(), ctx.why.c_str(), ctx.contentType.c_str());
    else if (res != CURLE_OK) {
      if (!ctx.decodedAny)
        setStatus(httpCode >= 400 ? "HTTP error " + std::to_string(httpCode) : std::string(curl_easy_strerror(res)));
      else
        setStatus("connection lost");
      WARN("antN: stream %s failed: %s", u.c_str(), curl_easy_strerror(res));
    }
    else {
      decode(ctx, true); // a finite file has ended: decode what is left
      if (!ctx.decodedAny && ctx.kind != KIND_UNSUPPORTED)
        unsupported(ctx, "not a supported format");
      if (ctx.kind == KIND_UNSUPPORTED)
        WARN("antN: %s: not played: %s (%s)", u.c_str(), ctx.why.c_str(), ctx.contentType.c_str());
    }
    pendingBytes = 0;
    return ctx.decodedAny;
  }
}

// Sleeps up to `seconds`, false if the stream was stopped meanwhile.
static bool waitFor(ANTN *m, uint32_t g, double seconds) {
  for (int i = 0; i < (int)(seconds * 10.0); i++) {
    if (m->shouldAbort(g))
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return !m->shouldAbort(g);
}

// HLS (RFC 8216): a master playlist leads to an audio media playlist, whose segments are fetched one after another
// into the same decoders. A live playlist is reloaded for the segments that follow.
bool ANTN::runHls(std::string u, std::string text, uint32_t g) {
  antn::HlsPlaylist pl;
  std::string why;
  for (int depth = 0; ; depth++) {
    pl = antn::HlsPlaylist();
    if (!antn::parseHls(text, u, pl, why)) {
      setStatus(why);
      WARN("antN: HLS playlist %s: %s", u.c_str(), why.c_str());
      return false;
    }
    if (!pl.master)
      break;
    std::string next = antn::pickAudio(pl);
    if (next.empty()) {
      setStatus("no audio in the HLS playlist");
      WARN("antN: no audio in the HLS playlist %s", u.c_str());
      return false;
    }
    if (depth + 1 >= PLAYLIST_MAX_DEPTH) {
      setStatus("too many nested playlists");
      return false;
    }
    std::string err = fetch(g, next, -1, -1, PLAYLIST_MAX_BYTES, text, &u);
    if (shouldAbort(g))
      return false;
    if (!err.empty()) {
      setStatus(err);
      WARN("antN: cannot fetch HLS playlist %s: %s", next.c_str(), err.c_str());
      return false;
    }
  }

  StreamCtx ctx;
  ctx.module = this;
  ctx.gen = g;
  ctx.hls = true;
  ctx.labelPrefix = "HLS ";
  mp3dec_init(&ctx.mp3d);
  ctx.conv.setQuality(10);
  INFO("antN: HLS media playlist %s", u.c_str());

  antn::HlsFollow follow; // where to go on, refresh after refresh (F-1953)
  bool started = false; // a segment has been fed since the start
  std::string mapKey, init;
  int failures = 0;
  auto lastSegment = std::chrono::steady_clock::now();
  auto fail = [&](const std::string &err) {
    // the decoders start again on the next segment: there is a gap
    restartDecoders(ctx);
    if (++failures < HLS_MAX_FAILURES)
      return false;
    setStatus(ctx.decodedAny ? "connection lost" : err);
    return true;
  };

  while (!shouldAbort(g)) {
    bool restart = false;
    size_t next = follow.place(pl, HLS_LIVE_SEGMENTS, restart);
    if (restart) {
      // segments lost (fallen behind the window), or a new stream (its numbering started over): the decoders start
      // again, with a fade
      WARN("antN: HLS playlist %s: segments lost or a new stream, going on at segment %lld", u.c_str(),
           next < pl.segments.size() ? (long long) pl.segments[next].sequence : -1LL);
      restartDecoders(ctx);
    }

    bool played = false;
    while (next < pl.segments.size() && !shouldAbort(g)) {
      const antn::HlsSegment &s = pl.segments[next];
      follow.take(pl, next);
      next++;
      if (s.key.method != antn::HlsKey::NONE) {
        setStatus("HLS with encrypted segments: not supported");
        WARN("antN: %s: encrypted HLS segments, not supported", u.c_str());
        pendingBytes = 0;
        return ctx.decodedAny;
      }
      // A discontinuity or a new init section may change codec, rate or container.
      std::string key = s.mapUri.empty() ? std::string() : s.mapUri + "#" + std::to_string(s.mapStart) + "+" + std::to_string(s.mapLength);
      if (started && (s.discontinuity || key != mapKey))
        restartDecoders(ctx);
      if (key != mapKey) {
        init.clear();
        mapKey.clear();
        if (!key.empty()) {
          std::string err = fetch(g, s.mapUri, s.mapStart, s.mapLength, HLS_SEGMENT_MAX_BYTES, init, NULL);
          if (shouldAbort(g))
            break;
          if (!err.empty()) {
            WARN("antN: HLS init section %s: %s", s.mapUri.c_str(), err.c_str());
            if (fail(err)) {
              pendingBytes = 0;
              return ctx.decodedAny;
            }
            continue;
          }
        }
        mapKey = key;
      }

      std::string body;
      std::string err = fetch(g, s.uri, s.start, s.length, HLS_SEGMENT_MAX_BYTES, body, NULL);
      if (shouldAbort(g))
        break;
      if (err.empty() && body.empty())
        err = "empty segment"; // a failure too, or an endless run of requests
      if (!err.empty()) {
        WARN("antN: HLS segment %s: %s", s.uri.c_str(), err.c_str());
        if (fail(err)) {
          pendingBytes = 0;
          return ctx.decodedAny;
        }
        continue;
      }
      failures = 0;
      started = true;
      played = true;
      lastSegment = std::chrono::steady_clock::now();

      const uint8_t *d = (const uint8_t*) body.data();
      size_t n = body.size();
      ctx.received += n;
      ctx.id3.still = 0; // a tag never runs from one segment into the next
      if (ctx.kind == KIND_UNDECIDED) {
        // the init section first, then the segments until the format is known
        if (ctx.pending.empty())
          ctx.pending.insert(ctx.pending.end(), init.begin(), init.end());
        ctx.pending.insert(ctx.pending.end(), d, d + n);
      }
      else if (ctx.demux != DEMUX_NONE) {
        if (ctx.demux == DEMUX_MP4)
          ctx.mp4.newSegment();
        feedDemux(ctx, d, n);
      }
      else {
        // packed audio: each segment starts with its own ID3 tag (the timestamp)
        size_t off = ctx.id3.atFront(d, n);
        ctx.pending.insert(ctx.pending.end(), d + off, d + n);
      }
      if (ctx.kind != KIND_UNSUPPORTED)
        decode(ctx, false);
      if (ctx.kind == KIND_PLAYLIST)
        unsupported(ctx, "not a supported HLS segment");
      if (ctx.kind == KIND_UNSUPPORTED) {
        WARN("antN: %s: not played: %s", u.c_str(), ctx.why.c_str());
        pendingBytes = 0;
        return ctx.decodedAny;
      }
    }
    if (shouldAbort(g))
      break;

    if (pl.endList && next >= pl.segments.size()) {
      // a finished presentation (VOD): decode what is left
      decode(ctx, true);
      if (!ctx.decodedAny && ctx.kind != KIND_UNSUPPORTED)
        unsupported(ctx, "not a supported format");
      if (ctx.kind == KIND_UNSUPPORTED)
        WARN("antN: %s: not played: %s", u.c_str(), ctx.why.c_str());
      pendingBytes = 0;
      return ctx.decodedAny;
    }
    if (!played) {
      // nothing new: the playlist stays as it was for too long, or wait half a target duration (RFC 8216 6.3.4)
      double stalled = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastSegment).count();
      if (stalled > std::clamp(3.0 * pl.targetDuration, std::chrono::duration<double>(STALL_TIMEOUT).count(), HLS_STALL_MAX)) {
        setStatus(ctx.decodedAny ? "connection lost" : "the HLS playlist does not move");
        WARN("antN: HLS playlist %s stopped moving", u.c_str());
        pendingBytes = 0;
        return ctx.decodedAny;
      }
      if (!waitFor(this, g, std::clamp(pl.targetDuration / 2.0, 1.0, 10.0)))
        break;
    }

    std::string body;
    std::string err = fetch(g, u, -1, -1, PLAYLIST_MAX_BYTES, body, NULL);
    if (shouldAbort(g))
      break;
    antn::HlsPlaylist fresh;
    if (err.empty() && !antn::parseHls(body, u, fresh, err) && err.empty())
      err = "broken HLS playlist";
    if (err.empty() && fresh.master)
      err = "not a media playlist";
    if (!err.empty()) {
      WARN("antN: HLS playlist %s: %s", u.c_str(), err.c_str());
      if (++failures >= HLS_MAX_FAILURES) {
        setStatus(ctx.decodedAny ? "connection lost" : err);
        pendingBytes = 0;
        return ctx.decodedAny;
      }
      if (!waitFor(this, g, 1.0))
        break;
      continue; // the old playlist: its next segments, or the wait above
    }
    pl = std::move(fresh);
  }
  pendingBytes = 0;
  return ctx.decodedAny;
}

void ANTN::workerLoop() {
  // 0, not startCount: a start requested before this thread runs must not be missed
  uint32_t handled = 0;
  while (!quit) {
    uint32_t g = startCount;
    if (!playing || g == handled) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    handled = g;
    // the frames the previous stream pushed are tagged with its generation: the audio thread drops them
    failed = false;
    bool ok = runStream(getUrl(), g);
    if (startCount != g)
      continue; // restarted meanwhile: the new generation takes over
    if (!ok) {
      failed = true;
      errorGen = g;
    }
    // The audio thread plays out what is buffered, then stops.
    doneGen = g;
  }
}

void ANTN::process(const ProcessArgs &args) {
  sampleRate.store(args.sampleRate, std::memory_order_relaxed);

  bool start = false;
	if (trigTrigger.process(params[TRIG_PARAM].getValue())) {
    if (playing)
      playing = false;
    else
      start = true;
	}
  // A station chosen from the menu (re)starts at once.
  if (startRequest.load(std::memory_order_relaxed) && startRequest.exchange(false))
    start = true;
  if (start) {
    // nothing of the previous stream may play in the new one: dropped here, and what its worker still
    // pushes (tagged with the old generation) is dropped below
    audio.dropAll();
    gen = ++startCount;
    reader.reset();
    buffered = false;
    playing = true;
  }

  bool haveFrame = false;
  float fl = 0.f, fr = 0.f;
  // frames of an older stream: dropped (a few thousand a sample at most). `fresh`: the ring holds frames of this
  // stream, and only those (while false, nothing is read: an empty ring may still get the old stream's last frames)
  const bool fresh = audio.dropStale(gen, 4096);
  if (playing) {
    bool done = (doneGen == gen);
    if (!buffered) {
      if (fresh && (audio.size() >= prebufferFrames() || done))
        buffered = true;
      else if (done && audio.empty())
        playing = false;
    }
    if (buffered) {
      if (fresh)
        reader.track(audio.size(), prebufferFrames(), args.sampleRate);
      if (!fresh || !reader.next(audio, fl, fr)) {
        // Underrun: wait for the buffer to fill again, or stop if the stream is over.
        buffered = false;
        reader.phase = 0.0;
        if (done)
          playing = false;
      }
      else {
        haveFrame = true;
      }
    }
  }
  else if (env > 0.f && fresh && reader.next(audio, fl, fr)) {
    // Stopped: the fade out plays on the frames already buffered.
    haveFrame = true;
  }
  else {
    audio.dropAll();
    buffered = false;
  }

  if (haveFrame) {
    lastL = fl;
    lastR = fr;
  }
  const float fadeStep = args.sampleTime / 0.005f;
  if (playing && haveFrame)
    env = std::min(env + fadeStep, 1.f);
  else
    env = std::max(env - fadeStep, 0.f);
  float l = lastL * env;
  float r = lastR * env;

  if (args.sampleRate != smoothRate) {
    smoothRate = args.sampleRate;
    smoothCoef = 1.f - std::exp(-args.sampleTime / 0.005f);
  }
  float gainTarget = 5.f * params[GAIN_PARAM].getValue();
  if (smoothGain < 0.f)
    smoothGain = gainTarget;
  smoothGain += (gainTarget - smoothGain) * smoothCoef;
  outputs[OUTL_OUTPUT].setVoltage(smoothGain * l);
  outputs[OUTR_OUTPUT].setVoltage(smoothGain * r);

  // Red: stopped (blinking after a failed stream). Green: connecting or buffering.
  // Blue: playing, with green added when the buffer runs low.
  blinkPhase += args.sampleTime * 2.f;
  if (blinkPhase >= 1.f)
    blinkPhase -= 1.f;
  bool failedNow = !playing && gen != 0 && errorGen == gen;
  bool low = buffered && audio.size() < prebufferFrames() / 4;
  lights[ON_LIGHT].setBrightness(playing ? 0.f : (failedNow && blinkPhase >= 0.5f ? 0.f : 1.f));
  lights[ON_LIGHT+1].setBrightness((playing && !buffered) || low ? 1.f : 0.f);
  lights[ON_LIGHT+2].setBrightness(buffered ? 1.f : 0.f);
  const bool waiting = playing && (!buffered || low);
  listenLit = playing && (!waiting || blinkPhase < 0.5f);
}

struct ANTNTextField : LedDisplayTextField {
  ANTN *module;

	void step() override {
		LedDisplayTextField::step();
		if (module && module->dirty) {
			setText(module->getUrl());
			module->dirty = false;
		}
	}

	void onChange(const ChangeEvent& e) override {
		if (module)
    {
      std::string tText = getText();
      tText.erase(std::remove_if(tText.begin(), tText.end(), [](unsigned char x){return std::isspace(x);}), tText.end());
      // A URL typed by hand is no longer the station chosen from the menu.
      if (tText != module->getUrl())
        module->setStationName("");
      module->setUrl(tText);
      // An emptied field clears the URL and stops what was playing.
      if (tText.empty())
        module->playing = false;
    }
	}
};

// Station name and stream status (format, bitrate, rate, or why it does not play).
struct ANTNStatus : Widget {
  ANTN *module = NULL;
  std::string fontPath = asset::system("res/fonts/ShareTechMono-Regular.ttf");

  void drawLayer(const DrawArgs& args, int layer) override {
    if (layer == 1 && module) {
      std::shared_ptr<window::Font> font = APP->window->loadFont(fontPath);
      if (font && font->handle >= 0) {
        std::string name, status;
        module->getDisplayLines(name, status);
        nvgSave(args.vg);
        nvgIntersectScissor(args.vg, 0, 0, box.size.x, box.size.y);
        nvgFontFaceId(args.vg, font->handle);
        nvgFontSize(args.vg, 11.f);
        nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
        nvgFillColor(args.vg, nvgRGB(0xff, 0xd7, 0x14));
        nvgText(args.vg, 5.f, 2.f, name.c_str(), NULL);
        nvgFillColor(args.vg, nvgRGBA(0xff, 0xd7, 0x14, 0xa0));
        nvgText(args.vg, 5.f, 14.f, status.c_str(), NULL);
        nvgRestore(args.vg);
      }
    }
    Widget::drawLayer(args, layer);
  }
};

struct ANTNDisplay : LedDisplay {
	void setModule(ANTN* module) {
    const float statusHeight = 28.f;
		ANTNTextField* textField = createWidget<ANTNTextField>(Vec(0, 0));
		textField->box.size = Vec(box.size.x, box.size.y - statusHeight);
		textField->multiline = true;
		textField->module = module;
		addChild(textField);

    LedDisplaySeparator *separator = createWidget<LedDisplaySeparator>(Vec(0, box.size.y - statusHeight));
    separator->box.size = Vec(box.size.x, 0);
    addChild(separator);

    ANTNStatus *status = createWidget<ANTNStatus>(Vec(0, box.size.y - statusHeight));
    status->box.size = Vec(box.size.x, statusHeight);
    status->module = module;
    addChild(status);
	}
};

struct ANTNBufferDisplay : TransparentWidget {
	ANTN *module;
	float audioBarBelow = 16.5f;   // the audio bar under the data bar, set by the widget (tools/panels/antn.py AUDIO_BELOW)

	ANTNBufferDisplay() {

	}

  void drawLayer(const DrawArgs& args, int layer) override {
  	if (layer == 1) {
      if (module) {
        nvgSave(args.vg);
      	nvgStrokeWidth(args.vg, 1.0f);
        nvgStrokeColor(args.vg, BLUE_BIDOO);
        nvgFillColor(args.vg, BLUE_BIDOO);
      	nvgBeginPath(args.vg);
        nvgRoundedRect(args.vg,0,0, box.size.x * std::min((float)module->pendingBytes/PENDING_DISPLAY_BYTES,1.0f),5.f,0.0f);
        nvgRoundedRect(args.vg,0,audioBarBelow,box.size.x * std::min((float)module->audio.size()/AUDIOSIZE,1.0f),5.f,0.0f);
      	nvgClosePath(args.vg);
        nvgStroke(args.vg);
      	nvgFill(args.vg);
      	nvgRestore(args.vg);
      }
  	}
  	Widget::drawLayer(args, layer);
  }

};

struct ANTNWidget : BidooWidget {
	ANTNWidget(ANTN *module) {
		setModule(module);
		prepareThemes(asset::plugin(pluginInstance, "res/ANTN.svg"));

		theme::addScrews(this);

		// The panel of tools/panels/antn.py: the old arrangement, now with the theme's screen, the knob and the button on
		// the panel's centre (0.24 and 0.37 px right of their old corners) at their old heights, the out jacks on the grid.
		const float w = box.size.x;

		// The URL and status screen: the theme's top and margins, down to its old bottom (antn.py SCREEN_BOTTOM)
		const float kScreenBottom = 125.f;
		ANTNDisplay *urlDisplay = createWidget<ANTNDisplay>(Vec());
		urlDisplay->box = theme::specificRect(theme::kSideMargin, theme::kScreenTop, w - 2.f * theme::kSideMargin, kScreenBottom - theme::kScreenTop);
		urlDisplay->setModule(module);
		addChild(urlDisplay);

		// The buffer bars across the screen's width, the data bar at its old height, the audio bar under its caption
		// (antn.py BAR_TOP, AUDIO_BELOW)
		const float kBufferTop = 140.f;
		const float kAudioBarBelow = 16.5f;
		const float kBarH = 5.f;
		ANTNBufferDisplay *display = new ANTNBufferDisplay();
		display->module = module;
		display->audioBarBelow = kAudioBarBelow;
		display->box = theme::specificRect(theme::kSideMargin, kBufferTop, w - 2.f * theme::kSideMargin, kAudioBarBelow + kBarH);
		addChild(display);

		// GAIN and LISTEN on the panel's centre, at their old heights (the knob's corner 183, the old LEDBezel's centre).
		// LISTEN is a momentary BidooRoundButton, lit while a stream plays (the old light's green or blue); the screen's
		// status line says what the old light's colours told (connecting, buffering, failed)
		const theme::Size kBezelSize = {21.26028f, 21.25987f};   // the old LEDBezel, for its centre
		const theme::Pos gain = theme::sameCol(theme::specific(w * 0.5f, 0), theme::specificCorner(0, 183, theme::kBlueKnobSize).y);
		const theme::Pos listen = theme::sameCol(gain, theme::specificCorner(0, 246, kBezelSize).y);
		addParam(theme::param<BidooBlueKnob>(gain, module, ANTN::GAIN_PARAM));
		BidooRoundButton *listenButton = theme::param<BidooRoundButton>(listen, module, ANTN::TRIG_PARAM);
		listenButton->momentary = true;
		listenButton->litBy = [=]() { return module && module->listenLit.load(); };   // steady: playing; blinking: waiting
		addParam(listenButton);

		// The stereo out: full jacks, one box each, half a column in from the outer columns of three (antn.py N)
		const int n = 3;
		addOutput(theme::output<PJ301MPort>(theme::jackAt(0.5f, n, 0, w), module, ANTN::OUTL_OUTPUT));
		addOutput(theme::output<PJ301MPort>(theme::jackAt(1.5f, n, 0, w), module, ANTN::OUTR_OUTPUT));
	}

  void appendContextMenu(ui::Menu *menu) override {
    BidooWidget::appendContextMenu(menu);
    // the message FAAD2 asks to show with the program's notices (neaacdec.h, GPLv2 section 2c)
    menu->addChild(new MenuSeparator());
    menu->addChild(createMenuLabel("Code from FAAD2 is copyright (c) Nero AG, www.nero.com"));
    ANTN *m = dynamic_cast<ANTN*>(this->module);
    if (!m || antnStations.empty())
      return;
    menu->addChild(new MenuSeparator());
    std::string current = m->getUrl();
    auto has = [current](const std::string &continent, const std::string &category) {
      for (const AntnStation &s : antnStations)
        if (s.url == current && s.continent == continent && (category.empty() || s.category == category))
          return true;
      return false;
    };
    menu->addChild(createSubmenuItem("Stations", "", [=](ui::Menu *menu) {
      for (const char *continent : ANTN_CONTINENTS) {
        std::string cont = continent;
        bool any = false;
        for (const AntnStation &s : antnStations)
          any = any || s.continent == cont;
        if (!any)
          continue;
        menu->addChild(createSubmenuItem(cont, CHECKMARK(has(cont, "")), [=](ui::Menu *menu) {
          for (const char *category : ANTN_CATEGORIES) {
            std::string cat = category;
            menu->addChild(createSubmenuItem(cat, CHECKMARK(has(cont, cat)), [=](ui::Menu *menu) {
              for (const AntnStation &s : antnStations) {
                if (s.continent != cont || s.category != cat)
                  continue;
                AntnStation st = s;
                menu->addChild(createCheckMenuItem(st.name + " (" + st.country + ")", st.format,
                  [=]() { return m->getUrl() == st.url; },
                  [=]() { m->chooseStation(st); }));
              }
            }));
          }
        }));
      }
    }));
  }
};

Model *modelANTN = createModel<ANTN, ANTNWidget>("antN");
