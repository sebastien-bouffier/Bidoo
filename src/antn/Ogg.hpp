// antN's Ogg reader (RFC 3533), without Rack: pages, their CRC, and the packets of one logical stream.
#pragma once
#include "Sniff.hpp"

namespace antn {

struct OggPage {
  uint32_t serial = 0;
  bool continued = false, bos = false, eos = false;
  const uint8_t *lacing = nullptr;
  int segments = 0;
  const uint8_t *body = nullptr;
  size_t bodyLength = 0;
};

// One whole page at d: Ok with its length, NeedMore, or Bad when d holds no valid page there (look for the next "OggS").
ParseResult readOggPage(const uint8_t *d, size_t n, OggPage &page, size_t &length);

// The packets of one logical stream. A new stream (BOS) after the current one has ended or carried data replaces it:
// web radios chain a new stream at each track. Other streams of a grouped start are ignored.
class OggPackets {
public:
  struct Packet {
    std::vector<uint8_t> data;
    bool first = false; // the first packet of a new logical stream
  };
  explicit OggPackets(size_t maxPacket = 1u << 20) : maxPacket(maxPacket) {}
  void add(const OggPage &page, std::vector<Packet> &out); // packets over maxPacket are dropped
  void reset();

private:
  size_t maxPacket;
  bool chosen = false, ended = false, dataSeen = false, open = false, dropping = false, firstPending = false;
  uint32_t serial = 0;
  std::vector<uint8_t> partial;
};

} // namespace antn
