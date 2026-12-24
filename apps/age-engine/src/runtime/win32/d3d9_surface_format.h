#pragma once

// age-engine D3D9 surface format description shared by the D3D9 COM state
// layer, the fixed-function pipeline and the SDL_GPU raster backend.

#include <cstdint>

namespace age::runtime {

struct SurfaceFormat {
    std::uint16_t bpp = 32;
    std::uint32_t rmask = 0x00FF0000u;
    std::uint32_t gmask = 0x0000FF00u;
    std::uint32_t bmask = 0x000000FFu;
    std::uint32_t amask = 0xFF000000u;

    std::uint32_t bytesPerPixel() const {
        return bpp != 0 ? static_cast<std::uint32_t>(bpp / 8u) : 0u;
    }
};

inline SurfaceFormat surfaceFormatForD3d(std::uint32_t format) {
    SurfaceFormat f;
    switch (format) {
        case 21u:  // D3DFMT_A8R8G8B8 (memory B,G,R,A)
            f.bpp = 32; f.rmask = 0x00FF0000u; f.gmask = 0x0000FF00u;
            f.bmask = 0x000000FFu; f.amask = 0xFF000000u; break;
        case 22u:  // D3DFMT_X8R8G8B8
            f.bpp = 32; f.rmask = 0x00FF0000u; f.gmask = 0x0000FF00u;
            f.bmask = 0x000000FFu; f.amask = 0u; break;
        case 23u:  // D3DFMT_R5G6B5
            f.bpp = 16; f.rmask = 0xF800u; f.gmask = 0x07E0u;
            f.bmask = 0x001Fu; f.amask = 0u; break;
        case 24u:  // D3DFMT_X1R5G5B5
            f.bpp = 16; f.rmask = 0x7C00u; f.gmask = 0x03E0u;
            f.bmask = 0x001Fu; f.amask = 0u; break;
        case 25u:  // D3DFMT_A1R5G5B5
            f.bpp = 16; f.rmask = 0x7C00u; f.gmask = 0x03E0u;
            f.bmask = 0x001Fu; f.amask = 0x8000u; break;
        case 26u:  // D3DFMT_A4R4G4B4
            f.bpp = 16; f.rmask = 0x0F00u; f.gmask = 0x00F0u;
            f.bmask = 0x000Fu; f.amask = 0xF000u; break;
        case 75u:  // D3DFMT_D24S8 storage is 32bpp in this runtime
            f.bpp = 32; f.rmask = 0x00FF0000u; f.gmask = 0x0000FF00u;
            f.bmask = 0x000000FFu; f.amask = 0xFF000000u; break;
        default:
            f.bpp = 0; f.rmask = f.gmask = f.bmask = f.amask = 0u; break;
    }
    return f;
}

}  // namespace age::runtime
