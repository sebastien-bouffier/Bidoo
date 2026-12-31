// antN's HLS playlists (RFC 8216), without Rack: master playlists (variants and audio renditions) and media playlists
// (segments, their init sections, byte ranges, keys, discontinuities). URIs come out absolute.
#pragma once
#include "Sniff.hpp"

namespace antn {

struct HlsKey {
  enum Method { NONE, AES128, SAMPLE_AES, OTHER } method = NONE;
  std::string uri;
  uint8_t iv[16] = {};
  bool hasIv = false;
};

struct HlsSegment {
  std::string uri;
  double duration = 0.0;
  int64_t sequence = 0;
  bool discontinuity = false;
  int64_t start = -1, length = -1; // EXT-X-BYTERANGE; -1: the whole resource
  std::string mapUri;              // EXT-X-MAP, the init section ("" without one)
  int64_t mapStart = -1, mapLength = -1;
  HlsKey key;
};

struct HlsVariant {
  std::string uri, codecs, audioGroup;
  int64_t bandwidth = 0;
  bool video = false; // a video codec or a resolution
  bool audioCodec = false; // the codecs name an audio codec
};

struct HlsRendition {
  std::string uri, group, name, language;
  bool isDefault = false;
};

struct HlsPlaylist {
  bool master = false;
  std::vector<HlsVariant> variants;
  std::vector<HlsRendition> audio;
  double targetDuration = 0.0;
  int64_t mediaSequence = 0;
  bool endList = false;
  std::vector<HlsSegment> segments;
};

// False, with why, when the text is not an HLS playlist.
bool parseHls(const std::string &text, const std::string &baseUrl, HlsPlaylist &out, std::string &why);
// The playlist to play in a master: the best audio-only variant, else the default audio rendition, else the lightest
// variant (audio is taken out of it). "" when there is none.
std::string pickAudio(const HlsPlaylist &master);

// Where to go on in a media playlist, refresh after refresh. A segment is known by its URI and byte range as well as
// by its number: a radio may renumber its segments, or start its numbering over (an encoder restart) without
// EXT-X-DISCONTINUITY-SEQUENCE, and the numbers alone would replay segments or skip new ones (F-1953).
struct HlsFollow {
  // The index in pl.segments of the next segment to play (pl.segments.size(): none yet). restart: what comes next does
  // not follow what was played (segments lost, or a new stream): the decoders start again, with a fade. The first
  // time, a live playlist is joined liveSegments from its end.
  size_t place(const HlsPlaylist &pl, size_t liveSegments, bool &restart);
  // pl.segments[i] is played (or tried)
  void take(const HlsPlaylist &pl, size_t i);

private:
  struct Name {
    std::string full, path; // the URI and byte range; the same without the query (a token that changes)
  };
  static Name nameOf(const HlsSegment &s);
  bool started = false;
  int64_t next = 0;        // the number of the next segment
  std::vector<Name> taken; // the last segments played, newest last
  std::vector<Name> seen;  // the segments of the last playlist
  bool namesKnown = false; // two playlists have shared segments: their names tell the old ones from the new
};

} // namespace antn
