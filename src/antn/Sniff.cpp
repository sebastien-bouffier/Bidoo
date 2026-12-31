// antN's stream parsing, without Rack (see Sniff.hpp).
#include "Sniff.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace antn {

std::string lowercase(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char) std::tolower(c); });
  return s;
}

std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos)
    return "";
  size_t b = s.find_last_not_of(" \t\r\n");
  return s.substr(a, b - a + 1);
}

std::string urlExtension(const std::string &url) {
  std::string path = lowercase(url.substr(0, url.find_first_of("?#")));
  size_t scheme = path.find("://");
  size_t start = scheme == std::string::npos ? 0 : path.find('/', scheme + 3);
  if (start == std::string::npos)
    return "";
  size_t slash = path.rfind('/');
  size_t dot = path.rfind('.');
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash) || dot < start)
    return "";
  return path.substr(dot);
}

static bool hasScheme(const std::string &s) {
  size_t c = s.find(':');
  if (c == std::string::npos || c == 0 || s.find_first_of("/?#") < c)
    return false;
  for (size_t i = 0; i < c; i++) {
    unsigned char ch = s[i];
    if (!(std::isalnum(ch) || ch == '+' || ch == '-' || ch == '.'))
      return false;
  }
  return std::isalpha((unsigned char) s[0]) != 0;
}

static std::string removeDots(const std::string &path) {
  std::vector<std::string> out;
  bool trailing = false;
  size_t i = 0;
  while (i <= path.size()) {
    size_t j = path.find('/', i);
    if (j == std::string::npos)
      j = path.size();
    std::string seg = path.substr(i, j - i);
    trailing = false;
    if (seg == ".")
      trailing = true;
    else if (seg == "..") {
      if (!out.empty())
        out.pop_back();
      trailing = true;
    }
    else if (!seg.empty() || j == path.size())
      out.push_back(seg);
    i = j + 1;
  }
  std::string r;
  for (const std::string &s : out)
    r += "/" + s;
  if (trailing || r.empty())
    r += "/";
  return r;
}

std::string resolveUrl(const std::string &base, const std::string &ref) {
  if (ref.empty())
    return base;
  if (hasScheme(ref))
    return ref;
  size_t schemeEnd = base.find("://");
  if (schemeEnd == std::string::npos)
    return ref;
  size_t pathStart = base.find_first_of("/?#", schemeEnd + 3);
  if (pathStart == std::string::npos)
    pathStart = base.size();
  const std::string origin = base.substr(0, pathStart);
  if (ref.compare(0, 2, "//") == 0)
    return base.substr(0, schemeEnd + 1) + ref;
  size_t queryStart = base.find_first_of("?#", pathStart);
  std::string basePath = base.substr(pathStart, queryStart == std::string::npos ? std::string::npos : queryStart - pathStart);
  if (basePath.empty())
    basePath = "/";
  if (ref[0] == '?' || ref[0] == '#')
    return origin + basePath + ref;
  std::string path = ref[0] == '/' ? ref : basePath.substr(0, basePath.rfind('/') + 1) + ref;
  size_t q = path.find_first_of("?#");
  std::string tail = q == std::string::npos ? "" : path.substr(q);
  if (q != std::string::npos)
    path.resize(q);
  return origin + removeDots(path) + tail;
}

size_t id3Length(const uint8_t *d, size_t n) {
  if (n < 10 || memcmp(d, "ID3", 3) != 0 || d[3] == 0xFF || d[4] == 0xFF || ((d[6] | d[7] | d[8] | d[9]) & 0x80))
    return 0;
  size_t len = 10 + (((size_t) d[6] << 21) | ((size_t) d[7] << 14) | ((size_t) d[8] << 7) | d[9]);
  if (d[5] & 0x10)
    len += 10;
  return len;
}

size_t Id3Drop::arriving(size_t n) {
  size_t k = std::min(still, n);
  still -= k;
  dropped += k;
  return k;
}

size_t Id3Drop::atFront(const uint8_t *d, size_t n) {
  size_t off = 0;
  while (still == 0) {
    size_t len = id3Length(d + off, n - off);
    if (len == 0)
      break;
    if (len > n - off) {
      // the rest comes later: dropped as it arrives
      still = len - (n - off);
      dropped += n - off;
      return n;
    }
    off += len;
    dropped += len;
  }
  return off;
}

size_t Id3Drop::v1AtFront(const uint8_t *d, size_t n) {
  if (still > 0 || n < 128 || memcmp(d, "TAG", 3) != 0)
    return 0;
  dropped += 128;
  return 128;
}

size_t mpegFrameLength(const uint8_t *d) {
  int version = (d[1] >> 3) & 3, layer = (d[1] >> 1) & 3, rate = d[2] >> 4, hzIndex = (d[2] >> 2) & 3;
  if (d[0] != 0xFF || (d[1] & 0xE0) != 0xE0 || version == 1 || layer == 0 || rate == 0 || rate == 15 || hzIndex == 3)
    return 0;
  static const uint16_t kbps[2][3][15] = {
    {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},     // MPEG-1 Layer III
     {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},    // II
     {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448}}, // I
    {{0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},         // MPEG-2 and 2.5 Layer III
     {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},         // II
     {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256}}};  // I
  static const uint16_t hz[3] = {44100, 48000, 32000};
  bool mpeg1 = version == 3;
  size_t samples = layer == 3 ? 384 : (layer == 1 && !mpeg1) ? 576 : 1152;
  size_t rateHz = hz[hzIndex] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
  size_t len = samples * kbps[mpeg1 ? 0 : 1][layer - 1][rate] * 125 / rateHz;
  if (layer == 3)
    len &= ~(size_t) 3; // Layer I: 4-byte slots
  if (d[2] & 2)
    len += layer == 3 ? 4 : 1;
  return len;
}

size_t mp3Span(const uint8_t *d, size_t n) {
  size_t off = 0;
  for (int k = 0; k < 10 && off + 4 <= n; k++) { // minimp3's MAX_FRAME_SYNC_MATCHES
    size_t len = mpegFrameLength(d + off);
    if (len == 0 || len >= n - off)
      break;
    off += len;
    if (id3Length(d + off, n - off) > 0 || (n - off >= 3 && memcmp(d + off, "TAG", 3) == 0))
      return off;
  }
  return n;
}

namespace {
struct BitReader {
  const uint8_t *d;
  size_t n, pos = 0;
  bool ok = true;
  BitReader(const uint8_t *d, size_t n) : d(d), n(n) {}
  uint32_t get(int k) {
    uint32_t v = 0;
    for (int i = 0; i < k; i++) {
      if (pos >= n * 8) {
        ok = false;
        return 0;
      }
      v = (v << 1) | ((d[pos >> 3] >> (7 - (pos & 7))) & 1);
      pos++;
    }
    return v;
  }
};

const int AAC_RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

int readRateIndex(BitReader &b) {
  int i = (int) b.get(4);
  if (i != 15)
    return i;
  int hz = (int) b.get(24);
  for (int k = 0; k < 13; k++)
    if (AAC_RATES[k] == hz)
      return k;
  return -1;
}

int readObjectType(BitReader &b) {
  int t = (int) b.get(5);
  return t == 31 ? 32 + (int) b.get(6) : t;
}
} // namespace

bool parseAudioSpecificConfig(const uint8_t *d, size_t n, AacConfig &out) {
  BitReader b(d, n);
  AacConfig c;
  c.objectType = readObjectType(b);
  c.rateIndex = readRateIndex(b);
  c.channelConfig = (int) b.get(4);
  if (c.objectType == 5 || c.objectType == 29) {
    c.sbr = true;
    readRateIndex(b); // the extension (output) rate: the decoder finds it again
    c.objectType = readObjectType(b);
  }
  if (!b.ok || c.rateIndex < 0 || c.rateIndex > 12 || c.objectType < 1)
    return false;
  out = c;
  return true;
}

bool makeAdtsHeader(const AacConfig &c, size_t payload, uint8_t out[7]) {
  const size_t len = payload + 7;
  if (c.objectType < 1 || c.objectType > 4 || c.rateIndex < 0 || c.rateIndex > 12 || c.channelConfig < 1
      || c.channelConfig > 7 || len > 8191)
    return false;
  const int profile = c.objectType - 1;
  out[0] = 0xFF;
  out[1] = 0xF1; // MPEG-4, layer 0, no CRC
  out[2] = (uint8_t) ((profile << 6) | (c.rateIndex << 2) | ((c.channelConfig >> 2) & 1));
  out[3] = (uint8_t) (((c.channelConfig & 3) << 6) | ((len >> 11) & 3));
  out[4] = (uint8_t) ((len >> 3) & 0xFF);
  out[5] = (uint8_t) (((len & 7) << 5) | 0x1F);
  out[6] = 0xFC;
  return true;
}

static bool isBoxType(const uint8_t *t) {
  static const char *const types[] = {"ftyp", "styp", "moov", "moof", "sidx", "emsg", "prft"};
  for (const char *s : types)
    if (memcmp(t, s, 4) == 0)
      return true;
  return false;
}

Container sniffAudio(const uint8_t *d, size_t n, bool final) {
  // every ID3v2 tag in front, one after another (the last may run past n)
  size_t off = 0;
  for (size_t len; off < n && (len = id3Length(d + off, n - off)) > 0; )
    off += len;
  if (off >= n || n - off < 12)
    return final ? Container::Unknown : Container::NeedMore;
  const uint8_t *p = d + off;
  const size_t m = n - off;
  if (m >= 4 && memcmp(p, "OggS", 4) == 0)
    return Container::Ogg;
  if (m >= 4 && memcmp(p, "fLaC", 4) == 0)
    return Container::Flac;
  if (m >= 12 && (memcmp(p, "RIFF", 4) == 0 || memcmp(p, "RF64", 4) == 0) && memcmp(p + 8, "WAVE", 4) == 0)
    return Container::Wav;
  if (m >= 8 && isBoxType(p + 4)) {
    uint32_t size = ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
    if (size == 1 || size >= 8)
      return Container::Mp4;
  }
  if (m > 188 && p[0] == 0x47 && p[188] == 0x47 && (m <= 376 || p[376] == 0x47))
    return Container::Ts;
  // two ADTS headers one frame apart
  for (size_t i = 0; i + 7 <= m && i < 4096; i++) {
    if (!isAdtsSync(p + i))
      continue;
    size_t len = adtsFrameLength(p + i);
    if (len >= 7 && i + len + 2 <= m && isAdtsSync(p + i + len))
      return Container::Adts;
  }
  return Container::Unknown;
}

Container containerFromType(const std::string &ct) {
  if (ct == "audio/aac" || ct == "audio/aacp" || ct == "audio/x-aac" || ct == "audio/x-aacp")
    return Container::Adts;
  if (ct == "application/ogg" || ct == "audio/ogg" || ct == "audio/vorbis" || ct == "audio/x-ogg" || ct == "audio/opus")
    return Container::Ogg;
  if (ct == "audio/flac" || ct == "audio/x-flac")
    return Container::Flac;
  if (ct == "audio/wav" || ct == "audio/x-wav" || ct == "audio/wave" || ct == "audio/vnd.wave")
    return Container::Wav;
  if (ct == "audio/mp4" || ct == "audio/x-m4a" || ct == "audio/m4a" || ct == "video/mp4" || ct == "audio/iso.segment"
      || ct == "video/iso.segment")
    return Container::Mp4;
  if (ct == "video/mp2t" || ct == "audio/mp2t")
    return Container::Ts;
  if (ct == "audio/mpeg" || ct == "audio/mp3" || ct == "audio/x-mpeg")
    return Container::Mp3;
  return Container::Unknown;
}

const char *containerName(Container c) {
  switch (c) {
    case Container::Mp3: return "MP3";
    case Container::Adts: return "AAC";
    case Container::Ogg: return "Ogg";
    case Container::Flac: return "FLAC";
    case Container::Wav: return "WAV";
    case Container::Mp4: return "MP4";
    case Container::Ts: return "MPEG-TS";
    default: return "unknown";
  }
}

static inline uint32_t le16(const uint8_t *p) { return p[0] | ((uint32_t) p[1] << 8); }
static inline uint32_t le32(const uint8_t *p) { return le16(p) | (le16(p + 2) << 16); }

ParseResult parseWavHeader(const uint8_t *d, size_t n, WavFormat &out, size_t &dataOffset, std::string &why) {
  if (n < 12)
    return ParseResult::NeedMore;
  if ((memcmp(d, "RIFF", 4) != 0 && memcmp(d, "RF64", 4) != 0) || memcmp(d + 8, "WAVE", 4) != 0) {
    why = "not a WAV file";
    return ParseResult::Bad;
  }
  uint64_t pos = 12;
  WavFormat f;
  int tag = 0;
  bool haveFmt = false;
  for (;;) {
    if (pos > (1u << 20)) {
      why = "WAV header over 1 MB";
      return ParseResult::Bad;
    }
    if (pos + 8 > n)
      return ParseResult::NeedMore;
    const uint8_t *c = d + pos;
    const uint64_t size = le32(c + 4);
    if (memcmp(c, "fmt ", 4) == 0) {
      if (size < 16 || size > 4096) {
        why = "WAV: bad format chunk";
        return ParseResult::Bad;
      }
      if (pos + 8 + size > n)
        return ParseResult::NeedMore;
      tag = (int) le16(c + 8);
      f.channels = (int) le16(c + 10);
      f.rate = (int) le32(c + 12);
      f.blockAlign = (int) le16(c + 20);
      f.bits = (int) le16(c + 22);
      if (tag == 0xFFFE && size >= 40)
        tag = (int) le16(c + 32); // the subformat GUID's first two bytes
      haveFmt = true;
    }
    else if (memcmp(c, "data", 4) == 0) {
      if (!haveFmt) {
        why = "WAV: data before its format";
        return ParseResult::Bad;
      }
      f.isFloat = tag == 3;
      if (tag != 1 && tag != 3) {
        why = "WAV: compressed (format " + std::to_string(tag) + ")";
        return ParseResult::Bad;
      }
      if ((tag == 1 && f.bits != 8 && f.bits != 16 && f.bits != 24 && f.bits != 32) || (tag == 3 && f.bits != 32 && f.bits != 64)
          || f.channels < 1 || f.channels > 8 || f.rate < 1000 || f.rate > 768000 || f.blockAlign != f.channels * f.bits / 8) {
        why = "WAV: unusual format";
        return ParseResult::Bad;
      }
      // RF64 keeps the length in its ds64 chunk; 0 and 0xFFFFFFFF are what live streams send
      if (memcmp(d, "RIFF", 4) == 0 && size != 0 && size != 0xFFFFFFFFu)
        f.dataBytes = size;
      out = f;
      dataOffset = (size_t) pos + 8;
      return ParseResult::Ok;
    }
    pos += 8 + size + (size & 1);
  }
}

static inline float wavSample(const WavFormat &f, const uint8_t *p) {
  if (f.isFloat) {
    if (f.bits == 32) {
      float v;
      uint32_t u = le32(p);
      memcpy(&v, &u, 4);
      return std::isfinite(v) ? v : 0.f;
    }
    uint64_t u = (uint64_t) le32(p) | ((uint64_t) le32(p + 4) << 32);
    double v;
    memcpy(&v, &u, 8);
    return std::isfinite(v) ? (float) v : 0.f;
  }
  switch (f.bits) {
    case 8: return ((int) p[0] - 128) * (1.f / 128.f);
    case 16: return (int16_t) le16(p) * (1.f / 32768.f);
    default: return (float) ((int32_t) le32(p) * (1.0 / 2147483648.0));
  }
}

void wavToFloat(const WavFormat &f, const uint8_t *src, size_t frames, float *left, float *right) {
  float gl[8], gr[8];
  downmixGains(f.channels, false, gl, gr);
  const int bytes = f.bits / 8;
  for (size_t i = 0; i < frames; i++) {
    const uint8_t *fr = src + i * (size_t) f.blockAlign;
    float l = 0.f, r = 0.f;
    for (int c = 0; c < f.channels && c < 8; c++) {
      const uint8_t *q = fr + (size_t) c * bytes;
      float v;
      if (f.bits == 24)
        v = (int32_t) (((uint32_t) q[0] << 8) | ((uint32_t) q[1] << 16) | ((uint32_t) q[2] << 24)) * (1.f / 2147483648.f);
      else
        v = wavSample(f, q);
      l += v * gl[c];
      r += v * gr[c];
    }
    left[i] = l;
    right[i] = r;
  }
}

void downmixGains(int channels, bool vorbisOrder, float left[8], float right[8]) {
  // M: mono, C: centre, SL/SR: side or back, BC: back centre, X: LFE (left out)
  enum { M, L, R, C, SL, SR, BC, X };
  static const int wavRoles[8][8] = {
    {M}, {L, R}, {L, R, C}, {L, R, SL, SR}, {L, R, C, SL, SR}, {L, R, C, X, SL, SR},
    {L, R, C, X, BC, SL, SR}, {L, R, C, X, SL, SR, SL, SR}};
  static const int vorbisRoles[8][8] = {
    {M}, {L, R}, {L, C, R}, {L, R, SL, SR}, {L, C, R, SL, SR}, {L, C, R, SL, SR, X},
    {L, C, R, SL, SR, BC, X}, {L, C, R, SL, SR, SL, SR, X}};
  for (int i = 0; i < 8; i++)
    left[i] = right[i] = 0.f;
  if (channels < 1)
    return;
  const int n = channels > 8 ? 8 : channels;
  const int *roles = vorbisOrder ? vorbisRoles[n - 1] : wavRoles[n - 1];
  const float h = 0.70710678f;
  float sum = 0.f;
  for (int i = 0; i < n; i++) {
    switch (roles[i]) {
      case M: left[i] = right[i] = 1.f; break;
      case L: left[i] = 1.f; break;
      case R: right[i] = 1.f; break;
      case C: left[i] = right[i] = h; break;
      case SL: left[i] = h; break;
      case SR: right[i] = h; break;
      case BC: left[i] = right[i] = 0.5f; break;
      default: break;
    }
    sum += left[i];
  }
  if (sum > 1.f)
    for (int i = 0; i < n; i++) {
      left[i] /= sum;
      right[i] /= sum;
    }
}

static inline uint32_t be24(const uint8_t *p) { return ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | p[2]; }

ParseResult parseFlacMetadata(const uint8_t *d, size_t n, size_t &audioOffset, size_t &maxFrameBytes, std::string &why) {
  if (n < 4)
    return ParseResult::NeedMore;
  if (memcmp(d, "fLaC", 4) != 0) {
    why = "FLAC without its header";
    return ParseResult::Bad;
  }
  uint64_t pos = 4;
  bool haveInfo = false;
  uint64_t bound = 0;
  for (;;) {
    if (pos > (16u << 20)) {
      why = "FLAC metadata over 16 MB";
      return ParseResult::Bad;
    }
    if (pos + 4 > n)
      return ParseResult::NeedMore;
    const uint8_t *b = d + pos;
    const bool last = (b[0] & 0x80) != 0;
    const int type = b[0] & 0x7F;
    const uint64_t len = be24(b + 1);
    if (type == 127 || (pos == 4 && type != 0)) {
      why = "FLAC: bad metadata";
      return ParseResult::Bad;
    }
    if (type == 0) {
      if (len < 34) {
        why = "FLAC: bad STREAMINFO";
        return ParseResult::Bad;
      }
      if (pos + 4 + 34 > n)
        return ParseResult::NeedMore;
      const uint8_t *s = b + 4;
      uint64_t maxBlock = ((uint32_t) s[2] << 8) | s[3];
      uint64_t maxFrame = be24(s + 7);
      uint64_t channels = ((s[12] >> 1) & 7) + 1;
      uint64_t bps = ((((uint32_t) s[12] & 1) << 4) | (s[13] >> 4)) + 1;
      if (maxBlock == 0)
        maxBlock = 65535;
      bound = maxFrame ? maxFrame : maxBlock * channels * bps / 8 + 64;
      haveInfo = true;
    }
    pos += 4 + len;
    if (last) {
      if (!haveInfo) {
        why = "FLAC without STREAMINFO";
        return ParseResult::Bad;
      }
      if (pos > n)
        return ParseResult::NeedMore;
      audioOffset = (size_t) pos;
      maxFrameBytes = (size_t) bound;
      return ParseResult::Ok;
    }
  }
}

bool flacFromOggHead(const uint8_t *p, size_t n, std::vector<uint8_t> &head) {
  // 0x7F "FLAC", version 1.x, header count, "fLaC", the STREAMINFO block
  if (n < 13 + 4 + 34 || p[0] != 0x7F || memcmp(p + 1, "FLAC", 4) != 0 || p[5] != 1 || memcmp(p + 9, "fLaC", 4) != 0)
    return false;
  const uint8_t *b = p + 13;
  if ((b[0] & 0x7F) != 0 || be24(b + 1) < 34)
    return false;
  head.assign({'f', 'L', 'a', 'C', 0x80, 0, 0, 34});
  head.insert(head.end(), b + 4, b + 4 + 34);
  return true;
}

bool parseOpusHead(const uint8_t *p, size_t n, OpusHead &out) {
  if (n < 19 || memcmp(p, "OpusHead", 8) != 0 || (p[8] & 0xF0) != 0 || p[9] == 0)
    return false;
  OpusHead h;
  h.channels = p[9];
  h.preSkip = (int) le16(p + 10);
  h.gainQ8 = (int16_t) le16(p + 16);
  h.family = p[18];
  if (h.family == 0) {
    if (h.channels > 2)
      return false;
    h.streams = 1;
    h.coupled = h.channels - 1;
    h.mapping[0] = 0;
    h.mapping[1] = 1;
  }
  else {
    if (n < 21 + (size_t) h.channels)
      return false;
    h.streams = p[19];
    h.coupled = p[20];
    if (h.streams < 1 || h.coupled > h.streams || h.streams + h.coupled > 255)
      return false;
    for (int i = 0; i < h.channels; i++) {
      h.mapping[i] = p[21 + i];
      if (h.mapping[i] != 255 && h.mapping[i] >= h.streams + h.coupled)
        return false;
    }
  }
  out = h;
  return true;
}

} // namespace antn
