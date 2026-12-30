// antN's MP4 reader (see IsoBmff.hpp).
#include "IsoBmff.hpp"
#include <algorithm>
#include <cstring>
#include <map>

namespace antn {

static const uint64_t MOOV_MAX = 16u << 20;
static const uint64_t MOOF_MAX = 4u << 20;
static const size_t WINDOW_MAX = 32u << 20;   // mdat kept while the index has not come
static const size_t SAMPLES_MAX = 1u << 21; // 13 hours of AAC at 44.1 kHz
static const uint64_t TO_END = ~(uint64_t) 0;

static inline uint32_t fourcc(const char *s) {
  return ((uint32_t) (uint8_t) s[0] << 24) | ((uint32_t) (uint8_t) s[1] << 16) | ((uint32_t) (uint8_t) s[2] << 8) | (uint8_t) s[3];
}
static inline uint16_t be16(const uint8_t *p) { return (uint16_t) ((p[0] << 8) | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3]; }
static inline uint64_t be64(const uint8_t *p) { return ((uint64_t) be32(p) << 32) | be32(p + 4); }

namespace {
// The child boxes of a box body, each one checked to fit in it.
struct Boxes {
  const uint8_t *p, *end;
  Boxes(const uint8_t *p, size_t n) : p(p), end(p + n) {}
  bool next(uint32_t &type, const uint8_t *&body, size_t &n) {
    const size_t left = (size_t) (end - p);
    if (left < 8)
      return false;
    uint64_t size = be32(p);
    type = be32(p + 4);
    size_t h = 8;
    if (size == 1) {
      if (left < 16)
        return false;
      size = be64(p + 8);
      h = 16;
    }
    else if (size == 0)
      size = left;
    if (size < h || size > left)
      return false;
    body = p + h;
    n = (size_t) size - h;
    p += size;
    return true;
  }
};

bool findChild(const uint8_t *p, size_t n, const char *name, const uint8_t *&body, size_t &len) {
  Boxes b(p, n);
  uint32_t t;
  while (b.next(t, body, len))
    if (t == fourcc(name))
      return true;
  return false;
}

// esds: ES_Descriptor > DecoderConfigDescriptor (object type) > DecoderSpecificInfo (the AudioSpecificConfig)
bool readDescriptor(const uint8_t *&p, const uint8_t *end, int &tag, size_t &len) {
  if (p >= end)
    return false;
  tag = *p++;
  len = 0;
  for (int i = 0; i < 4; i++) {
    if (p >= end)
      return false;
    const uint8_t b = *p++;
    len = (len << 7) | (b & 0x7F);
    if (!(b & 0x80))
      break;
  }
  return len <= (size_t) (end - p);
}

bool parseEsds(const uint8_t *p, size_t n, int &oti, const uint8_t *&dsi, size_t &dsiLength) {
  if (n < 4)
    return false;
  const uint8_t *q = p + 4, *end = p + n;
  int tag;
  size_t len;
  if (!readDescriptor(q, end, tag, len) || tag != 3 || len < 3)
    return false;
  end = q + len;
  const uint8_t flags = q[2];
  q += 3;
  if (flags & 0x80)
    q += 2;
  if (flags & 0x40) {
    if (q >= end)
      return false;
    q += 1 + *q;
  }
  if (flags & 0x20)
    q += 2;
  if (q > end || !readDescriptor(q, end, tag, len) || tag != 4 || len < 13)
    return false;
  const uint8_t *dcEnd = q + len;
  oti = q[0];
  q += 13;
  dsi = nullptr;
  dsiLength = 0;
  if (q < dcEnd && readDescriptor(q, dcEnd, tag, len) && tag == 5) {
    dsi = q;
    dsiLength = len;
  }
  return true;
}

const int RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
} // namespace

void Mp4Demuxer::reset() {
  state = HEADER;
  at = 0;
  headLength = 0;
  box.clear();
  haveTrack = false;
  trackId = trexSize = 0;
  trackCodec = Codec::Unknown;
  asc = AacConfig();
  samples.clear();
  window.clear();
  windowStart = 0;
  why.clear();
}

void Mp4Demuxer::newSegment() {
  state = HEADER;
  at = 0;
  headLength = 0;
  box.clear();
  samples.clear();
  window.clear();
  windowStart = 0;
}

bool Mp4Demuxer::push(const uint8_t *d, size_t n, std::vector<uint8_t> &es) {
  while (n > 0 && why.empty()) {
    if (state == HEADER) {
      const size_t want = headLength < 8 ? 8 : 16;
      const size_t k = std::min(n, want - headLength);
      memcpy(head + headLength, d, k);
      headLength += k;
      d += k;
      n -= k;
      at += k;
      if (headLength < 8)
        continue;
      uint64_t size = be32(head);
      if (size == 1 && headLength < 16)
        continue;
      boxType = be32(head + 4);
      boxStart = at - headLength;
      if (size == 1)
        size = be64(head + 8);
      const size_t h = be32(head) == 1 ? 16 : 8;
      if (be32(head) == 0)
        boxEnd = TO_END;
      else if (size < h) {
        why = "broken MP4 (box size)";
        break;
      }
      else
        boxEnd = boxStart + size < boxStart ? TO_END : boxStart + size;
      headLength = 0;
      if (boxType == fourcc("moov") || boxType == fourcc("moof")) {
        const uint64_t max = boxType == fourcc("moov") ? MOOV_MAX : MOOF_MAX;
        if (boxEnd == TO_END || boxEnd - boxStart > max) {
          why = boxType == fourcc("moov") ? "MP4 index over 16 MB" : "MP4 fragment header over 4 MB";
          break;
        }
        box.clear();
        state = BUFFER;
      }
      else if (boxType == fourcc("mdat")) {
        const uint64_t end = windowStart + window.size();
        if (!haveTrack && !window.empty() && at > end && at - end <= WINDOW_MAX)
          window.resize(window.size() + (size_t) (at - end)); // no index yet: keep the earlier mdat, the gap is never read
        else if (window.empty() || end != at) {
          window.clear();
          windowStart = at;
        }
        state = MDAT;
      }
      else
        state = SKIP;
      if (boxEnd == at)
        boxDone(es);
      continue;
    }
    const size_t k = (size_t) std::min<uint64_t>(n, boxEnd - at);
    if (state == BUFFER)
      box.insert(box.end(), d, d + k);
    else if (state == MDAT) {
      window.insert(window.end(), d, d + k);
      drain(es);
    }
    d += k;
    n -= k;
    at += k;
    if (at == boxEnd)
      boxDone(es);
  }
  return why.empty();
}

void Mp4Demuxer::boxDone(std::vector<uint8_t> &es) {
  if (state == BUFFER) {
    if (boxType == fourcc("moov")) {
      if (parseMoov(box.data(), box.size()))
        drain(es); // an index at the end: the samples kept wait in the window
    }
    else if (!haveTrack)
      why = "MP4 fragment without its init section";
    else
      parseMoof(box.data(), box.size(), boxStart);
    box.clear();
  }
  state = HEADER;
}

bool Mp4Demuxer::parseMoov(const uint8_t *p, size_t n) {
  if (haveTrack)
    return false; // one index per file
  Boxes b(p, n);
  uint32_t t;
  const uint8_t *body;
  size_t len;
  std::map<uint32_t, uint32_t> trex;
  std::string unsupported;
  std::vector<Sample> table;
  while (b.next(t, body, len)) {
    if (t == fourcc("trak") && !haveTrack) {
      uint32_t id = 0;
      Codec c = Codec::Unknown;
      AacConfig cfg;
      std::vector<Sample> s;
      if (parseTrak(body, len, id, c, cfg, s, unsupported)) {
        haveTrack = true;
        trackId = id;
        trackCodec = c;
        asc = cfg;
        table.swap(s);
      }
    }
    else if (t == fourcc("mvex")) {
      Boxes m(body, len);
      uint32_t mt;
      const uint8_t *mb;
      size_t ml;
      while (m.next(mt, mb, ml))
        if (mt == fourcc("trex") && ml >= 24)
          trex[be32(mb + 4)] = be32(mb + 16);
    }
  }
  if (!haveTrack) {
    why = unsupported.empty() ? "MP4 without an audio track" : unsupported;
    return false;
  }
  if (trex.count(trackId))
    trexSize = trex[trackId];
  std::sort(table.begin(), table.end(), [](const Sample &a, const Sample &b) { return a.offset < b.offset; });
  samples.assign(table.begin(), table.end());
  return true;
}

bool Mp4Demuxer::parseTrak(const uint8_t *p, size_t n, uint32_t &id, Codec &codec, AacConfig &cfg, std::vector<Sample> &table,
                           std::string &unsupported) {
  const uint8_t *tkhd, *mdia, *hdlr, *minf, *stbl, *stsd;
  size_t tkhdN, mdiaN, hdlrN, minfN, stblN, stsdN;
  if (!findChild(p, n, "tkhd", tkhd, tkhdN) || !findChild(p, n, "mdia", mdia, mdiaN) || !findChild(mdia, mdiaN, "hdlr", hdlr, hdlrN)
      || hdlrN < 12 || be32(hdlr + 8) != fourcc("soun") || !findChild(mdia, mdiaN, "minf", minf, minfN)
      || !findChild(minf, minfN, "stbl", stbl, stblN) || !findChild(stbl, stblN, "stsd", stsd, stsdN) || stsdN < 16)
    return false;
  const bool v1 = tkhdN >= 1 && tkhd[0] == 1;
  if (tkhdN < (v1 ? 24u : 16u))
    return false;
  id = be32(tkhd + (v1 ? 20 : 12));
  // the first sample entry
  Boxes entries(stsd + 8, stsdN - 8);
  uint32_t type;
  const uint8_t *e;
  size_t en;
  if (!entries.next(type, e, en))
    return false;
  if (type == fourcc(".mp3"))
    codec = Codec::Mpeg;
  else if (type == fourcc("mp4a")) {
    if (en < 28)
      return false;
    const int version = be16(e + 8);
    const size_t skip = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    if (en < skip)
      return false;
    const int channels = be16(e + 16);
    const uint32_t rate = be32(e + 24) >> 16;
    const uint8_t *esds;
    size_t esdsN;
    const uint8_t *wave;
    size_t waveN;
    if (!findChild(e + skip, en - skip, "esds", esds, esdsN)) {
      if (!findChild(e + skip, en - skip, "wave", wave, waveN) || !findChild(wave, waveN, "esds", esds, esdsN))
        return false;
    }
    int oti;
    const uint8_t *dsi;
    size_t dsiN;
    if (!parseEsds(esds, esdsN, oti, dsi, dsiN))
      return false;
    if (oti == 0x69 || oti == 0x6B)
      codec = Codec::Mpeg;
    else if (oti == 0x40 || (oti >= 0x66 && oti <= 0x68)) {
      if (dsi && parseAudioSpecificConfig(dsi, dsiN, cfg)) {
      }
      else if (oti != 0x40) {
        cfg.objectType = oti - 0x66 + 1;
        cfg.channelConfig = channels;
        cfg.rateIndex = -1;
        for (int i = 0; i < 13; i++)
          if (RATES[i] == (int) rate)
            cfg.rateIndex = i;
      }
      else
        return false;
      uint8_t probe[7];
      if (!makeAdtsHeader(cfg, 0, probe)) {
        unsupported = "MP4 with AAC object type " + std::to_string(cfg.objectType) + ": not supported";
        return false;
      }
      codec = Codec::Aac;
    }
    else {
      unsupported = "MP4 with audio object type " + std::to_string(oti) + ": not supported";
      return false;
    }
  }
  else {
    char name[5] = {(char) (type >> 24), (char) (type >> 16), (char) (type >> 8), (char) type, 0};
    for (char &c : name)
      if (c && (c < 32 || c > 126))
        c = '?';
    unsupported = type == fourcc("enca") ? std::string("encrypted MP4: not supported")
                                         : "MP4 with " + std::string(name) + " audio: not supported";
    return false;
  }
  // the sample table of a progressive file (empty in a fragmented one)
  const uint8_t *stsz, *stsc, *stco;
  size_t stszN, stscN, stcoN;
  bool co64 = false;
  if (!findChild(stbl, stblN, "stsz", stsz, stszN) || stszN < 12 || !findChild(stbl, stblN, "stsc", stsc, stscN) || stscN < 8)
    return true;
  if (!findChild(stbl, stblN, "stco", stco, stcoN)) {
    if (!findChild(stbl, stblN, "co64", stco, stcoN))
      return true;
    co64 = true;
  }
  if (stcoN < 8)
    return true;
  const uint32_t fixed = be32(stsz + 4);
  const uint64_t count = be32(stsz + 8);
  if (count > SAMPLES_MAX || (fixed == 0 && count * 4 > stszN - 12)) {
    unsupported = "MP4 index too large";
    return false;
  }
  const uint64_t chunks = std::min<uint64_t>(be32(stco + 4), (stcoN - 8) / (co64 ? 8 : 4));
  const uint64_t runs = std::min<uint64_t>(be32(stsc + 4), (stscN - 8) / 12);
  table.reserve((size_t) count);
  uint64_t sample = 0, previous = 0;
  for (uint64_t r = 0; r < runs && sample < count; r++) {
    const uint8_t *run = stsc + 8 + r * 12;
    const uint64_t first = be32(run), perChunk = be32(run + 4);
    const uint64_t last = r + 1 < runs ? (uint64_t) be32(run + 12) : chunks + 1;
    if (first <= previous) // runs go up: each chunk is walked once at most
      break;
    previous = first;
    for (uint64_t c = first; c < last && c <= chunks && sample < count; c++) {
      const uint8_t *o = stco + 8 + (c - 1) * (co64 ? 8 : 4);
      uint64_t off = co64 ? be64(o) : be32(o);
      for (uint64_t k = 0; k < perChunk && sample < count; k++, sample++) {
        const uint32_t size = fixed ? fixed : be32(stsz + 12 + sample * 4);
        table.push_back({off, size});
        off += size;
      }
    }
  }
  return true;
}

bool Mp4Demuxer::parseMoof(const uint8_t *p, size_t n, uint64_t start) {
  samples.clear(); // a fragment's samples are in the mdat that follows it
  Boxes b(p, n);
  uint32_t t;
  const uint8_t *traf;
  size_t trafN;
  uint64_t dataEnd = start, total = 0;
  while (b.next(t, traf, trafN)) {
    if (t != fourcc("traf"))
      continue;
    Boxes tb(traf, trafN);
    uint32_t tt;
    const uint8_t *q;
    size_t qn;
    bool ours = false;
    uint64_t base = dataEnd;
    uint32_t defaultSize = trexSize;
    while (tb.next(tt, q, qn)) {
      if (tt == fourcc("tfhd")) {
        if (qn < 8)
          return false;
        const uint32_t flags = be32(q) & 0xFFFFFF;
        ours = be32(q + 4) == trackId;
        size_t o = 8;
        if (flags & 0x01) {
          if (qn < o + 8)
            return false;
          base = be64(q + o);
          o += 8;
        }
        else if (flags & 0x020000)
          base = start;
        if (flags & 0x02)
          o += 4;
        if (flags & 0x08)
          o += 4;
        if (flags & 0x10) {
          if (qn < o + 4)
            return false;
          defaultSize = be32(q + o);
        }
        dataEnd = base;
      }
      else if (tt == fourcc("trun")) {
        if (qn < 8)
          return false;
        const uint32_t flags = be32(q) & 0xFFFFFF;
        const uint64_t count = be32(q + 4);
        size_t o = 8;
        uint64_t off = dataEnd;
        if (flags & 0x01) {
          if (qn < o + 4)
            return false;
          off = base + (uint64_t) (int64_t) (int32_t) be32(q + o);
          o += 4;
        }
        if (flags & 0x04)
          o += 4;
        const size_t per = 4 * (((flags >> 8) & 1) + ((flags >> 9) & 1) + ((flags >> 10) & 1) + ((flags >> 11) & 1));
        if (o > qn || count > SAMPLES_MAX - total || count * per > qn - o)
          return false;
        total += count; // a budget for the whole fragment, even with empty sample entries
        for (uint64_t i = 0; i < count; i++) {
          const uint8_t *s = q + o + i * per + ((flags & 0x100) ? 4 : 0);
          const uint32_t size = (flags & 0x200) ? be32(s) : defaultSize;
          if (ours && size > 0 && samples.size() < SAMPLES_MAX)
            samples.push_back({off, size});
          off += size;
        }
        dataEnd = off;
      }
    }
  }
  return true;
}

void Mp4Demuxer::drain(std::vector<uint8_t> &es) {
  const uint64_t end = windowStart + window.size();
  while (!samples.empty()) {
    const Sample s = samples.front();
    if (s.offset < windowStart) { // before what we kept: lost
      samples.pop_front();
      continue;
    }
    const uint64_t rel = s.offset - windowStart;
    if (rel > window.size() || s.size > window.size() - rel)
      break;
    const uint8_t *src = window.data() + rel;
    if (trackCodec == Codec::Aac) {
      uint8_t adts[7];
      if (makeAdtsHeader(asc, s.size, adts)) {
        es.insert(es.end(), adts, adts + 7);
        es.insert(es.end(), src, src + s.size);
      }
    }
    else
      es.insert(es.end(), src, src + s.size);
    samples.pop_front();
  }
  // keep only the bytes the next sample may need
  uint64_t keep = end;
  if (!samples.empty())
    keep = std::min(end, samples.front().offset);
  else if (!haveTrack)
    keep = windowStart; // no index yet: keep it all
  if (keep > windowStart) {
    window.erase(window.begin(), window.begin() + (size_t) (keep - windowStart));
    windowStart = keep;
  }
  if (window.size() > WINDOW_MAX)
    why = haveTrack ? "broken MP4 (sample over 32 MB)" : "MP4 with its index at the end, over 32 MB: not supported";
}

} // namespace antn
