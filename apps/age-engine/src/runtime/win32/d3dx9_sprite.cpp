// age-engine · D3DX9 sprite batch / composite layer
//
// Mirrors emulator-lift's d3dx9_sprite.cpp: Draw records a 72-byte entry with
// the transformed corners; Flush/End queue textured quads to the same SDL_GPU
// backend as fixed-function draws and synchronize guest pixels.

#include "runtime/win32/d3dx9_sprite.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "host/gpu_raster.h"
#include "runtime/win32/d3d9_pipeline.h"

namespace age::runtime::win32::d3dx9 {
namespace {

using namespace ::age::runtime::win32::d3d9;

std::uint32_t read_u32(ThreadCtx& t, std::uint32_t ea) {
    std::uint32_t v = 0;
    std::memcpy(&v, t.process->memory().base() + ea, 4u);
    return v;
}
void write_u32(ThreadCtx& t, std::uint32_t ea, std::uint32_t v) {
    std::memcpy(t.process->memory().base() + ea, &v, 4u);
}
float read_f32(ThreadCtx& t, std::uint32_t ea) {
    float f = 0.0f;
    std::memcpy(&f, t.process->memory().base() + ea, 4u);
    return f;
}
void write_f32(ThreadCtx& t, std::uint32_t ea, float f) {
    std::memcpy(t.process->memory().base() + ea, &f, 4u);
}

bool readable(ThreadCtx& t, std::uint32_t ea, std::uint32_t bytes) {
    return internal_readable(t, ea, bytes);
}

bool load_sprite(ThreadCtx& t, std::uint32_t state_ea, SpriteState* out) {
    return state_ea != 0u && internal_load(t, state_ea, kSpriteMagic, out);
}

void write_identity(SpriteState& s) {
    std::memset(s.matrix, 0, sizeof(s.matrix));
    s.matrix[0] = 0x3F800000u;
    s.matrix[5] = 0x3F800000u;
    s.matrix[10] = 0x3F800000u;
    s.matrix[15] = 0x3F800000u;
}

void log_warn(const char* method, const std::string& why) {
    std::fprintf(stderr, "[d3dx9] %s: %s\n", method, why.c_str());
}

bool load_texture(ThreadCtx& t, std::uint32_t obj, SurfaceState* out) {
    if (obj == 0u || t.process == nullptr ||
        !t.process->com().is_interface(obj, "IDirect3DTexture9")) {
        return false;
    }
    const std::uint32_t ea = t.process->com().user_of(obj);
    return ea != 0u && internal_load(t, ea, kSurfaceMagic, out);
}

void release_entry_texture(ThreadCtx& t, std::uint32_t entry_ea) {
    if ((read_u32(t, entry_ea + kBeReserved) & 1u) == 0u) return;
    const std::uint32_t tex = read_u32(t, entry_ea + kBeTexture);
    const std::uint32_t serial = read_u32(t, entry_ea + kBeTextureSerial);
    write_u32(t, entry_ea + kBeReserved, 0u);
    if (tex == 0u) return;
    SurfaceState surface{};
    if (!load_texture(t, tex, &surface)) return;
    if (surface.serial != serial) return;  // object EA was recycled
    (void)t.process->com().release(t, tex);
}

void release_queued_textures(ThreadCtx& t, const SpriteState& s) {
    if (s.batch_ea == 0u || s.batch_count == 0u) return;
    if (!readable(t, s.batch_ea, s.batch_count * kBatchEntryBytes)) return;
    for (std::uint32_t i = 0; i < s.batch_count; ++i) {
        release_entry_texture(t, s.batch_ea + i * kBatchEntryBytes);
    }
}

bool reserve_batch(ThreadCtx& t, SpriteState& s, std::uint32_t state_ea,
                   std::uint32_t need) {
    if (need <= s.batch_capacity) return true;
    std::uint32_t cap = s.batch_capacity != 0u ? s.batch_capacity
                                              : kBatchCapacityInitial;
    while (cap < need) {
        if (cap >= kBatchCapacityMax) return false;
        cap *= 2u;
    }
    if (cap > kBatchCapacityMax) cap = kBatchCapacityMax;
    const std::uint32_t bytes = cap * kBatchEntryBytes;
    const std::uint32_t fresh = internal_alloc(t, bytes);
    if (fresh == 0u) return false;
    if (s.batch_ea != 0u && s.batch_count != 0u) {
        const std::uint32_t copy_bytes = s.batch_count * kBatchEntryBytes;
        std::memcpy(t.process->memory().base() + fresh,
                    t.process->memory().base() + s.batch_ea, copy_bytes);
        internal_free(t, s.batch_ea);
    } else if (s.batch_ea != 0u) {
        internal_free(t, s.batch_ea);
    }
    s.batch_ea = fresh;
    s.batch_capacity = cap;
    internal_store(t, state_ea, s);
    return true;
}

bool current_target(ThreadCtx& t, const DeviceState& dev, SurfaceState* out) {
    const std::uint32_t obj = dev.render_targets[0] != 0u ? dev.render_targets[0]
                                                          : dev.backbuffer_obj;
    if (obj == 0u || !t.process->com().find(obj)) return false;
    const std::uint32_t ea = t.process->com().user_of(obj);
    return ea != 0u && internal_load(t, ea, kSurfaceMagic, out);
}

bool prepare_target(ThreadCtx& t, const DeviceState& dev, GpuRaster* gpu,
                    SurfaceState* target, std::uint8_t** base, std::string* why) {
    if (gpu == nullptr || !gpu->rasterActive()) {
        if (why) *why = "no active SDL_GPU raster backend";
        return false;
    }
    if (!current_target(t, dev, target) || target->pixels == 0u ||
        target->width == 0u || target->height == 0u) {
        if (why) *why = "color target state invalid";
        return false;
    }
    const SurfaceFormat fmt = surfaceFormatForD3d(target->format);
    if (fmt.bpp != 32u) {
        if (why) *why = "SDL_GPU target must be 32bpp";
        return false;
    }
    auto* pbase = t.process->memory().base() + target->pixels;
    if (!gpu->rasterPrepare(fmt, static_cast<int>(target->width),
                            static_cast<int>(target->height), why, pbase)) {
        return false;
    }
    if (!gpu->rasterSyncFromGuest(pbase, target->pitch,
                                  static_cast<int>(target->width),
                                  static_cast<int>(target->height), why)) {
        return false;
    }
    *base = pbase;
    return true;
}

// Composite the queued sprite entries.  entries_out / pixels_out are optional.
bool composite_batch(ThreadCtx& t, std::uint32_t state_ea, SpriteState& s,
                     std::uint32_t* entries_out, std::uint64_t* pixels_out,
                     std::string* why) {
    if (entries_out) *entries_out = 0u;
    if (pixels_out) *pixels_out = 0u;
    if (s.batch_count == 0u) return true;
    if (s.batch_ea == 0u ||
        !readable(t, s.batch_ea, s.batch_count * kBatchEntryBytes)) {
        if (why) *why = "sprite batch array invalid";
        return false;
    }
    if (!t.process->com().is_interface(s.device, "IDirect3DDevice9")) {
        if (why) *why = "sprite device is no longer alive";
        return false;
    }
    const std::uint32_t dev_ea = t.process->com().user_of(s.device);
    DeviceState dev{};
    if (dev_ea == 0u || !internal_load(t, dev_ea, kDevMagic, &dev)) {
        if (why) *why = "sprite device state invalid";
        return false;
    }
    GpuRaster* gpu = t.process->host().gpuRaster();
    SurfaceState target{};
    std::uint8_t* base = nullptr;
    if (!prepare_target(t, dev, gpu, &target, &base, why)) {
        release_queued_textures(t, s);
        s.batch_count = 0u;
        internal_store(t, state_ea, s);
        return false;
    }
    GpuRasterState gs;
    const bool alpha_blend_flag = (s.flags & kSpriteAlphaBlend) != 0u;
    if (!buildGpuRasterState(dev, static_cast<int>(target.width),
                             static_cast<int>(target.height), alpha_blend_flag,
                             &gs, why)) {
        log_warn("End", why ? *why : "sprite blend state unsupported");
        release_queued_textures(t, s);
        s.batch_count = 0u;
        internal_store(t, state_ea, s);
        return false;
    }
    gs.depth_test = false;
    gs.depth_write = false;
    gs.viewport_x = 0;
    gs.viewport_y = 0;
    gs.viewport_w = static_cast<int>(target.width);
    gs.viewport_h = static_cast<int>(target.height);
    gs.scissor_enabled = false;
    gs.scissor_x0 = 0;
    gs.scissor_y0 = 0;
    gs.scissor_x1 = static_cast<int>(target.width);
    gs.scissor_y1 = static_cast<int>(target.height);

    GpuSampler sampler;
    std::string sampler_err;
    bool sampler_ok = buildGpuSampler(dev, &sampler, &sampler_err);
    if (!sampler_ok) log_warn("End", sampler_err);

    std::uint32_t entries_done = 0;
    std::uint64_t written = 0;
    bool queued_any = false;
    std::string first_error;
    for (std::uint32_t i = 0; i < s.batch_count; ++i) {
        const std::uint32_t ea = s.batch_ea + i * kBatchEntryBytes;
        const std::uint32_t eflags = read_u32(t, ea + kBeFlags);
        const std::uint32_t texture = read_u32(t, ea + kBeTexture);
        if ((eflags & kBeHasSrcRect) == 0u) {
            release_entry_texture(t, ea);
            continue;
        }
        const std::int32_t left = static_cast<std::int32_t>(read_u32(t, ea + kBeSrc + 0));
        const std::int32_t top = static_cast<std::int32_t>(read_u32(t, ea + kBeSrc + 4));
        const std::int32_t right = static_cast<std::int32_t>(read_u32(t, ea + kBeSrc + 8));
        const std::int32_t bottom = static_cast<std::int32_t>(read_u32(t, ea + kBeSrc + 12));
        const double w = static_cast<double>(right - left);
        const double h = static_cast<double>(bottom - top);
        if (w <= 0.0 || h <= 0.0) {
            release_entry_texture(t, ea);
            continue;
        }
        double q[8];
        for (int k = 0; k < 8; ++k) {
            q[k] = static_cast<double>(read_f32(t, ea + kBeQuad + static_cast<std::uint32_t>(k) * 4u));
        }
        const double ux = (q[2] - q[0]) / w;
        const double uy = (q[3] - q[1]) / w;
        const double vx = (q[4] - q[0]) / h;
        const double vy = (q[5] - q[1]) / h;
        const double det = ux * vy - vx * uy;
        if (std::fabs(det) < 1e-12) {
            release_entry_texture(t, ea);
            continue;
        }
        double minx = q[0], maxx = q[0], miny = q[1], maxy = q[1];
        for (int k = 2; k < 8; k += 2) {
            minx = std::min(minx, q[k]); maxx = std::max(maxx, q[k]);
            miny = std::min(miny, q[k + 1]); maxy = std::max(maxy, q[k + 1]);
        }
        int ix0 = static_cast<int>(std::floor(minx));
        int iy0 = static_cast<int>(std::floor(miny));
        int ix1 = static_cast<int>(std::ceil(maxx));
        int iy1 = static_cast<int>(std::ceil(maxy));
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (ix1 > static_cast<int>(target.width)) ix1 = static_cast<int>(target.width);
        if (iy1 > static_cast<int>(target.height)) iy1 = static_cast<int>(target.height);
        if (ix1 <= ix0 || iy1 <= iy0) {
            ++entries_done;
            release_entry_texture(t, ea);
            continue;
        }
        const std::uint32_t color = read_u32(t, ea + kBeColor);
        const float cr = static_cast<float>((color >> 16) & 0xFFu) / 255.0f;
        const float cg = static_cast<float>((color >> 8) & 0xFFu) / 255.0f;
        const float cb = static_cast<float>(color & 0xFFu) / 255.0f;
        const float ca = static_cast<float>((color >> 24) & 0xFFu) / 255.0f;

        GpuRasterTexture gt{};
        bool has_texture = texture != 0u;
        float u0 = 0.0f, u1 = 1.0f, v0 = 0.0f, v1 = 1.0f;
        bool skip = false;
        if (has_texture) {
            SurfaceState ts{};
            if (!load_texture(t, texture, &ts)) {
                skip = true;
            } else {
                const std::uint32_t entry_serial = read_u32(t, ea + kBeTextureSerial);
                if (ts.serial != entry_serial || ts.device != s.device) {
                    skip = true;
                } else if (ts.pixels == 0u || ts.width == 0u || ts.height == 0u ||
                           ts.width > 16384u || ts.height > 16384u) {
                    skip = true;
                } else {
                    const SurfaceFormat tf = surfaceFormatForD3d(ts.format);
                    if (tf.bpp != 32u) {
                        skip = true;
                    } else if (left < 0 || top < 0 ||
                               right > static_cast<std::int32_t>(ts.width) ||
                               bottom > static_cast<std::int32_t>(ts.height)) {
                        skip = true;
                    } else if (t.process->memory().base() + ts.pixels == base) {
                        skip = true;  // render-target feedback loop
                    } else if (!sampler_ok) {
                        skip = true;
                    } else {
                        gt.pixels = t.process->memory().base() + ts.pixels;
                        gt.pitch = ts.pitch;
                        gt.width = static_cast<int>(ts.width);
                        gt.height = static_cast<int>(ts.height);
                        gt.format = tf;
                        gt.key = static_cast<const void*>(gt.pixels);
                        gt.generation = ts.content_version;
                        gt.serial = ts.serial;
                        gt.sampler = sampler;
                        u0 = static_cast<float>(left) / static_cast<float>(ts.width);
                        u1 = static_cast<float>(right) / static_cast<float>(ts.width);
                        v0 = static_cast<float>(top) / static_cast<float>(ts.height);
                        v1 = static_cast<float>(bottom) / static_cast<float>(ts.height);
                    }
                }
            }
        } else if (!sampler_ok) {
            // Untextured sprites sample a 1x1 white texture; a missing sampler
            // does not affect them.
            sampler = GpuSampler{};
            gt.sampler = sampler;
            gt.pixels = nullptr;
            gt.width = 1;
            gt.height = 1;
            gt.format = SurfaceFormat{};
            gt.serial = 0;
            gt.generation = 1;
            gt.key = nullptr;
        } else {
            gt.pixels = nullptr;
            gt.pitch = 0;
            gt.width = 1;
            gt.height = 1;
            gt.format = SurfaceFormat{};
            gt.serial = 0;
            gt.generation = 1;
            gt.key = nullptr;
            gt.sampler = sampler;
        }
        if (skip) {
            release_entry_texture(t, ea);
            continue;
        }
        if (!has_texture) {
            gt.sampler = sampler;
        }
        GpuRasterVertex verts[6];
        auto set = [&](int n, double x, double y, float u, float vv) {
            verts[n].x = static_cast<float>(x);
            verts[n].y = static_cast<float>(y);
            verts[n].z = 0.0f;
            verts[n].r = cr; verts[n].g = cg; verts[n].b = cb; verts[n].a = ca;
            verts[n].u = u; verts[n].v = vv; verts[n].invw = 1.0f;
        };
        set(0, q[0], q[1], u0, v0);
        set(1, q[2], q[3], u1, v0);
        set(2, q[4], q[5], u0, v1);
        set(3, q[2], q[3], u1, v0);
        set(4, q[6], q[7], u1, v1);
        set(5, q[4], q[5], u0, v1);
        std::string qerr;
        if (gpu->rasterQueue(verts, 6, &gt, gs, &qerr)) {
            queued_any = true;
            written += static_cast<std::uint64_t>(ix1 - ix0) *
                       static_cast<std::uint64_t>(iy1 - iy0);
        } else if (first_error.empty()) {
            first_error = qerr;
        }
        release_entry_texture(t, ea);
        ++entries_done;
    }
    if (queued_any) {
        std::string gerr;
        if (!gpu->rasterFlush(&gerr) ||
            !gpu->rasterSyncToGuest(base, target.pitch,
                                    static_cast<int>(target.width),
                                    static_cast<int>(target.height), &gerr)) {
            if (first_error.empty()) first_error = gerr;
        }
    }
    s.composed_pixels += static_cast<std::uint32_t>(written);
    s.batch_count = 0u;
    internal_store(t, state_ea, s);
    if (entries_out) *entries_out = entries_done;
    if (pixels_out) *pixels_out = written;
    if (!first_error.empty()) {
        if (why) *why = first_error;
        return false;
    }
    return true;
}

}  // namespace

bool createSpriteState(ThreadCtx& thread, std::uint32_t device_object,
                       std::uint32_t* out_state) {
    if (out_state) *out_state = 0u;
    if (thread.process == nullptr ||
        !thread.process->com().is_interface(device_object, "IDirect3DDevice9")) {
        return false;
    }
    const std::uint32_t state_ea = internal_alloc(thread, sizeof(SpriteState));
    if (state_ea == 0u) return false;
    const std::uint32_t batch = internal_alloc(thread,
        kBatchCapacityInitial * kBatchEntryBytes);
    if (batch == 0u) {
        internal_free(thread, state_ea);
        return false;
    }
    SpriteState s{};
    s.magic = kSpriteMagic;
    s.device = device_object;
    write_identity(s);
    s.batch_ea = batch;
    s.batch_capacity = kBatchCapacityInitial;
    internal_store(thread, state_ea, s);
    if (out_state) *out_state = state_ea;
    return true;
}

void destroySpriteState(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    SpriteState s{};
    if (!internal_load(thread, state_ea, kSpriteMagic, &s)) return;
    release_queued_textures(thread, s);
    s.magic = 0u;
    internal_store(thread, state_ea, s);
    if (s.batch_ea != 0u) internal_free(thread, s.batch_ea);
    internal_free(thread, state_ea);
}

std::uint32_t begin(ThreadCtx& thread, std::uint32_t state_ea,
                    std::uint32_t flags) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (s.drawing != 0u) return kInvalidCall;
    s.flags = flags;
    s.ignored_flags = flags & ~(kSpriteAlphaBlend | kSpriteDoNotSaveState);
    s.drawing = 1u;
    s.batch_count = 0u;
    s.begins += 1u;

    // Save/apply Begin(ALPHABLEND) render states (D3DX writes 1/5/6).
    s.saved_valid = 0u;
    if ((flags & kSpriteAlphaBlend) != 0u) {
        s.saved_alpha_blend_enable = s.saved_alpha_blend_enable;
        // device render states live in DeviceState, not SpriteState
    }
    internal_store(thread, state_ea, s);

    // Device state changes require loading/updating DeviceState.
    if (thread.process->com().is_interface(s.device, "IDirect3DDevice9")) {
        const std::uint32_t dev_ea = thread.process->com().user_of(s.device);
        DeviceState dev{};
        if (dev_ea != 0u && internal_load(thread, dev_ea, kDevMagic, &dev)) {
            if ((flags & kSpriteAlphaBlend) != 0u) {
                s.saved_alpha_blend_enable = dev.render_state[27];
                s.saved_src_blend = dev.render_state[19];
                s.saved_dst_blend = dev.render_state[20];
                s.saved_valid = 1u;
                dev.render_state[27] = 1u;
                dev.render_state[19] = 5u;
                dev.render_state[20] = 6u;
            }
            // MSDN ID3DXSprite::Begin sampler states for stage 0.
            if ((flags & kSpriteDoNotSaveState) == 0u) {
                const std::uint32_t types[8] = {1u, 2u, 5u, 6u, 7u, 9u, 8u, 10u};
                for (std::uint32_t i = 0; i < 8u; ++i) {
                    s.saved_sampler[i] = dev.sampler_state[0][types[i]];
                }
                s.saved_sampler_valid = 1u;
            } else {
                s.saved_sampler_valid = 0u;
            }
            dev.sampler_state[0][1] = 3u;   // ADDRESSU = CLAMP
            dev.sampler_state[0][2] = 3u;   // ADDRESSV = CLAMP
            dev.sampler_state[0][5] = 2u;   // MAGFILTER = LINEAR
            dev.sampler_state[0][6] = 2u;   // MINFILTER = LINEAR
            dev.sampler_state[0][7] = 2u;   // MIPFILTER = LINEAR
            dev.sampler_state[0][9] = 0u;   // MAXMIPLEVEL = 0
            dev.sampler_state[0][8] = 0u;   // MIPMAPLODBIAS = 0.0f bits
            dev.sampler_state[0][10] = 1u;  // MAXANISOTROPY = 1
            internal_store(thread, dev_ea, dev);
            s.ignored_flags = flags & ~(kSpriteAlphaBlend | kSpriteDoNotSaveState);
        }
    }
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t draw(ThreadCtx& thread, std::uint32_t state_ea,
                   std::uint32_t texture, std::uint32_t rect_ea,
                   std::uint32_t center_ea, std::uint32_t position_ea,
                   std::uint32_t color) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (s.drawing == 0u) return kInvalidCall;

    std::uint32_t tex_w = 0u, tex_h = 0u, tex_serial = 0u;
    bool take_ref = false;
    if (texture != 0u) {
        SurfaceState ts{};
        if (!load_texture(thread, texture, &ts)) return kFail;
        if (ts.device != s.device) return kInvalidCall;
        tex_w = ts.width;
        tex_h = ts.height;
        tex_serial = ts.serial;
        if ((s.flags & kSpriteDoNotAddRefTexture) == 0u) {
            if (thread.process->com().add_ref(thread, texture) == 0u) return kFail;
            take_ref = true;
        }
    }
    std::uint32_t eflags = 0u;
    std::int32_t left = 0, top = 0, right = 0, bottom = 0;
    if (rect_ea == 0u) {
        if (texture == 0u) {
            std::fprintf(stderr,
                         "[d3dx9] fatal: ID3DXSprite::Draw(NULL, NULL) has no "
                         "source dimensions\n");
            std::abort();
        }
        eflags |= kBeHasSrcRect;
        left = 0; top = 0;
        right = static_cast<std::int32_t>(tex_w);
        bottom = static_cast<std::int32_t>(tex_h);
    } else {
        if (!readable(thread, rect_ea, 16u)) {
            if (take_ref) (void)thread.process->com().release(thread, texture);
            return kInvalidCall;
        }
        eflags |= kBeHasSrcRect;
        left = static_cast<std::int32_t>(read_u32(thread, rect_ea + 0));
        top = static_cast<std::int32_t>(read_u32(thread, rect_ea + 4));
        right = static_cast<std::int32_t>(read_u32(thread, rect_ea + 8));
        bottom = static_cast<std::int32_t>(read_u32(thread, rect_ea + 12));
    }
    if (right <= left || bottom <= top) {
        if (take_ref) (void)thread.process->com().release(thread, texture);
        return kSOk;
    }
    float center[3] = {0, 0, 0};
    float position[3] = {0, 0, 0};
    if (center_ea != 0u) {
        if (!readable(thread, center_ea, 12u)) {
            if (take_ref) (void)thread.process->com().release(thread, texture);
            return kInvalidCall;
        }
        eflags |= kBeHasCenter;
        for (int i = 0; i < 3; ++i)
            center[i] = read_f32(thread, center_ea + static_cast<std::uint32_t>(i) * 4u);
    }
    if (position_ea != 0u) {
        if (!readable(thread, position_ea, 12u)) {
            if (take_ref) (void)thread.process->com().release(thread, texture);
            return kInvalidCall;
        }
        eflags |= kBeHasPosition;
        for (int i = 0; i < 3; ++i)
            position[i] = read_f32(thread, position_ea + static_cast<std::uint32_t>(i) * 4u);
    }

    if (!reserve_batch(thread, s, state_ea, s.batch_count + 1u)) {
        if (take_ref) (void)thread.process->com().release(thread, texture);
        return kFail;
    }
    const std::uint32_t ea = s.batch_ea + s.batch_count * kBatchEntryBytes;
    const double ax = static_cast<double>(position[0]) - static_cast<double>(center[0]);
    const double ay = static_cast<double>(position[1]) - static_cast<double>(center[1]);
    const double az = static_cast<double>(position[2]) - static_cast<double>(center[2]);
    const double w = static_cast<double>(right - left);
    const double h = static_cast<double>(bottom - top);
    double md[16];
    for (int i = 0; i < 16; ++i) md[i] = static_cast<double>(bits_float(s.matrix[i]));
    auto mul_row = [&](double x, double y, double z, double ww, double* out) {
        out[0] = x * md[0] + y * md[4] + z * md[8] + ww * md[12];
        out[1] = x * md[1] + y * md[5] + z * md[9] + ww * md[13];
        out[2] = x * md[2] + y * md[6] + z * md[10] + ww * md[14];
        out[3] = x * md[3] + y * md[7] + z * md[11] + ww * md[15];
    };
    double p0[4], ua[4], va[4];
    mul_row(ax, ay, az, 1.0, p0);
    mul_row(w, 0.0, 0.0, 0.0, ua);
    mul_row(0.0, h, 0.0, 0.0, va);
    const double x0 = p0[0] - 0.5;
    const double y0 = p0[1] - 0.5;
    const double x1 = x0 + ua[0];
    const double y1 = y0 + ua[1];
    const double x2 = x0 + va[0];
    const double y2 = y0 + va[1];
    const double x3 = x1 + va[0];
    const double y3 = y1 + va[1];

    write_u32(thread, ea + kBeTexture, texture);
    write_u32(thread, ea + kBeFlags, eflags);
    write_u32(thread, ea + kBeSrc + 0, static_cast<std::uint32_t>(left));
    write_u32(thread, ea + kBeSrc + 4, static_cast<std::uint32_t>(top));
    write_u32(thread, ea + kBeSrc + 8, static_cast<std::uint32_t>(right));
    write_u32(thread, ea + kBeSrc + 12, static_cast<std::uint32_t>(bottom));
    const double quad[8] = {x0, y0, x1, y1, x2, y2, x3, y3};
    for (int i = 0; i < 8; ++i) {
        write_f32(thread, ea + kBeQuad + static_cast<std::uint32_t>(i) * 4u,
                  static_cast<float>(quad[i]));
    }
    write_u32(thread, ea + kBeColor, color);
    write_u32(thread, ea + kBeReserved, take_ref ? 1u : 0u);
    write_u32(thread, ea + kBeTextureSerial, tex_serial);
    s.batch_count += 1u;
    s.draws += 1u;
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t flush(ThreadCtx& thread, std::uint32_t state_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (s.drawing == 0u) return kInvalidCall;
    std::string why;
    if (!composite_batch(thread, state_ea, s, nullptr, nullptr, &why)) {
        log_warn("Flush", why);
        return kFail;
    }
    s.flushes += 1u;
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t end(ThreadCtx& thread, std::uint32_t state_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (s.drawing == 0u && s.batch_count == 0u) return kSOk;
    std::string why;
    if (!composite_batch(thread, state_ea, s, nullptr, nullptr, &why)) {
        log_warn("End", why);
        return kFail;
    }
    if (s.saved_valid != 0u) {
        if (thread.process->com().is_interface(s.device, "IDirect3DDevice9")) {
            const std::uint32_t dev_ea = thread.process->com().user_of(s.device);
            DeviceState dev{};
            if (dev_ea != 0u && internal_load(thread, dev_ea, kDevMagic, &dev)) {
                dev.render_state[27] = s.saved_alpha_blend_enable;
                dev.render_state[19] = s.saved_src_blend;
                dev.render_state[20] = s.saved_dst_blend;
                internal_store(thread, dev_ea, dev);
            }
        }
        s.saved_valid = 0u;
    }
    if (s.saved_sampler_valid != 0u) {
        if (thread.process->com().is_interface(s.device, "IDirect3DDevice9")) {
            const std::uint32_t dev_ea = thread.process->com().user_of(s.device);
            DeviceState dev{};
            if (dev_ea != 0u && internal_load(thread, dev_ea, kDevMagic, &dev)) {
                const std::uint32_t types[8] = {1u, 2u, 5u, 6u, 7u, 9u, 8u, 10u};
                for (std::uint32_t i = 0; i < 8u; ++i) {
                    dev.sampler_state[0][types[i]] = s.saved_sampler[i];
                }
                internal_store(thread, dev_ea, dev);
            }
        }
        s.saved_sampler_valid = 0u;
    }
    s.drawing = 0u;
    s.batch_count = 0u;
    s.ends += 1u;
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t setTransform(ThreadCtx& thread, std::uint32_t state_ea,
                           std::uint32_t matrix_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (matrix_ea == 0u) {
        write_identity(s);
        internal_store(thread, state_ea, s);
        return kSOk;
    }
    if (!readable(thread, matrix_ea, 64u)) return kInvalidCall;
    std::memcpy(s.matrix, thread.process->memory().base() + matrix_ea, 64u);
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t getTransform(ThreadCtx& thread, std::uint32_t state_ea,
                           std::uint32_t matrix_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (!readable(thread, matrix_ea, 64u)) return kInvalidCall;
    std::memcpy(thread.process->memory().base() + matrix_ea, s.matrix, 64u);
    return kSOk;
}

std::uint32_t onLostDevice(ThreadCtx& thread, std::uint32_t state_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    if (thread.process != nullptr) {
        GpuRaster* gpu = thread.process->host().gpuRaster();
        if (gpu != nullptr && gpu->rasterActive()) {
            std::string err;
            (void)gpu->rasterFlush(&err);
        }
    }
    release_queued_textures(thread, s);
    s.batch_count = 0u;
    s.drawing = 0u;
    s.lost += 1u;
    internal_store(thread, state_ea, s);
    return kSOk;
}

std::uint32_t onResetDevice(ThreadCtx& thread, std::uint32_t state_ea) {
    SpriteState s{};
    if (!load_sprite(thread, state_ea, &s)) return kInvalidCall;
    s.resets += 1u;
    internal_store(thread, state_ea, s);
    return kSOk;
}

}  // namespace age::runtime::win32::d3dx9
