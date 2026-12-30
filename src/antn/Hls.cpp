// antN's HLS playlists (see Hls.hpp).
#include "Hls.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>

namespace antn {

static const size_t SEGMENTS_MAX = 100000;

// KEY=VALUE,KEY="quoted, value",...
static std::map<std::string, std::string> attributes(const std::string &s) {
  std::map<std::string, std::string> a;
  size_t i = 0;
  while (i < s.size() && a.size() < 64) {
    size_t eq = s.find('=', i);
    if (eq == std::string::npos)
      break;
    std::string key = trim(s.substr(i, eq - i));
    std::string value;
    size_t j = eq + 1;
    if (j < s.size() && s[j] == '"') {
      size_t q = s.find('"', j + 1);
      if (q == std::string::npos)
        q = s.size();
      value = s.substr(j + 1, q - j - 1);
      j = q + 1;
      size_t comma = s.find(',', j);
      j = comma == std::string::npos ? s.size() : comma + 1;
    }
    else {
      size_t comma = s.find(',', j);
      value = trim(s.substr(j, comma == std::string::npos ? std::string::npos : comma - j));
      j = comma == std::string::npos ? s.size() : comma + 1;
    }
    a[key] = value;
    i = j;
  }
  return a;
}

static int64_t toInt(const std::string &s) {
  char *end = nullptr;
  long long v = strtoll(s.c_str(), &end, 10);
  // clamped so that sequence numbers and byte ranges can be added without overflow
  return v < 0 ? 0 : (int64_t) std::min<long long>(v, 1LL << 53);
}

static double toDouble(const std::string &s) {
  double v = strtod(s.c_str(), nullptr);
  return v > 0.0 && v < 86400.0 ? v : 0.0;
}

// n[@o]; without o, start is -2: right after the previous range of the same resource
static void byteRange(const std::string &s, int64_t &start, int64_t &length) {
  size_t at = s.find('@');
  length = toInt(s.substr(0, at));
  start = at == std::string::npos ? -2 : toInt(s.substr(at + 1));
}

static bool hexIv(const std::string &s, uint8_t iv[16]) {
  if (s.size() != 34 || s[0] != '0' || (s[1] != 'x' && s[1] != 'X'))
    return false;
  for (int i = 0; i < 16; i++) {
    int v = 0;
    for (int k = 0; k < 2; k++) {
      const char c = s[2 + 2 * i + k];
      int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0)
        return false;
      v = v * 16 + d;
    }
    iv[i] = (uint8_t) v;
  }
  return true;
}

static bool has(const std::string &codecs, const char *const *names) {
  for (const char *const *n = names; *n; n++)
    if (codecs.find(*n) != std::string::npos)
      return true;
  return false;
}

bool parseHls(const std::string &text, const std::string &base, HlsPlaylist &out, std::string &why) {
  out = HlsPlaylist();
  size_t i = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
  bool first = true;
  HlsSegment next;
  int64_t sequence = -1, rangeEnd = 0;
  std::string lastUri;
  HlsKey key;
  std::string mapUri;
  int64_t mapStart = -1, mapLength = -1;
  bool pendingVariant = false;
  HlsVariant variant;
  static const char *const video[] = {"avc1", "avc3", "hvc1", "hev1", "av01", "vp09", "vp8", "mp4v", "dvh1", "dvhe", nullptr};
  static const char *const audio[] = {"mp4a", "mp3", "ac-3", "ec-3", "opus", "flac", "alac", nullptr};
  while (i < text.size()) {
    size_t e = text.find('\n', i);
    if (e == std::string::npos)
      e = text.size();
    const std::string line = trim(text.substr(i, e - i));
    i = e + 1;
    if (line.empty())
      continue;
    if (first) {
      if (line.compare(0, 7, "#EXTM3U") != 0) {
        why = "not an HLS playlist";
        return false;
      }
      first = false;
      continue;
    }
    if (line[0] == '#') {
      const size_t colon = line.find(':');
      const std::string tag = line.substr(0, colon);
      const std::string value = colon == std::string::npos ? "" : line.substr(colon + 1);
      if (tag == "#EXT-X-STREAM-INF") {
        auto a = attributes(value);
        variant = HlsVariant();
        variant.bandwidth = toInt(a["BANDWIDTH"]);
        variant.codecs = lowercase(a["CODECS"]);
        variant.audioGroup = a["AUDIO"];
        variant.video = !a["RESOLUTION"].empty() || has(variant.codecs, video);
        variant.audioCodec = has(variant.codecs, audio);
        pendingVariant = true;
        out.master = true;
      }
      else if (tag == "#EXT-X-MEDIA") {
        auto a = attributes(value);
        out.master = true;
        if (a["TYPE"] == "AUDIO" && !a["URI"].empty()) {
          HlsRendition r;
          r.uri = resolveUrl(base, a["URI"]);
          r.group = a["GROUP-ID"];
          r.name = a["NAME"];
          r.language = a["LANGUAGE"];
          r.isDefault = a["DEFAULT"] == "YES";
          out.audio.push_back(r);
        }
      }
      else if (tag == "#EXT-X-TARGETDURATION")
        out.targetDuration = toDouble(value);
      else if (tag == "#EXT-X-MEDIA-SEQUENCE")
        out.mediaSequence = toInt(value);
      else if (tag == "#EXT-X-ENDLIST")
        out.endList = true;
      else if (tag == "#EXTINF")
        next.duration = toDouble(value.substr(0, value.find(',')));
      else if (tag == "#EXT-X-DISCONTINUITY")
        next.discontinuity = true;
      else if (tag == "#EXT-X-BYTERANGE")
        byteRange(value, next.start, next.length);
      else if (tag == "#EXT-X-KEY") {
        auto a = attributes(value);
        key = HlsKey();
        const std::string m = a["METHOD"];
        key.method = m == "NONE" ? HlsKey::NONE : m == "AES-128" ? HlsKey::AES128 : m == "SAMPLE-AES" ? HlsKey::SAMPLE_AES : HlsKey::OTHER;
        if (key.method != HlsKey::NONE)
          key.uri = resolveUrl(base, a["URI"]);
        key.hasIv = hexIv(a["IV"], key.iv);
      }
      else if (tag == "#EXT-X-MAP") {
        auto a = attributes(value);
        mapUri = resolveUrl(base, a["URI"]);
        mapStart = mapLength = -1;
        if (!a["BYTERANGE"].empty())
          byteRange(a["BYTERANGE"], mapStart, mapLength);
        if (mapStart == -2)
          mapStart = 0;
      }
      continue;
    }
    // a URI line
    const std::string uri = resolveUrl(base, line);
    if (pendingVariant) {
      variant.uri = uri;
      out.variants.push_back(variant);
      pendingVariant = false;
      continue;
    }
    if (out.segments.size() >= SEGMENTS_MAX) {
      why = "HLS playlist over 100000 segments";
      return false;
    }
    if (sequence < 0)
      sequence = out.mediaSequence;
    next.uri = uri;
    next.sequence = sequence++;
    next.key = key;
    next.mapUri = mapUri;
    next.mapStart = mapStart;
    next.mapLength = mapLength;
    if (next.length >= 0) {
      if (next.start == -2)
        next.start = uri == lastUri ? rangeEnd : 0;
      rangeEnd = next.start + next.length;
    }
    lastUri = uri;
    out.segments.push_back(next);
    next = HlsSegment();
  }
  if (first) {
    why = "empty HLS playlist";
    return false;
  }
  return true;
}

std::string pickAudio(const HlsPlaylist &m) {
  const HlsVariant *best = nullptr;
  for (const HlsVariant &v : m.variants)
    if (!v.video && (v.audioCodec || v.codecs.empty()) && (!best || v.bandwidth > best->bandwidth))
      best = &v;
  if (best && best->audioCodec)
    return best->uri;
  // an audio rendition: the default one of the first variant's group, else the first
  const std::string group = m.variants.empty() ? "" : m.variants[0].audioGroup;
  const HlsRendition *r = nullptr;
  for (const HlsRendition &a : m.audio)
    if ((group.empty() || a.group == group) && (!r || (a.isDefault && !r->isDefault)))
      r = &a;
  if (!r && !m.audio.empty())
    r = &m.audio[0];
  if (r)
    return r->uri;
  if (best)
    return best->uri;
  const HlsVariant *lightest = nullptr;
  for (const HlsVariant &v : m.variants)
    if (!lightest || v.bandwidth < lightest->bandwidth)
      lightest = &v;
  return lightest ? lightest->uri : "";
}

} // namespace antn
