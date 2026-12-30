// antN's MP4 reader (ISO 14496-12 and -14), without Rack: progressive files (M4A) and fragmented ones (fMP4, CMAF,
// HLS segments), read in file order with no seek. Gives the samples of the first audio track as the bytes of an
// elementary stream: AAC with an ADTS header added to each, MPEG audio as it is.
#pragma once
#include "Sniff.hpp"
#include <deque>

namespace antn {

class Mp4Demuxer {
public:
  enum class Codec { Unknown, Aac, Mpeg };
  void reset();      // a new file, or an HLS init section to come
  void newSegment(); // the next HLS media segment, after its init section: box parsing starts again at its first byte
  // Appends the audio bytes found to es. False when the file is broken or holds no audio antN reads: see error().
  bool push(const uint8_t *d, size_t n, std::vector<uint8_t> &es);
  Codec codec() const { return trackCodec; }
  const std::string &error() const { return why; }

private:
  struct Sample {
    uint64_t offset;
    uint32_t size;
  };
  enum State { HEADER, BUFFER, SKIP, MDAT };
  void boxDone(std::vector<uint8_t> &es);
  bool parseMoov(const uint8_t *p, size_t n);
  bool parseTrak(const uint8_t *p, size_t n, uint32_t &id, Codec &codec, AacConfig &asc, std::vector<Sample> &table,
                 std::string &unsupported);
  bool parseMoof(const uint8_t *p, size_t n, uint64_t start);
  void drain(std::vector<uint8_t> &es);
  State state = HEADER;
  uint64_t at = 0; // offset of the next byte in the file (segment)
  uint8_t head[16];
  size_t headLength = 0;
  uint32_t boxType = 0;
  uint64_t boxStart = 0, boxEnd = 0;
  std::vector<uint8_t> box;
  bool haveTrack = false;
  uint32_t trackId = 0, trexSize = 0;
  Codec trackCodec = Codec::Unknown;
  AacConfig asc;
  std::deque<Sample> samples;
  std::vector<uint8_t> window; // mdat bytes kept for samples to come
  uint64_t windowStart = 0;
  std::string why;
};

} // namespace antn
