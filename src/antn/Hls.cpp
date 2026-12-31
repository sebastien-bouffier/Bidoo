// antN's HLS playlists (see Hls.hpp).
#include "Hls.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_set>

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

HlsFollow::Name HlsFollow::nameOf(const HlsSegment &s) {
  Name n;
  std::string range = "#" + std::to_string(s.start) + "+" + std::to_string(s.length);
  n.full = s.uri + range;
  n.path = s.uri.substr(0, s.uri.find_first_of("?#")) + range;
  return n;
}

// Segments kept by name, enough for any live window antN follows
static const size_t TAKEN_MAX = 64;
// A restart plays at most this many times antN's live segments of a long window
static const size_t RESTART_SEGMENTS = 4;

size_t HlsFollow::place(const HlsPlaylist &pl, size_t liveSegments, bool &restart) {
  restart = false;
  const size_t size = pl.segments.size();
  if (size == 0)
    return 0; // nothing to go by: the next playlist will tell
  std::vector<Name> names;
  names.reserve(size);
  for (const HlsSegment &s : pl.segments)
    names.push_back(nameOf(s));
  // What tells this playlist's segments apart: their paths (a token in the query may change at each refresh), else
  // their whole URIs, else nothing (one URI for all): then the numbers alone.
  auto distinct = [&](std::string Name::*part) {
    std::vector<const std::string*> v;
    for (const Name &n : names)
      v.push_back(&(n.*part));
    std::sort(v.begin(), v.end(), [](const std::string *a, const std::string *b) { return *a < *b; });
    return std::adjacent_find(v.begin(), v.end(), [](const std::string *a, const std::string *b) { return *a == *b; })
           == v.end();
  };
  std::string Name::*part = distinct(&Name::path) ? &Name::path : distinct(&Name::full) ? &Name::full : nullptr;
  auto in = [&](const Name &n, const std::vector<Name> &list) {
    for (const Name &m : list)
      if (m.*part == n.*part)
        return true;
    return false;
  };

  const int64_t firstSeq = pl.mediaSequence;
  bool stale = false;
  const bool inWindow = next >= firstSeq && next - firstSeq <= (int64_t) size;
  size_t at;
  if (!started) {
    started = true;
    at = pl.endList ? 0 : size - std::min(size, liveSegments);
  }
  else if (!part || taken.empty()) {
    // the numbers alone: out of the window, segments were lost or the numbering started over
    at = inWindow ? (size_t) (next - firstSeq) : 0;
    restart = !inWindow;
  }
  else {
    // the last segment played, where the numbers put it, else anywhere (the segments were renumbered)
    const Name &last = taken.back();
    size_t k = inWindow ? (size_t) (next - firstSeq) : 0;
    size_t found = size;
    if (k > 0 && names[k - 1].*part == last.*part)
      found = k - 1;
    for (size_t i = size; found == size && i-- > 0;)
      if (names[i].*part == last.*part)
        found = i;
    if (found < size) {
      at = found + 1;
      namesKnown = true;
    }
    else {
      // Played lately: within the last playlist's worth of segments. A name played long ago may be used again by a
      // new stream (seg0.ts, seg1.ts... from 0 again).
      const size_t lately = std::max(size, (size_t) 8);
      auto playedLately = [&](const Name &n) {
        for (size_t i = taken.size(), j = 0; i-- > 0 && j < lately; j++)
          if (taken[i].*part == n.*part)
            return true;
        return false;
      };
      std::unordered_set<std::string> before; // the last playlist, a hash set: a playlist may hold thousands
      for (const Name &m : seen)
        before.insert(m.*part);
      const Name &end = names[size - 1];
      bool known = false;
      for (size_t i = 0; !known && i < size; i++)
        known = before.count(names[i].*part) > 0 || in(names[i], taken);
      if (known)
        namesKnown = true;
      if (playedLately(end) || (before.count(end.*part) > 0 && !in(end, taken))) {
        // an older playlist than the last one (a lagging server), or one older than where antN joined: nothing new
        at = size;
        stale = true;
      }
      else if (known) {
        // the last segment played is gone: what follows the last one played lately that is still there, else the
        // window's start (a new stream that uses old names again)
        at = 0;
        for (size_t i = size; i-- > 0;)
          if (playedLately(names[i])) {
            at = i + 1;
            break;
          }
        restart = true;
      }
      else if (namesKnown) {
        // none of these segments was ever seen: a new stream (the numbering started over) or segments lost
        at = 0;
        restart = next != firstSeq;
      }
      else {
        at = inWindow ? k : 0;
        restart = !inWindow;
      }
    }
  }
  // A restart in a long window (hours kept behind the live end): near the live end, not at the window's start, whose
  // segments are the next to go. A short window plays whole.
  if (restart && !pl.endList)
    at = std::max(at, size - std::min(size, RESTART_SEGMENTS * std::max(liveSegments, (size_t) 1)));
  if (!stale)
    seen = std::move(names); // a stale playlist tells nothing newer than the last one
  return at;
}

void HlsFollow::take(const HlsPlaylist &pl, size_t i) {
  next = pl.segments[i].sequence + 1;
  if (taken.size() >= TAKEN_MAX)
    taken.erase(taken.begin());
  taken.push_back(nameOf(pl.segments[i]));
}

} // namespace antn
