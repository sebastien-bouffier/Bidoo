// antN's Ogg reader (see Ogg.hpp).
#include "Ogg.hpp"
#include <cstring>

namespace antn {

namespace {
struct CrcTable {
  uint32_t t[256];
  CrcTable() {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t r = i << 24;
      for (int k = 0; k < 8; k++)
        r = (r & 0x80000000u) ? (r << 1) ^ 0x04C11DB7u : r << 1;
      t[i] = r;
    }
  }
};
} // namespace

static uint32_t oggCrc(uint32_t crc, const uint8_t *d, size_t n) {
  static const CrcTable table; // built once, thread-safe
  for (size_t i = 0; i < n; i++)
    crc = (crc << 8) ^ table.t[((crc >> 24) ^ d[i]) & 0xFF];
  return crc;
}

ParseResult readOggPage(const uint8_t *d, size_t n, OggPage &page, size_t &length) {
  if (n < 4)
    return memcmp(d, "OggS", n) == 0 ? ParseResult::NeedMore : ParseResult::Bad;
  if (memcmp(d, "OggS", 4) != 0)
    return ParseResult::Bad;
  if (n < 27)
    return ParseResult::NeedMore;
  if (d[4] != 0 || (d[5] & ~7))
    return ParseResult::Bad;
  const int segments = d[26];
  if (n < 27 + (size_t) segments)
    return ParseResult::NeedMore;
  size_t body = 0;
  for (int i = 0; i < segments; i++)
    body += d[27 + i];
  const size_t total = 27 + segments + body;
  if (n < total)
    return ParseResult::NeedMore;
  // the CRC is computed with its own field set to zero
  static const uint8_t zero[4] = {0, 0, 0, 0};
  uint32_t crc = oggCrc(0, d, 22);
  crc = oggCrc(crc, zero, 4);
  crc = oggCrc(crc, d + 26, total - 26);
  const uint32_t want = d[22] | ((uint32_t) d[23] << 8) | ((uint32_t) d[24] << 16) | ((uint32_t) d[25] << 24);
  if (crc != want)
    return ParseResult::Bad;
  page.continued = (d[5] & 1) != 0;
  page.bos = (d[5] & 2) != 0;
  page.eos = (d[5] & 4) != 0;
  page.serial = d[14] | ((uint32_t) d[15] << 8) | ((uint32_t) d[16] << 16) | ((uint32_t) d[17] << 24);
  page.segments = segments;
  page.lacing = d + 27;
  page.body = d + 27 + segments;
  page.bodyLength = body;
  length = total;
  return ParseResult::Ok;
}

void OggPackets::reset() {
  chosen = ended = dataSeen = open = dropping = firstPending = false;
  partial.clear();
}

void OggPackets::add(const OggPage &page, std::vector<Packet> &out) {
  if (page.bos) {
    if (!chosen || ended || dataSeen) {
      reset();
      chosen = true;
      serial = page.serial;
      firstPending = true;
    }
  }
  if (!chosen || page.serial != serial)
    return;
  if (!page.bos)
    dataSeen = true;
  if (page.continued && !open)
    dropping = true; // the packet's start was lost
  else if (!page.continued && open) {
    partial.clear(); // the packet never ended
    dropping = false;
  }
  size_t off = 0;
  for (int i = 0; i < page.segments; i++) {
    const size_t len = page.lacing[i];
    if (off + len > page.bodyLength)
      break;
    if (!dropping) {
      if (partial.size() + len > maxPacket) {
        partial.clear();
        dropping = true;
      }
      else
        partial.insert(partial.end(), page.body + off, page.body + off + len);
    }
    off += len;
    if (len < 255) {
      if (!dropping) {
        Packet p;
        p.data.swap(partial);
        p.first = firstPending;
        firstPending = false;
        out.push_back(std::move(p));
      }
      partial.clear();
      dropping = false;
      open = false;
    }
    else
      open = true;
  }
  if (page.eos) {
    ended = true;
    open = dropping = false;
    partial.clear();
  }
}

} // namespace antn
