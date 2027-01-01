// GlyphAtlas::embedded: the atlas built into the program. APP_EMBED_ATLAS_0625 (set by src/gui/CMakeLists.txt for
// the unit's build) names the packed 0.625 atlas, which the assembler includes as read-only data; other builds carry
// none and load resources/atlas from disk.
#include "gui/render/GlyphAtlas.h"
#include "gui/render/Packed.h"

#if defined(APP_EMBED_ATLAS_0625)
// The labels are global (and hidden): with link-time optimization the C++ that names them may be compiled in another
// partition than this asm.
asm(".section .rodata\n"
    ".balign 16\n"
    ".global freesp16_atlas_0625_begin\n"
    ".hidden freesp16_atlas_0625_begin\n"
    "freesp16_atlas_0625_begin:\n"
    ".incbin \"" APP_EMBED_ATLAS_0625 "\"\n"
    ".global freesp16_atlas_0625_end\n"
    ".hidden freesp16_atlas_0625_end\n"
    "freesp16_atlas_0625_end:\n"
    ".previous\n");
extern "C" const unsigned char freesp16_atlas_0625_begin[];
extern "C" const unsigned char freesp16_atlas_0625_end[];
#endif

namespace gui
{
std::vector<unsigned char> GlyphAtlas::embedded(float scale)
{
#if defined(APP_EMBED_ATLAS_0625)
    if (scale == 0.625f)
        return unpack({freesp16_atlas_0625_begin, freesp16_atlas_0625_end});
#endif
    (void) scale;
    return {};
}
} // namespace gui
