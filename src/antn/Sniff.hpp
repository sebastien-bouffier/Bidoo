// antN's stream parsing, without Rack: standard C++ only, no third-party code. Every byte comes from the network:
// each function checks every length and offset against the bytes it is given.
// Sniff: format detection, URLs, ID3v2, ADTS, AAC AudioSpecificConfig, RIFF WAVE, native FLAC metadata, OpusHead.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace antn {

std::string lowercase(std::string s);
std::string trim(const std::string &s);
// lowercase extension of the URL's path (".m3u8"), "" without one
std::string urlExtension(const std::string &url);
// ref (absolute, //host, /path or relative) resolved against base (RFC 3986, dot segments removed)
std::string resolveUrl(const std::string &base, const std::string &ref);

// Length of the ID3v2 tag at d (header, body, footer), 0 if d does not start with one. Needs 10 bytes.
size_t id3Length(const uint8_t *d, size_t n);

// The ID3v2 tags of a stream (in front, or between two songs), dropped as their bytes arrive whatever their size (a
// cover art can weigh megabytes): their bytes are never kept, nor counted as audio that does not decode (F-1954).
struct Id3Drop {
  size_t still = 0;   // bytes of the last tag yet to arrive, dropped as they come
  size_t dropped = 0; // tag bytes dropped since the last reset
  void reset() { still = 0; dropped = 0; }
  // Of n arriving bytes, how many at the front belong to a tag being dropped (the caller drops them).
  size_t arriving(size_t n);
  // The tags one after another at d: how many bytes of d to drop now. What of the last tag has not arrived yet is
  // left to arriving(). 0 if d does not start with a tag (or not with a whole tag header yet).
  size_t atFront(const uint8_t *d, size_t n);
  // The ID3v1 tag at d (the 128 bytes, "TAG" first, that end a song taken from an MP3 file): 128 to drop, or 0.
  size_t v1AtFront(const uint8_t *d, size_t n);
};

// Length of the MPEG audio frame whose header is at d, padding included (as minimp3 counts it), 0 if d holds no valid
// header or a free-format one. Needs 4 bytes.
size_t mpegFrameLength(const uint8_t *d);
// The bytes the MP3 decoder may see at d: n, or the frames at d up to an ID3v2 or ID3v1 tag met within 10 frames (the
// end of a song). minimp3 takes a frame only when the next one's header follows, and after a resync only when the
// next 10 headers match or the buffer ends; on a tag it would search on inside it, the frames lost and the tag no
// longer at the read position to be dropped (F-2014).
size_t mp3Span(const uint8_t *d, size_t n);

// ADTS header: 12-bit sync and layer 00 (an MP3 header never has layer 00). Needs 2 bytes; the length 6.
inline bool isAdtsSync(const uint8_t *p) { return p[0] == 0xFF && (p[1] & 0xF6) == 0xF0; }
inline size_t adtsFrameLength(const uint8_t *p) {
  return ((size_t)(p[3] & 3) << 11) | ((size_t)p[4] << 3) | (p[5] >> 5);
}

// The AAC configuration (ISO 14496-3 AudioSpecificConfig), as an MP4 or fMP4 track gives it.
struct AacConfig {
  int objectType = 0;      // of the core (2: LC), after an explicit SBR or PS signal
  int rateIndex = -1;      // 0..12, of the core
  int channelConfig = 0;   // 1..7
  bool sbr = false;        // explicit SBR or PS (HE-AAC)
};
bool parseAudioSpecificConfig(const uint8_t *d, size_t n, AacConfig &out);
// The 7-byte ADTS header of one raw AAC frame of `payload` bytes; false if it cannot be one (no ADTS profile, too long)
bool makeAdtsHeader(const AacConfig &c, size_t payload, uint8_t out[7]);

// What the first bytes are (an ID3v2 tag skipped). NeedMore: too few bytes to tell yet.
enum class Container { NeedMore, Unknown, Mp3, Adts, Ogg, Flac, Wav, Mp4, Ts };
// `final`: no more bytes will come (decide on what there is)
Container sniffAudio(const uint8_t *d, size_t n, bool final);
// The container a Content-Type names, Unknown if none
Container containerFromType(const std::string &contentType);
const char *containerName(Container c);

// RIFF WAVE (and RF64): PCM 8/16/24/32-bit integer, 32/64-bit float, mono to 8 channels.
struct WavFormat {
  int channels = 0, rate = 0, bits = 0, blockAlign = 0;
  bool isFloat = false;
  uint64_t dataBytes = 0; // the samples' length, 0 when unknown (a live stream, RF64)
};
enum class ParseResult { NeedMore, Ok, Bad };
// dataOffset: where the samples start
ParseResult parseWavHeader(const uint8_t *d, size_t n, WavFormat &out, size_t &dataOffset, std::string &why);
// `frames` whole frames from src (frames * blockAlign bytes), mixed down to stereo, -1..1
void wavToFloat(const WavFormat &f, const uint8_t *src, size_t frames, float *left, float *right);
// What each of `channels` (1..8) adds to the left and to the right of a stereo mix. vorbisOrder: the Vorbis and Opus
// order (L C R ...), else the WAV and FLAC one (L R C LFE ...). The LFE is left out, the sum stays at most 1.
void downmixGains(int channels, bool vorbisOrder, float left[8], float right[8]);

// Native FLAC: "fLaC" and its metadata blocks. Ok: audioOffset is where the frames start, maxFrameBytes a bound on
// one frame (from STREAMINFO). A missing "fLaC" (a stream joined midway) is Bad.
ParseResult parseFlacMetadata(const uint8_t *d, size_t n, size_t &audioOffset, size_t &maxFrameBytes, std::string &why);
// A 4-byte STREAMINFO block header and its 34 bytes, the last-block flag set, from an Ogg FLAC first packet; false if
// the packet is not one
bool flacFromOggHead(const uint8_t *packet, size_t n, std::vector<uint8_t> &nativeHead);

// OpusHead (RFC 7845 5.1)
struct OpusHead {
  int channels = 0, preSkip = 0, gainQ8 = 0, family = 0, streams = 0, coupled = 0;
  uint8_t mapping[255] = {};
};
bool parseOpusHead(const uint8_t *packet, size_t n, OpusHead &out);

} // namespace antn
