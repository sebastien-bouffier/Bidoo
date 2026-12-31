// antN's stream readers (src/antn, no Rack) on valid streams built here, then on truncated, oversized and garbage
// ones: no crash, no read past the end (each buffer ends at a page that may not be read), no endless loop, and the
// valid streams come out whole, fed at once or in small pieces (F-1948).
//   g++ -std=c++17 -O1 -g -I src tools/tests/antn_parsers_test.cpp src/antn/*.cpp -o antn_parsers_test && ./antn_parsers_test
#include "antn/Sniff.hpp"
#include "antn/Ogg.hpp"
#include "antn/MpegTs.hpp"
#include "antn/IsoBmff.hpp"
#include "antn/Hls.hpp"
#define MINIMP3_IMPLEMENTATION
#include "dep/minimp3/minimp3.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace antn;
typedef std::vector<uint8_t> Bytes;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// A copy of the bytes whose last byte sits right before a page that may not be read.
struct Guarded {
  uint8_t *p = nullptr;
  uint8_t *base = nullptr;
  size_t total = 0;
  Guarded(const uint8_t *d, size_t n) {
    const size_t page = 65536;
    total = (n + page - 1) / page * page + page;
#ifdef _WIN32
    base = (uint8_t*) VirtualAlloc(nullptr, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD old;
    VirtualProtect(base + total - page, page, PAGE_NOACCESS, &old);
#else
    base = (uint8_t*) mmap(nullptr, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(base + total - page, page, PROT_NONE);
#endif
    p = base + total - page - n;
    if (n)
      memcpy(p, d, n);
  }
  ~Guarded() {
#ifdef _WIN32
    VirtualFree(base, 0, MEM_RELEASE);
#else
    munmap(base, total);
#endif
  }
};

static uint32_t rngState = 12345;
static uint32_t rnd() {
  rngState ^= rngState << 13;
  rngState ^= rngState >> 17;
  rngState ^= rngState << 5;
  return rngState;
}

typedef std::function<void(const uint8_t*, size_t)> Feeder;

// every prefix (or a spread of them), mutated copies, random bytes behind the same first bytes, pure noise
static void hostile(const Bytes &valid, const Feeder &feed) {
  const size_t n = valid.size();
  const size_t step = n <= 3000 ? 1 : n / 1500;
  for (size_t len = 0; len < n; len += step) {
    Guarded g(valid.data(), len);
    feed(g.p, len);
  }
  for (int k = 0; k < 400; k++) {
    Bytes m = valid;
    int edits = 1 + rnd() % 8;
    for (int e = 0; e < edits && !m.empty(); e++) {
      size_t at = rnd() % m.size();
      uint32_t r = rnd() % 4;
      m[at] = r == 0 ? 0xFF : r == 1 ? 0 : (uint8_t) rnd();
    }
    if (rnd() % 4 == 0 && !m.empty())
      m.resize(rnd() % m.size());
    Guarded g(m.data(), m.size());
    feed(g.p, m.size());
  }
  for (int k = 0; k < 200; k++) {
    Bytes m(rnd() % 5000);
    for (uint8_t &b : m)
      b = (uint8_t) rnd();
    size_t keep = std::min(m.size(), (size_t) (rnd() % 64));
    std::copy(valid.begin(), valid.begin() + std::min(keep, n), m.begin());
    Guarded g(m.data(), m.size());
    feed(g.p, m.size());
  }
}

// ---- builders
static void be16(Bytes &b, uint32_t v) { b.push_back(v >> 8); b.push_back(v); }
static void be32(Bytes &b, uint32_t v) { be16(b, v >> 16); be16(b, v & 0xFFFF); }
static void le16(Bytes &b, uint32_t v) { b.push_back(v); b.push_back(v >> 8); }
static void le32(Bytes &b, uint32_t v) { le16(b, v & 0xFFFF); le16(b, v >> 16); }
static void put(Bytes &b, const Bytes &x) { b.insert(b.end(), x.begin(), x.end()); }
static void put(Bytes &b, const char *s) { b.insert(b.end(), s, s + strlen(s)); }
static Bytes box(const char *type, const Bytes &payload) {
  Bytes b;
  be32(b, 8 + payload.size());
  put(b, type);
  put(b, payload);
  return b;
}
static Bytes zeros(size_t n) { return Bytes(n, 0); }

// AAC LC, 44.1 kHz, stereo
static const uint8_t ASC[2] = {0x12, 0x10};

static Bytes samplePayload(int i) {
  Bytes s(20 + (i * 37) % 300);
  for (size_t k = 0; k < s.size(); k++)
    s[k] = (uint8_t) (i * 7 + k);
  return s;
}

static Bytes adtsFrames(int count, bool zero) {
  AacConfig c;
  parseAudioSpecificConfig(ASC, 2, c);
  Bytes out;
  for (int i = 0; i < count; i++) {
    Bytes s = zero ? zeros(200) : samplePayload(i);
    uint8_t h[7];
    makeAdtsHeader(c, s.size(), h);
    out.insert(out.end(), h, h + 7);
    put(out, s);
  }
  return out;
}

static uint32_t crc32Mpeg(const uint8_t *d, size_t n) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < n; i++) {
    crc ^= (uint32_t) d[i] << 24;
    for (int k = 0; k < 8; k++)
      crc = crc & 0x80000000 ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
  }
  return crc;
}

static void tsPacket(Bytes &out, int pid, bool start, const uint8_t *pl, size_t n, int &cc) {
  out.push_back(0x47);
  out.push_back((start ? 0x40 : 0) | (pid >> 8));
  out.push_back(pid & 0xFF);
  if (n >= 184) {
    out.push_back(0x10 | (cc++ & 15));
    out.insert(out.end(), pl, pl + 184);
    return;
  }
  out.push_back(0x30 | (cc++ & 15));
  const size_t adapt = 183 - n;
  out.push_back(adapt);
  if (adapt > 0) {
    out.push_back(0);
    out.insert(out.end(), adapt - 1, 0xFF);
  }
  out.insert(out.end(), pl, pl + n);
}

static Bytes tsSection(Bytes s) {
  uint32_t crc = crc32Mpeg(s.data(), s.size());
  be32(s, crc);
  Bytes pl = {0};
  put(pl, s);
  return pl;
}

static Bytes tsStream(const Bytes &es, int streamType) {
  Bytes out;
  int cc0 = 0, cc1 = 0, cc2 = 0;
  Bytes pat = {0x00, 0xB0, 13, 0x00, 0x01, 0xC1, 0, 0, 0x00, 0x01, 0xE1, 0x00};
  Bytes pmt = {0x02, 0xB0, 18, 0x00, 0x01, 0xC1, 0, 0, 0xE1, 0x01, 0xF0, 0x00, (uint8_t) streamType, 0xE1, 0x01, 0xF0, 0x00};
  Bytes a = tsSection(pat), b = tsSection(pmt);
  tsPacket(out, 0, true, a.data(), a.size(), cc0);
  tsPacket(out, 0x100, true, b.data(), b.size(), cc1);
  // two PES packets
  size_t half = es.size() / 2;
  for (int p = 0; p < 2; p++) {
    Bytes pes = {0, 0, 1, 0xC0, 0, 0, 0x80, 0x80, 5, 0x21, 0, 1, 0, 1};
    pes.insert(pes.end(), es.begin() + (p ? half : 0), p ? es.end() : es.begin() + half);
    for (size_t at = 0; at < pes.size(); at += 184)
      tsPacket(out, 0x101, at == 0, pes.data() + at, std::min((size_t) 184, pes.size() - at), cc2);
  }
  return out;
}

static Bytes esds() {
  Bytes e = zeros(4);
  Bytes dec = {0x40, 0x15, 0, 0, 0, 0, 1, 0xF4, 0, 0, 1, 0xF4, 0, 0x05, 2, ASC[0], ASC[1]};
  Bytes es = {0x00, 0x01, 0x00, 0x04, (uint8_t) (dec.size())};
  put(es, dec);
  es.push_back(0x06); es.push_back(1); es.push_back(2);
  e.push_back(0x03);
  e.push_back(es.size());
  put(e, es);
  return box("esds", e);
}

static Bytes trak(const std::vector<Bytes> &samples, uint32_t chunkOffset, const Bytes *stscIn = nullptr,
                  const Bytes *stcoIn = nullptr) {
  Bytes tkhd = zeros(84);
  tkhd[15] = 1; // track 1
  Bytes hdlr = zeros(8);
  put(hdlr, "soun");
  put(hdlr, zeros(13));
  Bytes mp4a = zeros(6);
  be16(mp4a, 1); be16(mp4a, 0); be16(mp4a, 0); be32(mp4a, 0);
  be16(mp4a, 2); be16(mp4a, 16); be16(mp4a, 0); be16(mp4a, 0); be32(mp4a, 44100u << 16);
  put(mp4a, esds());
  Bytes stsd = zeros(4);
  be32(stsd, 1);
  put(stsd, box("mp4a", mp4a));
  Bytes stsz = zeros(4), stsc = zeros(4), stco = zeros(4);
  be32(stsz, 0); be32(stsz, samples.size());
  for (const Bytes &s : samples)
    be32(stsz, s.size());
  be32(stsc, 1); be32(stsc, 1); be32(stsc, samples.size()); be32(stsc, 1);
  be32(stco, 1); be32(stco, chunkOffset);
  if (stscIn)
    stsc = *stscIn;
  if (stcoIn)
    stco = *stcoIn;
  Bytes stbl = box("stsd", stsd);
  put(stbl, box("stts", zeros(8)));
  put(stbl, box("stsc", stsc));
  put(stbl, box("stsz", stsz));
  put(stbl, box("stco", stco));
  Bytes mdia = box("mdhd", zeros(24));
  put(mdia, box("hdlr", hdlr));
  put(mdia, box("minf", box("stbl", stbl)));
  Bytes t = box("tkhd", tkhd);
  put(t, box("mdia", mdia));
  return box("trak", t);
}

static Bytes ftyp() { Bytes f; put(f, "M4A "); be32(f, 0); put(f, "isomM4A "); return box("ftyp", f); }
static Bytes mdat(const std::vector<Bytes> &samples) {
  Bytes m;
  for (const Bytes &s : samples)
    put(m, s);
  return box("mdat", m);
}

static Bytes progressiveMp4(const std::vector<Bytes> &samples, bool indexAtEnd) {
  Bytes f = ftyp();
  Bytes mv = box("mvhd", zeros(100));
  Bytes probe = mv;
  put(probe, trak(samples, 0));
  const uint32_t moovSize = 8 + probe.size();
  const uint32_t offset = indexAtEnd ? f.size() + 8 : f.size() + moovSize + 8;
  put(mv, trak(samples, offset));
  Bytes moov = box("moov", mv);
  Bytes out = f;
  if (indexAtEnd) {
    put(out, mdat(samples));
    put(out, moov);
  }
  else {
    put(out, moov);
    put(out, mdat(samples));
  }
  return out;
}

static Bytes fmp4Init() {
  Bytes mv = box("mvhd", zeros(100));
  put(mv, trak({}, 0));
  Bytes trex = zeros(4);
  be32(trex, 1); be32(trex, 1); be32(trex, 1024); be32(trex, 0); be32(trex, 0);
  put(mv, box("mvex", box("trex", trex)));
  Bytes out = ftyp();
  put(out, box("moov", mv));
  return out;
}

static Bytes fmp4Segment(const std::vector<Bytes> &samples, uint32_t seq) {
  Bytes moof;
  for (int pass = 0; pass < 2; pass++) {
    Bytes mfhd = zeros(4);
    be32(mfhd, seq);
    Bytes tfhd;
    be32(tfhd, 0x020000); be32(tfhd, 1);
    Bytes tfdt;
    be32(tfdt, 0x01000000); be32(tfdt, 0); be32(tfdt, seq * 1024);
    Bytes trun;
    be32(trun, 0x000201); be32(trun, samples.size()); be32(trun, moof.size() + 8);
    for (const Bytes &s : samples)
      be32(trun, s.size());
    Bytes traf = box("tfhd", tfhd);
    put(traf, box("tfdt", tfdt));
    put(traf, box("trun", trun));
    Bytes m = box("mfhd", mfhd);
    put(m, box("traf", traf));
    moof = box("moof", m);
  }
  Bytes out = moof;
  put(out, mdat(samples));
  return out;
}

static Bytes withAdts(const std::vector<Bytes> &samples) {
  AacConfig c;
  parseAudioSpecificConfig(ASC, 2, c);
  Bytes out;
  for (const Bytes &s : samples) {
    uint8_t h[7];
    makeAdtsHeader(c, s.size(), h);
    out.insert(out.end(), h, h + 7);
    put(out, s);
  }
  return out;
}

static uint32_t oggCrc(const uint8_t *d, size_t n) {
  uint32_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    crc ^= (uint32_t) d[i] << 24;
    for (int k = 0; k < 8; k++)
      crc = crc & 0x80000000 ? (crc << 1) ^ 0x04C11DB7 : crc << 1;
  }
  return crc;
}

// the packets cut into pages of at most maxSegments lacing values
static Bytes oggStream(uint32_t serial, const std::vector<Bytes> &packets, size_t maxSegments) {
  std::vector<uint8_t> lacing;
  std::vector<size_t> owner;
  for (size_t p = 0; p < packets.size(); p++) {
    size_t len = packets[p].size();
    for (; len >= 255; len -= 255) { lacing.push_back(255); owner.push_back(p); }
    lacing.push_back(len);
    owner.push_back(p);
  }
  Bytes body;
  for (const Bytes &p : packets)
    put(body, p);
  Bytes out;
  size_t at = 0, bodyAt = 0;
  uint32_t seq = 0;
  bool continued = false;
  while (at < lacing.size()) {
    size_t count = std::min(maxSegments, lacing.size() - at);
    Bytes page;
    put(page, "OggS");
    page.push_back(0);
    page.push_back((continued ? 1 : 0) | (seq == 0 ? 2 : 0) | (at + count == lacing.size() ? 4 : 0));
    put(page, zeros(8));
    le32(page, serial);
    le32(page, seq++);
    le32(page, 0);
    page.push_back(count);
    size_t bytes = 0;
    for (size_t i = 0; i < count; i++) {
      page.push_back(lacing[at + i]);
      bytes += lacing[at + i];
    }
    page.insert(page.end(), body.begin() + bodyAt, body.begin() + bodyAt + bytes);
    uint32_t crc = oggCrc(page.data(), page.size());
    page[22] = crc; page[23] = crc >> 8; page[24] = crc >> 16; page[25] = crc >> 24;
    continued = lacing[at + count - 1] == 255;
    at += count;
    bodyAt += bytes;
    put(out, page);
  }
  return out;
}

// pages read one by one, as the module does, with a resync on "OggS" after a bad one
static void readOgg(const uint8_t *d, size_t n, OggPackets &op, std::vector<OggPackets::Packet> &all) {
  size_t pos = 0;
  int guard = 0;
  while (pos < n && guard++ < 100000) {
    OggPage page;
    size_t len = 0;
    ParseResult r = readOggPage(d + pos, n - pos, page, len);
    if (r == ParseResult::NeedMore)
      break;
    if (r == ParseResult::Bad) {
      size_t next = pos + 1;
      while (next + 4 <= n && memcmp(d + next, "OggS", 4) != 0)
        next++;
      pos = next + 4 <= n ? next : n;
      continue;
    }
    CHECK(len > 0 && len <= n - pos, "Ogg page length %zu of %zu", len, n - pos);
    if (len == 0 || len > n - pos)
      break;
    std::vector<OggPackets::Packet> out;
    op.add(page, out);
    for (auto &p : out)
      all.push_back(std::move(p));
    pos += len;
  }
  CHECK(guard < 100000, "Ogg reading does not end");
}

static Bytes streamInfo(bool last, uint32_t maxFrame) {
  Bytes b = {(uint8_t) (last ? 0x80 : 0x00), 0, 0, 34};
  be16(b, 4096); be16(b, 4096);
  b.push_back(0); b.push_back(0); b.push_back(16);
  b.push_back(maxFrame >> 16); b.push_back(maxFrame >> 8); b.push_back(maxFrame);
  // 44100 Hz (20 bits), 2 channels (3 bits: 1), 16 bits (5 bits: 15), 36 bits of total samples
  uint64_t v = ((uint64_t) 44100 << 44) | ((uint64_t) 1 << 41) | ((uint64_t) 15 << 36) | 1000000;
  for (int i = 7; i >= 0; i--)
    b.push_back(v >> (i * 8));
  put(b, zeros(16));
  return b;
}

static Bytes wavHeader(int format, int channels, int rate, int bits, uint32_t dataBytes, bool extensible) {
  Bytes fmt;
  le16(fmt, extensible ? 0xFFFE : format);
  le16(fmt, channels);
  le32(fmt, rate);
  le32(fmt, rate * channels * bits / 8);
  le16(fmt, channels * bits / 8);
  le16(fmt, bits);
  if (extensible) {
    le16(fmt, 22); le16(fmt, bits); le32(fmt, 3);
    le16(fmt, format);
    const uint8_t guid[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
    fmt.insert(fmt.end(), guid, guid + 14);
  }
  Bytes w;
  put(w, "RIFF");
  le32(w, dataBytes == 0xFFFFFFFF ? 0xFFFFFFFF : 4 + 8 + fmt.size() + 8 + 6 + 8 + dataBytes);
  put(w, "WAVE");
  put(w, "fmt ");
  le32(w, fmt.size());
  put(w, fmt);
  put(w, "LIST");
  le32(w, 5);
  put(w, "INFOx");
  w.push_back(0); // pad byte of the odd chunk
  put(w, "data");
  le32(w, dataBytes);
  return w;
}

// ---- tests
static void testText() {
  CHECK(urlExtension("http://a.b/c/D.M3U8?x=1.mp3") == ".m3u8", "%s", urlExtension("http://a.b/c/D.M3U8?x=1.mp3").c_str());
  CHECK(urlExtension("http://a.b.c/") == "", "dot in the host");
  CHECK(urlExtension("http://a.b.c") == "", "dot in the host, no path");
  const std::string base = "http://h.org/live/x/index.m3u8?token=1";
  CHECK(resolveUrl(base, "seg1.ts") == "http://h.org/live/x/seg1.ts", "%s", resolveUrl(base, "seg1.ts").c_str());
  CHECK(resolveUrl(base, "/abs.ts") == "http://h.org/abs.ts", "%s", resolveUrl(base, "/abs.ts").c_str());
  CHECK(resolveUrl(base, "../up/s.aac?a=b") == "http://h.org/live/up/s.aac?a=b", "%s", resolveUrl(base, "../up/s.aac?a=b").c_str());
  CHECK(resolveUrl(base, "//cdn.net/s.ts") == "http://cdn.net/s.ts", "%s", resolveUrl(base, "//cdn.net/s.ts").c_str());
  CHECK(resolveUrl(base, "https://o.net/s") == "https://o.net/s", "absolute");
  CHECK(resolveUrl("http://h.org", "a.ts") == "http://h.org/a.ts", "%s", resolveUrl("http://h.org", "a.ts").c_str());
  CHECK(resolveUrl(base, "../../../../../x.ts") == "http://h.org/x.ts", "%s", resolveUrl(base, "../../../../../x.ts").c_str());
  for (int k = 0; k < 3000; k++) {
    std::string a, b;
    const char *alphabet = "/.?#:ab%@";
    for (int i = rnd() % 40; i > 0; i--) a += alphabet[rnd() % 9];
    for (int i = rnd() % 40; i > 0; i--) b += alphabet[rnd() % 9];
    if (rnd() % 2) a = "http://" + a;
    resolveUrl(a, b);
    urlExtension(a);
  }
}

static void testId3AndAdts() {
  Bytes id3 = {'I', 'D', '3', 4, 0, 0, 0, 0, 1, 0}; // 128 bytes of tag
  put(id3, zeros(128));
  CHECK(id3Length(id3.data(), id3.size()) == 138, "ID3 length %zu", id3Length(id3.data(), id3.size()));
  Bytes bad = {'I', 'D', '3', 4, 0, 0, 0x80, 0, 1, 0};
  CHECK(id3Length(bad.data(), bad.size()) == 0, "ID3 size with a high bit");
  hostile(id3, [](const uint8_t *d, size_t n) { size_t l = id3Length(d, n); CHECK(l == 0 || l >= 10, "ID3 %zu", l); });

  AacConfig c;
  CHECK(parseAudioSpecificConfig(ASC, 2, c) && c.objectType == 2 && c.rateIndex == 4 && c.channelConfig == 2 && !c.sbr,
        "LC ASC: %d %d %d", c.objectType, c.rateIndex, c.channelConfig);
  const uint8_t he[3] = {0x2B, 0x92, 0x08};
  AacConfig h;
  CHECK(parseAudioSpecificConfig(he, 3, h) && h.objectType == 2 && h.rateIndex == 7 && h.sbr && h.channelConfig == 2,
        "HE ASC: %d %d %d %d", h.objectType, h.rateIndex, h.channelConfig, (int) h.sbr);
  uint8_t hdr[7];
  CHECK(makeAdtsHeader(c, 300, hdr) && isAdtsSync(hdr) && adtsFrameLength(hdr) == 307, "ADTS header");
  CHECK(!makeAdtsHeader(c, 9000, hdr), "an ADTS frame over 8191 bytes");
  for (int k = 0; k < 5000; k++) {
    uint8_t r[6];
    for (uint8_t &b : r) b = rnd();
    size_t n = rnd() % 7;
    Guarded g(r, n);
    AacConfig x;
    if (parseAudioSpecificConfig(g.p, n, x))
      CHECK(x.rateIndex < 16 && x.channelConfig < 16, "ASC out of range");
  }
}

// An ID3v2.4 tag of `body` random bytes (a cover art), with its footer if asked
static Bytes id3Tag(size_t body, bool footer) {
  Bytes t = {'I', 'D', '3', 4, 0, (uint8_t)(footer ? 0x10 : 0), (uint8_t)((body >> 21) & 0x7F),
             (uint8_t)((body >> 14) & 0x7F), (uint8_t)((body >> 7) & 0x7F), (uint8_t)(body & 0x7F)};
  for (size_t i = 0; i < body; i++)
    t.push_back(rnd());
  if (footer)
    put(t, Bytes{'3', 'D', 'I', 4, 0, 0x10, t[6], t[7], t[8], t[9]});
  return t;
}

// An ID3v1 tag, the 128 bytes a song from an MP3 file ends with
static Bytes id3v1Tag() {
  Bytes t = {'T', 'A', 'G'};
  for (int i = 3; i < 128; i++)
    t.push_back(rnd());
  return t;
}

// MPEG-1 Layer III frames, 128 kb/s at 44.1 kHz: 417 bytes each, silent (side info at 0) and each one different
static const size_t MP3_FRAME = 417;
static Bytes mp3Frames(int count) {
  Bytes m;
  for (int k = 0; k < count; k++) {
    put(m, Bytes{0xFF, 0xFB, 0x90, 0x00});
    put(m, zeros(32));
    for (size_t i = 36; i < MP3_FRAME; i++)
      m.push_back((uint8_t)(k + i) & 0x7F);
  }
  return m;
}

// antN's intake as ANTN.cpp does it, Rack left out: writeStreamCallback, detect, decodeMp3 with minimp3. The bytes
// minimp3 skips, or reads without a frame coming out, count as garbage.
struct Mp3Intake {
  Id3Drop id3;
  mp3dec_t mp3d;
  Bytes pending, decoded;
  size_t pos = 0, received = 0, held = 0, garbage = 0;
  bool decided = false, overLimit = false;
  Mp3Intake() { mp3dec_init(&mp3d); }
  void arrive(const uint8_t *d, size_t n) {
    received += n;
    size_t k = id3.arriving(n);
    pending.insert(pending.end(), d + k, d + n);
    if (!decided && pending.size() - pos >= 4096) {
      pos += id3.atFront(pending.data() + pos, pending.size() - pos);
      decided = pending.size() - pos >= 4096; // then sniffs the audio after the tags
    }
    if (decided)
      decode(false);
    if (pos == pending.size()) {
      pending.clear();
      pos = 0;
    }
    held = std::max(held, pending.size());
    // the limit on bytes that do not decode (NOT_SUPPORTED_BYTES)
    size_t counted = received - std::min(received, id3.dropped);
    if (decoded.empty() && counted > 512 * 1024)
      overLimit = true;
  }
  void decode(bool flush) {
    mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    mp3dec_frame_info_t info;
    while (pending.size() - pos >= (flush ? 1 : 16384)) {
      size_t k = id3.atFront(pending.data() + pos, pending.size() - pos);
      if (k == 0)
        k = id3.v1AtFront(pending.data() + pos, pending.size() - pos);
      if (k) {
        pos += k;
        continue;
      }
      size_t span = mp3Span(pending.data() + pos, pending.size() - pos);
      int samples = mp3dec_decode_frame(&mp3d, pending.data() + pos, (int)span, pcm, &info);
      if (info.frame_bytes == 0)
        break;
      if (samples > 0) {
        garbage += info.frame_offset;
        decoded.insert(decoded.end(), pending.begin() + pos + info.frame_offset, pending.begin() + pos + info.frame_bytes);
      } else
        garbage += info.frame_bytes;
      pos += info.frame_bytes;
    }
  }
};

// F-1954: an MP3 after an ID3v2 tag of 600 KB and of 2 MB, as curl hands it in pieces. The tag is dropped as it
// arrives: never kept, not counted against the 512 KB limit, and every MP3 byte, nothing else, reaches the decoder.
// Also two tags in a row, a footer, and a tag between two songs, where the last frame before it comes out too and
// minimp3 never searches inside the tag (F-2014), behind an ID3v1 tag or a song shorter than minimp3's 10-frame sync.
static void testId3Drop() {
  struct Case { std::vector<Bytes> parts; const char *name; };
  const Bytes a = mp3Frames(60), b = mp3Frames(45);
  Case cases[] = {
    {{id3Tag(600 * 1024, false), a}, "600 KB tag"},
    {{id3Tag(2 * 1024 * 1024, false), a}, "2 MB tag"},
    {{id3Tag(600 * 1024, true), a}, "600 KB tag with a footer"},
    {{id3Tag(300, false), id3Tag(2 * 1024 * 1024, false), a}, "two tags in a row"},
    {{a, id3Tag(600 * 1024, false), b}, "600 KB tag between two songs"},
    {{a, id3Tag(300, false), b}, "300-byte tag between two songs"},
    {{a, id3v1Tag(), id3Tag(600 * 1024, false), b}, "ID3v1 and 600 KB tags between two songs"},
    {{mp3Frames(5), id3Tag(300, false), b}, "a 5-frame song, then a tag"},
    {{id3Tag(300, false), mp3Frames(1), id3Tag(300, false), b}, "a 1-frame song between two tags"},
  };
  for (const Case &k : cases) {
    Bytes stream, audio, tags;
    for (const Bytes &p : k.parts) {
      put(stream, p);
      put(p[0] == 'I' || p[0] == 'T' ? tags : audio, p);
    }
    for (size_t piece : {(size_t) 16384, (size_t) 1500, (size_t) 7}) { // 7: a tag header cut in two
      Mp3Intake in;
      for (size_t at = 0; at < stream.size(); at += piece)
        in.arrive(stream.data() + at, std::min(piece, stream.size() - at));
      in.decode(true);
      CHECK(!in.overLimit, "%s in %zu-byte pieces: the tag counted as undecodable audio", k.name, piece);
      CHECK(in.held <= 64 * 1024, "%s in %zu-byte pieces: %zu bytes held", k.name, piece, in.held);
      CHECK(in.garbage == 0, "%s in %zu-byte pieces: %zu bytes of the tag reached the decoder", k.name, piece, in.garbage);
      CHECK(in.decoded == audio, "%s in %zu-byte pieces: %zu of %zu MP3 bytes decoded", k.name, piece, in.decoded.size(),
            audio.size());
      CHECK(in.id3.dropped == tags.size(), "%s in %zu-byte pieces: %zu of %zu tag bytes dropped", k.name, piece,
            in.id3.dropped, tags.size());
    }
  }
  // mp3Span's frame length is minimp3's, on every header minimp3 takes
  int lengths = 0;
  for (int b1 = 0xE0; b1 <= 0xFF; b1++)
    for (int b2 = 0; b2 <= 0xFF; b2++) {
      const uint8_t h[4] = {0xFF, (uint8_t) b1, (uint8_t) b2, 0};
      if (!hdr_valid(h) || HDR_GET_BITRATE(h) == 0)
        continue;
      size_t want = hdr_frame_bytes(h, 0) + hdr_padding(h);
      CHECK(mpegFrameLength(h) == want, "frame length %zu for FF %02X %02X, minimp3 %zu", mpegFrameLength(h), b1, b2, want);
      lengths++;
    }
  CHECK(lengths > 1000, "%d headers checked", lengths);
  Bytes cut = mp3Frames(3);
  put(cut, id3Tag(20, false));
  CHECK(mp3Span(cut.data(), cut.size()) == 3 * MP3_FRAME, "span 3 frames before a tag: %zu",
        mp3Span(cut.data(), cut.size()));
  CHECK(mp3Span(cut.data() + 2 * MP3_FRAME, cut.size() - 2 * MP3_FRAME) == MP3_FRAME, "span before a tag");
  Bytes eleven = mp3Frames(11);
  put(eleven, id3Tag(20, false));
  CHECK(mp3Span(eleven.data(), eleven.size()) == eleven.size(), "span 11 frames before a tag: %zu",
        mp3Span(eleven.data(), eleven.size()));
  hostile(cut, [](const uint8_t *d, size_t n) { CHECK(mp3Span(d, n) <= n, "span past the end"); });
  // the sniffer looks past every tag in front
  Bytes two = id3Tag(100, false);
  put(two, id3Tag(50, true));
  put(two, adtsFrames(6, true));
  CHECK(sniffAudio(two.data(), two.size(), false) == Container::Adts, "ADTS behind two tags sniffed as %s",
        containerName(sniffAudio(two.data(), two.size(), false)));
  CHECK(sniffAudio(two.data(), 140, false) == Container::NeedMore, "a second tag cut short");
  hostile(two, [](const uint8_t *d, size_t n) {
    Id3Drop x;
    size_t k = x.atFront(d, n);
    CHECK(k <= n, "dropped %zu of %zu", k, n);
    CHECK(x.arriving(n) <= n, "arriving");
  });
}

static void testSniff() {
  struct { Bytes data; Container want; const char *name; } cases[] = {
    {adtsFrames(6, true), Container::Adts, "ADTS"},
    {tsStream(adtsFrames(6, false), 0x0F), Container::Ts, "TS"},
    {progressiveMp4({samplePayload(0)}, false), Container::Mp4, "MP4"},
    {wavHeader(1, 2, 44100, 16, 1000, false), Container::Wav, "WAV"},
    {oggStream(1, {Bytes(40, 1)}, 10), Container::Ogg, "Ogg"},
  };
  for (auto &k : cases) {
    Container got = sniffAudio(k.data.data(), k.data.size(), false);
    CHECK(got == k.want, "%s sniffed as %s", k.name, containerName(got));
    Bytes tagged = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 20};
    put(tagged, zeros(20));
    put(tagged, k.data);
    got = sniffAudio(tagged.data(), tagged.size(), false);
    CHECK(got == k.want, "%s behind ID3 sniffed as %s", k.name, containerName(got));
    hostile(k.data, [](const uint8_t *d, size_t n) { sniffAudio(d, n, false); sniffAudio(d, n, true); });
  }
  Bytes flac;
  put(flac, "fLaC");
  put(flac, streamInfo(true, 0));
  CHECK(sniffAudio(flac.data(), flac.size(), false) == Container::Flac, "FLAC");
  CHECK(sniffAudio(flac.data(), 3, false) == Container::NeedMore, "3 bytes");
  CHECK(sniffAudio(flac.data(), 3, true) == Container::Unknown, "3 bytes, final");
  CHECK(containerFromType("audio/flac") == Container::Flac && containerFromType("audio/mp4") == Container::Mp4
        && containerFromType("video/mp2t") == Container::Ts && containerFromType("audio/opus") == Container::Ogg
        && containerFromType("audio/wav") == Container::Wav && containerFromType("audio/aacp") == Container::Adts,
        "content types");
}

static void testTs() {
  const Bytes es = adtsFrames(40, false);
  const Bytes ts = tsStream(es, 0x0F);
  TsDemuxer d;
  Bytes out;
  CHECK(d.push(ts.data(), ts.size(), out), "TS: %s", d.error().c_str());
  CHECK(out == es && d.codec() == TsDemuxer::Codec::Adts, "TS gives back its ADTS (%zu of %zu bytes)", out.size(), es.size());
  // in small pieces, behind some garbage
  d.reset();
  out.clear();
  Bytes noisy = {1, 2, 0x47, 3};
  put(noisy, ts);
  for (size_t at = 0; at < noisy.size();) {
    size_t n = std::min(noisy.size() - at, (size_t) (1 + rnd() % 300));
    d.push(noisy.data() + at, n, out);
    at += n;
  }
  CHECK(out == es, "TS in pieces (%zu of %zu bytes)", out.size(), es.size());
  // a first piece of less than two packets, with a false sync byte in front: not taken for a packet (it lost the PAT)
  for (size_t first : {(size_t) 190, (size_t) 250, (size_t) 377}) {
    d.reset();
    out.clear();
    d.push(noisy.data(), first, out);
    d.push(noisy.data() + first, noisy.size() - first, out);
    CHECK(out == es, "TS after a %zu-byte first piece (%zu of %zu bytes)", first, out.size(), es.size());
  }
  // MP3 in TS, then a codec we do not play
  d.reset();
  out.clear();
  Bytes mp3ts = tsStream(Bytes(500, 0x55), 0x03);
  CHECK(d.push(mp3ts.data(), mp3ts.size(), out) && d.codec() == TsDemuxer::Codec::Mpeg, "MP3 in TS");
  d.reset();
  out.clear();
  Bytes ac3 = tsStream(Bytes(500, 0x55), 0x81);
  d.push(ac3.data(), ac3.size(), out);
  CHECK(out.empty(), "AC-3 in TS gives no audio");
  // no PAT at all: it ends with an error, not by waiting forever
  d.reset();
  out.clear();
  Bytes video;
  int cc = 0;
  Bytes junk(184, 0x11);
  for (int i = 0; i < 5000; i++)
    tsPacket(video, 0x200, false, junk.data(), junk.size(), cc);
  CHECK(!d.push(video.data(), video.size(), out) && !d.error().empty(), "TS without audio ends");
  hostile(ts, [](const uint8_t *p, size_t n) {
    TsDemuxer t;
    Bytes o;
    t.push(p, n, o);
    CHECK(o.size() <= n, "TS gives more than it got");
  });
}

static void testMp4() {
  std::vector<Bytes> samples;
  for (int i = 0; i < 30; i++)
    samples.push_back(samplePayload(i));
  const Bytes want = withAdts(samples);
  for (bool atEnd : {false, true}) {
    const Bytes file = progressiveMp4(samples, atEnd);
    Mp4Demuxer d;
    Bytes out;
    CHECK(d.push(file.data(), file.size(), out), "MP4: %s", d.error().c_str());
    CHECK(out == want && d.codec() == Mp4Demuxer::Codec::Aac, "MP4 (index %s) gives its samples (%zu of %zu bytes)",
          atEnd ? "at the end" : "first", out.size(), want.size());
    d.reset();
    out.clear();
    for (size_t at = 0; at < file.size();) {
      size_t n = std::min(file.size() - at, (size_t) (1 + rnd() % 200));
      CHECK(d.push(file.data() + at, n, out), "MP4 in pieces: %s", d.error().c_str());
      at += n;
    }
    CHECK(out == want, "MP4 in pieces (%zu of %zu bytes)", out.size(), want.size());
    hostile(file, [](const uint8_t *p, size_t n) {
      Mp4Demuxer m;
      Bytes o;
      m.push(p, n, o);
      CHECK(o.size() <= 8 * n, "MP4 gives more than it got");
    });
  }
  // fragmented: an init section, then segments
  const Bytes init = fmp4Init();
  std::vector<Bytes> s1(samples.begin(), samples.begin() + 12), s2(samples.begin() + 12, samples.end());
  const Bytes seg1 = fmp4Segment(s1, 1), seg2 = fmp4Segment(s2, 2);
  Mp4Demuxer d;
  Bytes out;
  CHECK(d.push(init.data(), init.size(), out), "fMP4 init: %s", d.error().c_str());
  d.newSegment();
  CHECK(d.push(seg1.data(), seg1.size(), out), "fMP4 segment: %s", d.error().c_str());
  d.newSegment();
  for (size_t at = 0; at < seg2.size(); at += 50)
    d.push(seg2.data() + at, std::min((size_t) 50, seg2.size() - at), out);
  CHECK(out == want, "fMP4 gives its samples (%zu of %zu bytes)", out.size(), want.size());
  Mp4Demuxer lone;
  out.clear();
  CHECK(!lone.push(seg1.data(), seg1.size(), out) && out.empty(), "a segment without its init section");
  Bytes initSeg = init;
  put(initSeg, seg1);
  hostile(initSeg, [](const uint8_t *p, size_t n) {
    Mp4Demuxer m;
    Bytes o;
    m.push(p, n, o);
    m.newSegment();
    m.push(p, n, o);
    CHECK(o.size() <= 16 * n, "fMP4 gives more than it got");
  });
  // oversized boxes end with an error, not a 4 GB wait
  Bytes huge;
  be32(huge, 0xFFFFFFF0);
  put(huge, "moov");
  put(huge, zeros(64));
  Mp4Demuxer h;
  out.clear();
  CHECK(!h.push(huge.data(), huge.size(), out), "a 4 GB moov is refused");
  // tables that would walk billions of empty entries end at once
  const auto t0 = std::chrono::steady_clock::now();
  {
    const uint32_t chunks = 100000;
    Bytes stsc = zeros(4), stco = zeros(4);
    be32(stsc, chunks);
    for (uint32_t r = 0; r < chunks; r++) { // first chunks 1, 100000, 1, 100000... with no sample in each
      be32(stsc, r % 2 ? chunks : 1); be32(stsc, 0); be32(stsc, 1);
    }
    be32(stco, chunks);
    for (uint32_t c = 0; c < chunks; c++)
      be32(stco, 0);
    Bytes mv = box("mvhd", zeros(100));
    put(mv, trak({samplePayload(0)}, 0, &stsc, &stco));
    Bytes file = ftyp();
    put(file, box("moov", mv));
    Mp4Demuxer m;
    Bytes o;
    m.push(file.data(), file.size(), o);
  }
  {
    Bytes m = box("mfhd", zeros(8));
    Bytes traf;
    for (int k = 0; k < 65536; k++) { // runs of 2^21 samples with no field each
      Bytes trun = zeros(4);
      be32(trun, 1u << 21);
      put(traf, box("trun", trun));
    }
    put(m, box("traf", traf));
    const Bytes moof = box("moof", m);
    Mp4Demuxer f;
    Bytes o;
    f.push(init.data(), init.size(), o);
    f.newSegment();
    f.push(moof.data(), moof.size(), o);
  }
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  CHECK(took < 2.0, "hostile MP4 tables take %.1f s", took);
}

static void testOgg() {
  std::vector<Bytes> packets;
  for (size_t len : {30, 19, 255, 510, 0, 1000, 70000, 3})
    packets.push_back(Bytes(len, (uint8_t) len));
  const Bytes stream = oggStream(7, packets, 10);
  OggPackets op;
  std::vector<OggPackets::Packet> got;
  readOgg(stream.data(), stream.size(), op, got);
  size_t same = 0;
  for (size_t i = 0; i < got.size() && i < packets.size(); i++)
    same += got[i].data == packets[i];
  CHECK(got.size() == packets.size() && same == packets.size() && got[0].first, "Ogg packets: %zu of %zu, %zu same",
        got.size(), packets.size(), same);
  // a chained stream: the next logical stream starts again
  Bytes chain = stream;
  put(chain, oggStream(8, {Bytes(50, 9), Bytes(60, 9)}, 10));
  op.reset();
  got.clear();
  readOgg(chain.data(), chain.size(), op, got);
  CHECK(got.size() == packets.size() + 2 && got[packets.size()].first, "chained Ogg: %zu packets", got.size());
  // a packet over the limit is dropped, the next ones come
  OggPackets small(1000);
  got.clear();
  readOgg(stream.data(), stream.size(), small, got);
  CHECK(got.size() == packets.size() - 1, "Ogg packet over the limit dropped: %zu", got.size());
  // a bad CRC
  Bytes broken = stream;
  broken[30] ^= 1;
  OggPage page;
  size_t len;
  CHECK(readOggPage(broken.data(), broken.size(), page, len) == ParseResult::Bad, "Ogg page with a bad CRC");
  hostile(stream, [](const uint8_t *p, size_t n) {
    OggPackets o;
    std::vector<OggPackets::Packet> all;
    readOgg(p, n, o, all);
  });
}

static void testFlac() {
  Bytes f;
  put(f, "fLaC");
  put(f, streamInfo(false, 12000));
  Bytes pad = {0x81, 0, 0, 100};
  put(f, pad);
  put(f, zeros(100));
  size_t audio = 0, maxFrame = 0;
  std::string why;
  CHECK(parseFlacMetadata(f.data(), f.size(), audio, maxFrame, why) == ParseResult::Ok && audio == 146 && maxFrame >= 12000,
        "FLAC metadata: %zu %zu", audio, maxFrame);
  for (size_t n = 0; n < f.size(); n++) {
    Guarded g(f.data(), n);
    CHECK(parseFlacMetadata(g.p, n, audio, maxFrame, why) != ParseResult::Ok, "FLAC metadata cut at %zu", n);
  }
  Bytes notFlac = f;
  notFlac[3] = 'X';
  CHECK(parseFlacMetadata(notFlac.data(), notFlac.size(), audio, maxFrame, why) == ParseResult::Bad, "not FLAC");
  hostile(f, [](const uint8_t *p, size_t n) {
    size_t a = 0, m = 0;
    std::string w;
    if (parseFlacMetadata(p, n, a, m, w) == ParseResult::Ok)
      CHECK(a <= n, "FLAC audio offset %zu past %zu", a, n);
  });
  // Ogg FLAC's first packet
  Bytes og = {0x7F, 'F', 'L', 'A', 'C', 1, 0, 0, 1};
  put(og, "fLaC");
  put(og, streamInfo(false, 9000));
  Bytes head;
  CHECK(flacFromOggHead(og.data(), og.size(), head) && head.size() == 42
        && parseFlacMetadata(head.data(), head.size(), audio, maxFrame, why) == ParseResult::Ok && audio == 42,
        "Ogg FLAC header: %zu bytes", head.size());
  hostile(og, [](const uint8_t *p, size_t n) {
    Bytes h;
    if (flacFromOggHead(p, n, h)) {
      size_t a = 0, m = 0;
      std::string w;
      CHECK(parseFlacMetadata(h.data(), h.size(), a, m, w) != ParseResult::Bad, "Ogg FLAC header gives a bad header");
    }
  });
}

static void testOpusHead() {
  Bytes h;
  put(h, "OpusHead");
  h.push_back(1); h.push_back(2); le16(h, 312); le32(h, 48000); le16(h, 0xFF00); h.push_back(0);
  OpusHead o;
  CHECK(parseOpusHead(h.data(), h.size(), o) && o.channels == 2 && o.preSkip == 312 && o.gainQ8 == -256 && o.streams == 1
        && o.coupled == 1 && o.mapping[0] == 0 && o.mapping[1] == 1, "OpusHead stereo");
  Bytes s;
  put(s, "OpusHead");
  s.push_back(1); s.push_back(6); le16(s, 0); le32(s, 48000); le16(s, 0); s.push_back(1);
  s.push_back(4); s.push_back(2);
  for (int m : {0, 4, 1, 2, 3, 5}) s.push_back(m);
  CHECK(parseOpusHead(s.data(), s.size(), o) && o.channels == 6 && o.streams == 4 && o.coupled == 2 && o.mapping[1] == 4,
        "OpusHead 5.1");
  Bytes badMap = s;
  badMap[badMap.size() - 1] = 6; // stream index 6 of 6
  CHECK(!parseOpusHead(badMap.data(), badMap.size(), o), "OpusHead mapping past the streams");
  Bytes three = h;
  three[9] = 3;
  CHECK(!parseOpusHead(three.data(), three.size(), o), "OpusHead family 0 with 3 channels");
  Bytes v16 = h;
  v16[8] = 16;
  CHECK(!parseOpusHead(v16.data(), v16.size(), o), "OpusHead version 16");
  hostile(s, [](const uint8_t *p, size_t n) {
    OpusHead x;
    if (parseOpusHead(p, n, x)) {
      CHECK(x.channels >= 1 && x.streams >= 1 && x.coupled <= x.streams && x.streams + x.coupled <= 255, "OpusHead fields");
      for (int i = 0; i < x.channels; i++)
        CHECK(x.mapping[i] == 255 || x.mapping[i] < x.streams + x.coupled, "OpusHead mapping");
    }
  });
}

static void testWav() {
  Bytes w = wavHeader(1, 2, 44100, 16, 400, false);
  WavFormat f;
  size_t off = 0;
  std::string why;
  CHECK(parseWavHeader(w.data(), w.size(), f, off, why) == ParseResult::Ok && off == w.size() && f.channels == 2
        && f.rate == 44100 && f.bits == 16 && f.dataBytes == 400 && !f.isFloat, "WAV header: %s", why.c_str());
  for (size_t n = 0; n < w.size(); n++) {
    Guarded g(w.data(), n);
    CHECK(parseWavHeader(g.p, n, f, off, why) == ParseResult::NeedMore, "WAV header cut at %zu", n);
  }
  Bytes live = wavHeader(1, 1, 48000, 16, 0xFFFFFFFF, false);
  CHECK(parseWavHeader(live.data(), live.size(), f, off, why) == ParseResult::Ok && f.dataBytes == 0, "live WAV: %llu",
        (unsigned long long) f.dataBytes);
  Bytes flt = wavHeader(3, 2, 48000, 32, 800, true);
  CHECK(parseWavHeader(flt.data(), flt.size(), f, off, why) == ParseResult::Ok && f.isFloat && f.bits == 32, "float WAV: %s",
        why.c_str());
  for (Bytes bad : {wavHeader(1, 0, 44100, 16, 4, false), wavHeader(1, 2, 44100, 7, 4, false), wavHeader(0x55, 2, 44100, 16, 4, false),
                    wavHeader(1, 2, 0, 16, 4, false), wavHeader(1, 300, 44100, 16, 4, false)})
    CHECK(parseWavHeader(bad.data(), bad.size(), f, off, why) == ParseResult::Bad, "a WAV we cannot play");
  hostile(w, [](const uint8_t *p, size_t n) {
    WavFormat x;
    size_t o = 0;
    std::string y;
    if (parseWavHeader(p, n, x, o, y) == ParseResult::Ok) {
      CHECK(o <= n && x.channels >= 1 && x.rate > 0 && x.blockAlign > 0, "WAV fields");
      std::vector<float> l(4), r(4);
      size_t frames = std::min((size_t) 4, (n - o) / x.blockAlign);
      wavToFloat(x, p + o, frames, l.data(), r.data());
    }
  });
  // samples
  WavFormat s16;
  Bytes h16 = wavHeader(1, 2, 44100, 16, 8, false);
  parseWavHeader(h16.data(), h16.size(), s16, off, why);
  Bytes pcm;
  le16(pcm, 32767); le16(pcm, 0x8000); le16(pcm, 0); le16(pcm, 16384);
  float l[2], r[2];
  wavToFloat(s16, pcm.data(), 2, l, r);
  CHECK(std::fabs(l[0] - 1.f) < 1e-3f && std::fabs(r[0] + 1.f) < 1e-3f && l[1] == 0.f && std::fabs(r[1] - 0.5f) < 1e-3f,
        "16-bit samples %g %g %g %g", l[0], r[0], l[1], r[1]);
  WavFormat m8;
  Bytes h8 = wavHeader(1, 1, 8000, 8, 2, false);
  parseWavHeader(h8.data(), h8.size(), m8, off, why);
  const uint8_t u8[2] = {128, 255};
  wavToFloat(m8, u8, 2, l, r);
  CHECK(l[0] == 0.f && r[0] == 0.f && l[1] > 0.98f && r[1] == l[1], "8-bit mono samples %g %g", l[1], r[1]);
}

static void testDownmix() {
  for (int vorbis = 0; vorbis < 2; vorbis++)
    for (int ch = 1; ch <= 8; ch++) {
      float l[8], r[8];
      downmixGains(ch, vorbis != 0, l, r);
      float sum = 0.f;
      for (int i = 0; i < 8; i++) {
        CHECK(std::isfinite(l[i]) && std::isfinite(r[i]) && l[i] >= 0.f && r[i] >= 0.f && l[i] <= 1.5f && r[i] <= 1.5f,
              "gain %d of %d channels", i, ch);
        if (i >= ch)
          CHECK(l[i] == 0.f && r[i] == 0.f, "gain of a channel past %d", ch);
        sum += l[i] + r[i];
      }
      CHECK(sum > 0.5f, "%d channels give sound", ch);
      if (ch == 1)
        CHECK(l[0] == r[0] && l[0] > 0.f, "mono to both sides");
      if (ch == 2)
        CHECK(l[0] > 0.f && r[0] == 0.f && l[1] == 0.f && r[1] > 0.f, "stereo stays stereo");
    }
}

static void testHls() {
  const std::string master =
      "#EXTM3U\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,CODECS=\"avc1.64001f,mp4a.40.2\",RESOLUTION=1280x720\nvideo/hi.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=96000,CODECS=\"mp4a.40.5\"\naudio/lo.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=192000,CODECS=\"mp4a.40.2\"\naudio/hi.m3u8\n";
  HlsPlaylist pl;
  std::string why;
  CHECK(parseHls(master, "http://h.org/s/master.m3u8", pl, why) && pl.master && pl.variants.size() == 3, "master: %s",
        why.c_str());
  std::string pick = pickAudio(pl);
  CHECK(pick == "http://h.org/s/audio/hi.m3u8", "audio variant: %s", pick.c_str());
  const std::string withGroup =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"a/en.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=900000,CODECS=\"avc1.4d401e,mp4a.40.2\",AUDIO=\"aud\"\nv.m3u8\n";
  HlsPlaylist pg;
  CHECK(parseHls(withGroup, "https://h.org/x/m.m3u8", pg, why) && pg.master && pg.audio.size() == 1, "rendition: %s", why.c_str());
  pick = pickAudio(pg);
  CHECK(pick == "https://h.org/x/a/en.m3u8", "audio rendition: %s", pick.c_str());
  const std::string media =
      "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:100\n"
      "#EXTINF:6.0,\nseg100.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:6,title\nseg101.aac\n"
      "#EXT-X-BYTERANGE:1000@200\n#EXTINF:5,\nall.aac\n"
      "#EXT-X-BYTERANGE:500\n#EXTINF:5,\nall.aac\n"
      "#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"700@0\"\n#EXTINF:4,\nseg.m4s\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\",IV=0x000102030405060708090A0B0C0D0E0F\n#EXTINF:4,\nenc.ts\n"
      "#EXT-X-ENDLIST\n";
  HlsPlaylist pm;
  CHECK(parseHls(media, "http://h.org/live/p.m3u8", pm, why) && !pm.master, "media: %s", why.c_str());
  CHECK(pm.segments.size() == 6 && pm.targetDuration == 6.0 && pm.mediaSequence == 100 && pm.endList, "media fields: %zu",
        pm.segments.size());
  if (pm.segments.size() == 6) {
    CHECK(pm.segments[0].uri == "http://h.org/live/seg100.ts" && pm.segments[0].sequence == 100, "segment 0");
    CHECK(pm.segments[1].discontinuity && !pm.segments[2].discontinuity && !pm.segments[4].discontinuity
          && pm.segments[1].sequence == 101, "discontinuity");
    CHECK(pm.segments[2].start == 200 && pm.segments[2].length == 1000, "byte range %lld %lld",
          (long long) pm.segments[2].start, (long long) pm.segments[2].length);
    CHECK(pm.segments[3].start == 1200 && pm.segments[3].length == 500, "byte range after %lld %lld",
          (long long) pm.segments[3].start, (long long) pm.segments[3].length);
    CHECK(pm.segments[4].mapUri == "http://h.org/live/init.mp4" && pm.segments[4].mapStart == 0 && pm.segments[4].mapLength == 700,
          "map %s", pm.segments[4].mapUri.c_str());
    CHECK(pm.segments[5].key.method == HlsKey::AES128 && pm.segments[5].key.hasIv && pm.segments[5].key.iv[15] == 0x0F
          && pm.segments[4].key.method == HlsKey::NONE, "key");
  }
  CHECK(!parseHls("not a playlist\nseg.ts\n", "http://h.org/", pm, why) && !why.empty(), "not HLS");
  const std::string odd =
      "#EXTM3U\n#EXT-X-TARGETDURATION:1e308\n#EXT-X-MEDIA-SEQUENCE:99999999999999999999999\n"
      "#EXT-X-BYTERANGE:-5@-3\n#EXTINF:nan,\na.ts\n#EXT-X-KEY:METHOD=AES-128,IV=0x12\n#EXTINF:-1,\nb.ts\n"
      "#EXT-X-STREAM-INF:\n#EXT-X-MAP:URI=\"\n#EXT-X-MEDIA:TYPE=AUDIO,URI=\"\n#EXTINF:\n";
  HlsPlaylist po;
  parseHls(odd, "http://h.org/a/", po, why);
  CHECK(std::isfinite(po.targetDuration) && po.targetDuration >= 0.0 && po.targetDuration < 86400.0, "target duration %g",
        po.targetDuration);
  for (const HlsSegment &s : po.segments)
    CHECK(std::isfinite(s.duration) && s.duration >= 0.0 && s.length >= -1, "segment fields");
  const std::string big =
      "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:9223372036854775807\n"
      "#EXT-X-BYTERANGE:9223372036854775807@9223372036854775807\n#EXTINF:6,\na.aac\n"
      "#EXT-X-BYTERANGE:9223372036854775807\n#EXTINF:6,\na.aac\n";
  HlsPlaylist pb;
  CHECK(parseHls(big, "http://h.org/", pb, why) && pb.segments.size() == 2, "huge numbers: %s", why.c_str());
  if (pb.segments.size() == 2)
    CHECK(pb.segments[1].sequence > pb.segments[0].sequence && pb.segments[1].start > pb.segments[0].start
          && pb.segments[1].start + pb.segments[1].length > pb.segments[1].start, "huge numbers do not wrap");
  const std::string all = master + withGroup + media + odd;
  for (int k = 0; k < 3000; k++) {
    std::string t = rnd() % 2 ? all : "#EXTM3U\n";
    for (int e = rnd() % 10; e >= 0; e--) {
      size_t at = rnd() % (t.size() + 1);
      const char *bits[] = {"\n", "#EXT-X-STREAM-INF:", "\"", ",", "=", "@", "#EXTINF:", "#EXT-X-BYTERANGE:", "\r\n",
                            "#EXT-X-MAP:URI=", "../", "?", "#EXT-X-ENDLIST", "#EXT-X-DISCONTINUITY", "BANDWIDTH=", "999999999999"};
      if (rnd() % 3 == 0 && at < t.size())
        t.erase(at, rnd() % 20);
      else
        t.insert(at, bits[rnd() % 16]);
    }
    HlsPlaylist x;
    std::string y;
    if (parseHls(t, "http://h.org/a/b.m3u8", x, y) && x.master)
      pickAudio(x);
  }
}

// A live media playlist: its first number and its segments' names (an ENDLIST one with end).
static HlsPlaylist livePlaylist(int64_t seq, const std::vector<std::string> &names, bool end = false) {
  std::string t = "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:" + std::to_string(seq) + "\n";
  for (const std::string &n : names)
    t += "#EXTINF:6,\n" + n + "\n";
  if (end)
    t += "#EXT-X-ENDLIST\n";
  HlsPlaylist pl;
  std::string why;
  CHECK(parseHls(t, "http://h.org/live/p.m3u8", pl, why) && pl.segments.size() == names.size(), "live playlist: %s",
        why.c_str());
  return pl;
}

// Segments a<first>..a<last> (prefix and suffix around the number)
static std::vector<std::string> run(const char *prefix, int64_t first, int64_t last, const char *suffix = ".aac") {
  std::vector<std::string> v;
  for (int64_t k = first; k <= last; k++)
    v.push_back(prefix + std::to_string(k) + suffix);
  return v;
}

// antN's HLS loop without the network: each refresh, what it plays, as "name,name" (the URI's last part).
struct HlsListener {
  HlsFollow follow;
  bool restart = false;
  std::string refresh(const HlsPlaylist &pl) {
    std::string played;
    size_t i = follow.place(pl, 3, restart);
    for (; i < pl.segments.size(); i++) {
      follow.take(pl, i);
      const std::string &u = pl.segments[i].uri;
      std::string name = u.substr(u.find_last_of('/') + 1);
      played += (played.empty() ? "" : ",") + name.substr(0, name.find('?'));
    }
    return played;
  }
};

// F-1953: a radio whose numbering starts over, or that renumbers its segments, without EXT-X-DISCONTINUITY-SEQUENCE:
// no segment replayed, none skipped; a jump past the window goes on at the window's start, with a fade.
static void testHlsFollow() {
  auto expect = [](HlsListener &l, const HlsPlaylist &pl, const char *played, bool restart, const char *what) {
    std::string got = l.refresh(pl);
    CHECK(got == played && l.restart == restart, "%s: played \"%s\"%s, want \"%s\"%s", what, got.c_str(),
          l.restart ? " (restart)" : "", played, restart ? " (restart)" : "");
  };
  {
    HlsListener l;
    expect(l, livePlaylist(100, run("a", 100, 105)), "a103.aac,a104.aac,a105.aac", false, "join");
    expect(l, livePlaylist(101, run("a", 101, 106)), "a106.aac", false, "slide");
    expect(l, livePlaylist(101, run("a", 101, 106)), "", false, "same playlist");
    expect(l, livePlaylist(103, run("a", 103, 108)), "a107.aac,a108.aac", false, "slide by two");
    expect(l, livePlaylist(102, run("a", 102, 107)), "", false, "stale playlist");
    expect(l, livePlaylist(100, run("a", 100, 105)), "", false, "staler playlist");
    expect(l, livePlaylist(104, run("a", 104, 109)), "a109.aac", false, "fresh again");
    expect(l, livePlaylist(0, run("b", 0, 4)), "b0.aac,b1.aac,b2.aac,b3.aac,b4.aac", true, "numbering back to 0");
    expect(l, livePlaylist(1, run("b", 1, 5)), "b5.aac", false, "slide after the reset");
    expect(l, livePlaylist(3, run("c", 3, 8)), "c3.aac,c4.aac,c5.aac,c6.aac,c7.aac,c8.aac", true,
           "numbering back below the last played, inside the window");
    expect(l, livePlaylist(0, run("c", 5, 9)), "c9.aac", false, "renumbered from 0");
    expect(l, livePlaylist(7, run("c", 9, 12)), "c10.aac,c11.aac,c12.aac", false, "renumbered again");
    expect(l, livePlaylist(200, run("d", 200, 205)), "d200.aac,d201.aac,d202.aac,d203.aac,d204.aac,d205.aac", true,
           "jump forward past the window");
    expect(l, livePlaylist(207, run("d", 207, 212)), "d207.aac,d208.aac,d209.aac,d210.aac,d211.aac,d212.aac", true,
           "a segment lost");
  }
  {
    // a token in the query, new at each refresh
    HlsListener l;
    expect(l, livePlaylist(10, run("t", 10, 14, ".ts?tok=1")), "t12.ts,t13.ts,t14.ts", false, "token: join");
    expect(l, livePlaylist(11, run("t", 11, 15, ".ts?tok=2")), "t15.ts", false, "token: slide");
    expect(l, livePlaylist(0, run("t", 13, 16, ".ts?tok=3")), "t16.ts", false, "token: renumbered");
    expect(l, livePlaylist(3, run("u", 3, 7, ".ts?tok=4")), "u3.ts,u4.ts,u5.ts,u6.ts,u7.ts", true, "token: reset");
  }
  {
    // names that change at each refresh: the numbers alone
    HlsListener l;
    expect(l, livePlaylist(50, run("s1/a", 50, 55)), "a53.aac,a54.aac,a55.aac", false, "new names: join");
    expect(l, livePlaylist(51, run("s2/a", 51, 56)), "a56.aac", false, "new names: slide");
    expect(l, livePlaylist(53, run("s3/a", 53, 58)), "a57.aac,a58.aac", false, "new names: slide by two");
    expect(l, livePlaylist(80, run("s4/a", 80, 85)), "a80.aac,a81.aac,a82.aac,a83.aac,a84.aac,a85.aac", true,
           "new names: jump");
    expect(l, livePlaylist(0, run("s5/a", 0, 4)), "a0.aac,a1.aac,a2.aac,a3.aac,a4.aac", true, "new names: back to 0");
  }
  {
    // names used again and again (seg0..seg9), and one name for every segment
    HlsListener l;
    std::string all, want;
    for (int64_t seq = 100; seq < 130; seq++) {
      std::vector<std::string> names;
      for (int64_t k = seq; k < seq + 6; k++)
        names.push_back("seg" + std::to_string(k % 10) + ".ts");
      std::string got = l.refresh(livePlaylist(seq, names));
      all += (all.empty() || got.empty() ? "" : ",") + got;
      CHECK(!l.restart, "names used again: restart at %lld", (long long) seq);
    }
    for (int64_t k = 103; k < 135; k++)
      want += (want.empty() ? "" : ",") + ("seg" + std::to_string(k % 10) + ".ts");
    CHECK(all == want, "names used again: played %s", all.c_str());
    HlsListener one;
    std::vector<std::string> same(5, "live.aac");
    expect(one, livePlaylist(0, same), "live.aac,live.aac,live.aac", false, "one name: join");
    expect(one, livePlaylist(1, same), "live.aac", false, "one name: slide");
  }
  auto names = [](const std::vector<std::string> &v) {
    std::string t;
    for (const std::string &n : v)
      t += (t.empty() ? "" : ",") + n;
    return t;
  };
  {
    // names made of the numbers, used again by a new stream from 0
    HlsListener l;
    expect(l, livePlaylist(0, run("seg", 0, 5, ".ts")), "seg3.ts,seg4.ts,seg5.ts", false, "names again: join");
    for (int64_t seq = 1; seq <= 25; seq++)
      expect(l, livePlaylist(seq, run("seg", seq, seq + 5, ".ts")), names(run("seg", seq + 5, seq + 5, ".ts")).c_str(),
             false, "names again: slide");
    expect(l, livePlaylist(0, run("seg", 0, 5, ".ts")), names(run("seg", 0, 5, ".ts")).c_str(), true,
           "names again: a new stream from 0");
    expect(l, livePlaylist(1, run("seg", 1, 6, ".ts")), "seg6.ts", false, "names again: slide after the reset");
    expect(l, livePlaylist(25, run("seg", 25, 30, ".ts")), "", false, "names again: the old stream, stale");
    expect(l, livePlaylist(2, run("seg", 2, 7, ".ts")), "seg7.ts", false, "names again: fresh again");
  }
  {
    // playlists older than where antN joined
    HlsListener l;
    expect(l, livePlaylist(100, run("a", 100, 105)), "a103.aac,a104.aac,a105.aac", false, "older: join");
    expect(l, livePlaylist(95, run("a", 95, 100)), "", false, "older than the join");
    expect(l, livePlaylist(96, run("a", 96, 101)), "", false, "older than the join, again");
    expect(l, livePlaylist(101, run("a", 101, 106)), "a106.aac", false, "older: fresh again");
    HlsPlaylist empty;
    empty.mediaSequence = 107;
    expect(l, empty, "", false, "no segment");
    expect(l, livePlaylist(102, run("a", 102, 107)), "a107.aac", false, "after no segment");
  }
  {
    // a long window (timeshift): a jump goes on near the live end, not hours behind it
    HlsListener l;
    expect(l, livePlaylist(0, run("w", 0, 99)), "w97.aac,w98.aac,w99.aac", false, "long window: join");
    expect(l, livePlaylist(300, run("w", 300, 399)), names(run("w", 388, 399)).c_str(), true, "long window: jump");
    expect(l, livePlaylist(301, run("w", 301, 400)), "w400.aac", false, "long window: slide");
    expect(l, livePlaylist(0, run("x", 0, 99)), names(run("x", 88, 99)).c_str(), true, "long window: new stream");
    HlsListener byNumber; // one name for all: the numbers alone
    std::vector<std::string> same(100, "live.aac");
    expect(byNumber, livePlaylist(0, same), "live.aac,live.aac,live.aac", false, "long window by number: join");
    expect(byNumber, livePlaylist(500, same), names(std::vector<std::string>(12, "live.aac")).c_str(), true,
           "long window by number: jump");
  }
  {
    HlsListener l;
    expect(l, livePlaylist(7, run("v", 7, 10), true), "v7.aac,v8.aac,v9.aac,v10.aac", false, "VOD");
  }
  for (int k = 0; k < 2000; k++) {
    // hostile playlists: never an index past the end
    HlsListener l;
    for (int r = 0; r < 6; r++) {
      std::vector<std::string> names;
      for (int n = rnd() % 8; n > 0; n--)
        names.push_back("x" + std::to_string(rnd() % 6) + (rnd() % 2 ? ".ts?q=" + std::to_string(rnd() % 3) : ".ts"));
      int64_t seq = rnd() % 3 ? (int64_t) (rnd() % 20) : INT64_MAX - (int64_t) (rnd() % 4);
      HlsPlaylist pl = livePlaylist(seq, names, rnd() % 5 == 0);
      bool restart;
      size_t i = l.follow.place(pl, 1 + rnd() % 4, restart);
      CHECK(i <= pl.segments.size(), "hostile: index %zu of %zu", i, pl.segments.size());
      for (; i < pl.segments.size() && rnd() % 4; i++)
        l.follow.take(pl, i);
    }
  }
}

int main() {
  testText();
  testId3AndAdts();
  testSniff();
  testId3Drop();
  testTs();
  testMp4();
  testOgg();
  testFlac();
  testOpusHead();
  testWav();
  testDownmix();
  testHls();
  testHlsFollow();
  std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "passed", failures);
  return failures ? 1 : 0;
}
