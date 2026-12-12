// miniaudio implementation TU, docs/design/02-RepoAndBuild.md section 2.3.2.
// Compiled once into the `miniaudio` static library. Ogg Vorbis is enabled the
// documented way: stb_vorbis.c header-only first (declarations), then
// miniaudio.c, then the stb_vorbis.c implementation.

#define STB_VORBIS_HEADER_ONLY
#include "../stb/stb_vorbis.c"

#include "miniaudio.c"

#undef STB_VORBIS_HEADER_ONLY
#include "../stb/stb_vorbis.c"