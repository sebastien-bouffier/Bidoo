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

} // namespace antn
