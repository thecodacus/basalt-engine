// tinyexr implementation TU, docs/design/02-RepoAndBuild.md section 2.3.2.
// Uses stb's zlib instead of bundling miniz. Editor only.

#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_STB_ZLIB 1
#define TINYEXR_IMPLEMENTATION

#include "stb_image.h"
#include "stb_image_write.h"
#include "tinyexr.h"