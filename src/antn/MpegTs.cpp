// antN's MPEG-TS reader (see MpegTs.hpp).
#include "MpegTs.hpp"
#include <cstring>

namespace antn {

static const size_t TS = 188;
static const size_t PACKETS_WITHOUT_AUDIO = 4000; // 750 KB: past it, no audio track will come

void TsDemuxer::reset() {
  buf.clear();
  psi.clear();
  psiPid = pmtPid = audioPid = -1;
  audioCodec = Codec::Unknown;
  inPes = false;
  synced = false;
  packets = 0;
  why.clear();
}

bool TsDemuxer::push(const uint8_t *d, size_t n, std::vector<uint8_t> &es) {
  if (!why.empty())
    return false;
  buf.insert(buf.end(), d, d + n);
  size_t i = 0;
  while (i + TS <= buf.size()) {
    // a packet starts at a sync byte followed, one packet later, by another; right after a packet, the end of what we
    // have will do (the last packet of a segment). Out of sync, a lone sync byte may be garbage: wait for the next one.
    if (buf[i] != 0x47 || (i + 2 * TS <= buf.size() && buf[i + TS] != 0x47)) {
      i++;
      synced = false;
      continue;
    }
    if (i + 2 * TS > buf.size() && !synced)
      break;
    packet(buf.data() + i, es);
    i += TS;
    synced = true;
    if (!why.empty())
      break;
  }
  buf.erase(buf.begin(), buf.begin() + i); // fewer than two packets stay
  return why.empty();
}

void TsDemuxer::packet(const uint8_t *p, std::vector<uint8_t> &es) {
  packets++;
  if (audioPid < 0 && packets > PACKETS_WITHOUT_AUDIO) {
    why = "MPEG-TS without an audio track";
    return;
  }
  if (p[1] & 0x80)
    return; // transport error
  const bool start = (p[1] & 0x40) != 0;
  const int pid = ((p[1] & 0x1F) << 8) | p[2];
  const int afc = (p[3] >> 4) & 3;
  if ((p[3] & 0xC0) != 0)
    return; // scrambled
  size_t off = 4;
  if (afc == 2 || afc == 0)
    return;
  if (afc == 3) {
    off += 1 + (size_t) p[4];
    if (off >= TS)
      return;
  }
  const uint8_t *pl = p + off;
  size_t n = TS - off;
  if (pid == 0 || (pid == pmtPid && pmtPid >= 0)) {
    section(pid, pl, n, start);
    return;
  }
  if (pid != audioPid || audioPid < 0)
    return;
  if (start) {
    inPes = false;
    // PES header: 00 00 01, stream id, length, then (for audio) flags and the header's own length
    if (n < 9 || pl[0] != 0 || pl[1] != 0 || pl[2] != 1)
      return;
    size_t h = 6;
    const int sid = pl[3];
    if (sid != 0xBC && sid != 0xBE && sid != 0xBF && sid != 0xF0 && sid != 0xF1 && sid != 0xF2 && sid != 0xF8 && sid != 0xFF) {
      if ((pl[6] & 0xC0) != 0x80)
        return;
      h = 9 + (size_t) pl[8];
    }
    if (h > n)
      return;
    inPes = true;
    es.insert(es.end(), pl + h, pl + n);
    return;
  }
  if (inPes)
    es.insert(es.end(), pl, pl + n);
}

void TsDemuxer::section(int pid, const uint8_t *pl, size_t n, bool start) {
  if (start) {
    const size_t pointer = pl[0];
    if (1 + pointer >= n)
      return;
    psi.assign(pl + 1 + pointer, pl + n);
    psiPid = pid;
  }
  else if (psiPid == pid && !psi.empty() && psi.size() < 4096)
    psi.insert(psi.end(), pl, pl + n);
  else
    return;
  if (psi.size() < 3)
    return;
  const size_t len = 3 + ((((size_t) psi[1] & 0x0F) << 8) | psi[2]);
  if (len > 1024 + 3) {
    psi.clear();
    return;
  }
  if (psi.size() < len)
    return;
  table(psi.data(), len);
  psi.clear();
}

void TsDemuxer::table(const uint8_t *s, size_t n) {
  // table id, length, 5 bytes of header, the entries, CRC
  if (n < 12)
    return;
  const size_t end = n - 4;
  if (s[0] == 0x00) { // PAT
    for (size_t i = 8; i + 4 <= end; i += 4) {
      const int program = (s[i] << 8) | s[i + 1];
      if (program != 0) {
        pmtPid = ((s[i + 2] & 0x1F) << 8) | s[i + 3];
        return;
      }
    }
  }
  else if (s[0] == 0x02 && audioPid < 0) { // PMT
    size_t i = 12 + ((((size_t) s[10] & 0x0F) << 8) | s[11]);
    std::string other;
    while (i + 5 <= end) {
      const int type = s[i];
      const int pid = ((s[i + 1] & 0x1F) << 8) | s[i + 2];
      const size_t info = (((size_t) s[i + 3] & 0x0F) << 8) | s[i + 4];
      if (type == 0x0F || type == 0x03 || type == 0x04) {
        audioPid = pid;
        audioCodec = type == 0x0F ? Codec::Adts : Codec::Mpeg;
        return;
      }
      if (type == 0x11)
        other = "AAC LATM";
      else if (type == 0x81 || type == 0x87)
        other = "AC-3";
      i += 5 + info;
    }
    if (!other.empty())
      why = "MPEG-TS with " + other + " audio: not supported";
  }
}

} // namespace antn
