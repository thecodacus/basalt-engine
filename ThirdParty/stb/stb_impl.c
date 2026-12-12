// stb implementation TU, docs/design/02-RepoAndBuild.md section 2.3.2.
// Compiled once into the `stb` static library. Formats we do not import are
// disabled (smaller attack surface).

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_TRUETYPE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION

#include "stb_image.h"
#include "stb_image_write.h"
#include "stb_truetype.h"
#include "stb_image_resize2.h"