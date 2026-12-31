// antN's MPEG-TS reader (ISO 13818-1), without Rack: the first audio track of the first program, as the bytes of its
// elementary stream (ADTS AAC or MPEG audio), which decoders resync on by themselves.
#pragma once
#include "Sniff.hpp"

namespace antn {

class TsDemuxer {
public:
  enum class Codec { Unknown, Adts, Mpeg };
  // After a discontinuity: forget the packet buffer and the tables.
  void reset();
  // Appends the audio bytes found to es. False when the stream carries no audio antN reads: see error().
  bool push(const uint8_t *d, size_t n, std::vector<uint8_t> &es);
  Codec codec() const { return audioCodec; }
  const std::string &error() const { return why; }

private:
  void packet(const uint8_t *p, std::vector<uint8_t> &es);
  void section(int pid, const uint8_t *payload, size_t n, bool start);
  void table(const uint8_t *s, size_t n);
  std::vector<uint8_t> buf;
  std::vector<uint8_t> psi;
  int psiPid = -1;
  int pmtPid = -1;
  int audioPid = -1;
  Codec audioCodec = Codec::Unknown;
  bool inPes = false;
  bool synced = false; // buf starts right after a packet
  size_t packets = 0;
  std::string why;
};

} // namespace antn
