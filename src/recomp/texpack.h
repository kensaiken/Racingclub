#pragma once
// Texture packs: PNG images in the texturas\ folder next to the executable replace the game's textures (any
// resolution with the same aspect ratio), and volcar_texturas=1 writes every texture the game uses to
// texturas_volcadas\ so that packs can be made. A texture is identified by a hash of its first level, which is the
// last 16 hexadecimal digits of the file name: "86_256x256_0123456789abcdef.png" (the prefix is only a hint:
// format and size). Sub-folders are allowed, so each pack can keep its own folder.
#include <cstdint>
#include <vector>

namespace gti::recomp::texpack {
struct Image {
    uint32_t w = 0, h = 0;
    std::vector<std::vector<uint8_t>> levels;   // RGBA8, level 0 = w x h, then halved down to 1x1
};
// true when packs or dumping are switched on (the back ends skip the hashing otherwise)
bool enabled();
// Called by the back ends when they upload a 2D texture of format baseFmt (DXT1/3/5, A8R8G8B8, D8R8G8B8), with
// data = its first level in guest memory. Returns the replacement when the pack has one that is loaded (packs load
// on a background thread: when an image becomes ready the texture signatures change and the game's textures are
// uploaded again). lodShift = log2(replacement width / game width), to be added to the sampler's level range.
const Image* lookup(uint32_t baseFmt, uint32_t w, uint32_t h, bool linear, uint32_t pitch, const uint8_t* data, int& lodShift);
} // namespace gti::recomp::texpack
