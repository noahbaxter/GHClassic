#include "host/scene_renderer.h"

#include "dev/draw_dump.h"
#include "host/log.h"
#include "host/mesh_push.h"
#include "milo/layout.h"
#include "render/camera.h"
#include "render/vector_fonts.h"
#include "settings/settings.h"
#include "settings/video_options.h"

#include <vk_mem_alloc.h>

#include "mesh_frag.h"
#include "mesh_vert.h"
#include "motion_frag.h"
#include "motion_vert.h"
#include "post_frag.h"
#include "post_ms_frag.h"
#include "post_vert.h"
#include "x360_frag.h"
#include "x360_vert.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <unordered_map>

namespace gh2
{
    namespace
    {
        constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
        // Frames a GPU resource must outlive its last use by.
        constexpr uint64_t kRetireAfter = 3;
        // How long a mesh or texture stays on the GPU unused: a camera cut
        // takes the crowd and set out of view and back within seconds, and
        // each return would otherwise allocate and upload all of it
        // mid-frame. In time, not frames: a frame count is shorter the higher
        // the frame rate.
        using Clock = std::chrono::steady_clock;
        constexpr auto kEvictAfter = std::chrono::seconds(60);
        constexpr uint64_t kScanEvery = 8;     // frames between walks of the caches
        // How long a frame spends at most uploading what a song loading
        // behind the menus will draw (Frame::ahead), past which it starts
        // nothing more: a 360 venue's 150 MB over half a second or so.
        constexpr auto kAheadTime = std::chrono::milliseconds(3);

        // Each frame writes its bones and lighting to its own slot's buffer,
        // so a slot is reused only after its frame has retired.
        constexpr uint32_t kFrameSlots = kRetireAfter + 1u;
        constexpr uint32_t kMinFrameData = 1024u; // vec4s
        // A draw's lighting block: ambient, three light colours, then the
        // three directions to the lights in the mesh's own space.
        constexpr uint32_t kLightingVec4s = 7u;
        // A draw's environ tex gen block: see writeEnvTexGen.
        constexpr uint32_t kEnvTexGenVec4s = 4u;
        // A draw's fog block: (start, end), then the colour.
        constexpr uint32_t kFogVec4s = 2u;
        // An x360 draw's block in place of the lighting block: see
        // writeShading.
        constexpr uint32_t kShadingVec4s = 22u;
        constexpr VkFormat kShadowFormat = VK_FORMAT_D32_SFLOAT;
        // The x360 shading's colour target: the 360's lit colour runs 0 to 4.
        constexpr VkFormat kHdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
        // Room for this many live x360 materials' map sets.
        constexpr uint32_t kMaxShadings = 2048;
        // The post stage's passes a frame, each with its own sources: bloom
        // extract, two downsamples, two blurs, the world's last, depth of
        // field's low picture, its two blurs and its mix, the scene joined
        // to the frames before it, the scene's samples into one, and the
        // finished frame's gamma ramp.
        constexpr uint32_t kPostPasses = 13u;

        // By blend, z mode, alpha write and dest alpha test.
        constexpr uint32_t kPipelineCount =
            static_cast<uint32_t>(milo::mat::kBlendCount) * static_cast<uint32_t>(milo::mat::kZModeCount) * 4u;

        // The GS's ALPHA_1 for each blend, as PsMat::Update sets it.
        //
        // The alpha written is what a rendered texture's cards are cut by.
        // FBA sets the alpha bit of every pixel a material without
        // alpha_write draws (PsMat::Select 0x3d8498), so a blended pixel
        // keeps the larger of its alpha and what is there, and one that is
        // not blended is written as 1 (kFlagSetAlpha).
        VkPipelineColorBlendAttachmentState blendState(uint32_t blend, bool alphaWrite)
        {
            VkPipelineColorBlendAttachmentState state{};
            state.blendEnable = VK_TRUE;
            state.colorBlendOp = VK_BLEND_OP_ADD;
            state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            state.dstAlphaBlendFactor = alphaWrite ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
            state.alphaBlendOp = alphaWrite ? VK_BLEND_OP_ADD : VK_BLEND_OP_MAX;
            state.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                   VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            switch (blend)
            {
            case milo::mat::kBlendDest:
                state.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
                state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
                state.alphaBlendOp = VK_BLEND_OP_ADD;
                break;
            case milo::mat::kBlendSrc:
                state.blendEnable = VK_FALSE;
                break;
            case milo::mat::kBlendAdd:
                state.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                break;
            case milo::mat::kBlendSrcAlphaAdd:
                state.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                break;
            case milo::mat::kBlendSubtract:
                state.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                state.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
                break;
            case milo::mat::kBlendMultiply:
                state.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
                break;
            default: // kBlendSrcAlpha
                state.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
                state.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
                break;
            }
            return state;
        }

        // The GS's ZTST and ZMSK for each z mode. Depth is reversed like the
        // GS's, nearer is larger.
        //
        // The stencil is the top bit of the frame buffer's alpha, the one a
        // 16-bit buffer has. FBA sets it on every pixel a material draws
        // unless the material has alpha_write, whose own alpha (0.99 on the
        // highway's) then leaves it clear. DATE draws only where it is clear.
        VkPipelineDepthStencilStateCreateInfo depthState(uint32_t zMode, bool alphaWrite, bool destAlphaTest)
        {
            VkPipelineDepthStencilStateCreateInfo state{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            state.stencilTestEnable = VK_TRUE;
            state.front.failOp = VK_STENCIL_OP_KEEP;
            state.front.depthFailOp = VK_STENCIL_OP_KEEP;
            state.front.compareOp = destAlphaTest ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_ALWAYS;
            state.front.compareMask = 1u;
            state.front.writeMask = 1u;
            // A tested pixel's bit is clear, so setting it is one up.
            state.front.reference = destAlphaTest ? 0u : 1u;
            state.front.passOp = alphaWrite      ? VK_STENCIL_OP_ZERO
                                 : destAlphaTest ? VK_STENCIL_OP_INCREMENT_AND_CLAMP
                                                 : VK_STENCIL_OP_REPLACE;
            state.back = state.front;
            state.depthTestEnable = VK_TRUE;
            switch (zMode)
            {
            case milo::mat::kZDisable:
                state.depthCompareOp = VK_COMPARE_OP_ALWAYS;
                break;
            case milo::mat::kZTransparent:
                state.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
                break;
            case milo::mat::kZForce:
                state.depthCompareOp = VK_COMPARE_OP_ALWAYS;
                state.depthWriteEnable = VK_TRUE;
                break;
            case milo::mat::kZDecal:
                state.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
                state.depthWriteEnable = VK_TRUE;
                break;
            default: // kZNormal
                state.depthCompareOp = VK_COMPARE_OP_GREATER;
                state.depthWriteEnable = VK_TRUE;
                break;
            }
            return state;
        }

        struct GpuMesh
        {
            std::shared_ptr<const MeshData> source; // keeps the key alive
            VkBuffer vertices = VK_NULL_HANDLE;
            VmaAllocation vertexMemory = VK_NULL_HANDLE;
            VkBuffer indices = VK_NULL_HANDLE;
            VmaAllocation indexMemory = VK_NULL_HANDLE;
            uint32_t indexCount = 0;
            uint64_t lastUsed = 0;
            Clock::time_point lastSeen{}; // as of the frame that last used it
            // Four floats a vert (buildTangents), made when a normal-mapped
            // x360 draw first takes the mesh.
            VkBuffer tangents = VK_NULL_HANDLE;
            VmaAllocation tangentMemory = VK_NULL_HANDLE;
        };

        // A frame's transient meshes, back to back, in a buffer that frame
        // slot keeps: reused once the slot's frame has retired, grown (never
        // shrunk) before anything binds it.
        struct TransientSlot
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation memory = VK_NULL_HANDLE;
            uint8_t *mapped = nullptr;
            VkDeviceSize capacity = 0;
        };
        constexpr VkDeviceSize kMinTransientBytes = 4ull << 20;

        // Where a draw's geometry is bound from, whichever kind its mesh is.
        // Without a normal map the tangent stream is never read, so the
        // verts stand in for it.
        struct MeshBinding
        {
            VkBuffer vertices = VK_NULL_HANDLE;
            VkDeviceSize vertexOffset = 0;
            VkBuffer indices = VK_NULL_HANDLE;
            VkDeviceSize indexOffset = 0;
            uint32_t indexCount = 0;
            VkBuffer tangents = VK_NULL_HANDLE;
            VkDeviceSize tangentOffset = 0;
            bool mapped = false; // a transient mesh's: some draw of it has a normal map
        };

        // An x360 material's maps as x360.frag's set 2 takes them.
        struct GpuShading
        {
            std::shared_ptr<const Shading> source; // keeps the key alive
            VkDescriptorSet set = VK_NULL_HANDLE;
            VkImageView views[5]{}; // what the set was written with
            uint64_t lastUsed = 0;
        };

        struct GpuTexture
        {
            std::shared_ptr<const TextureData> source; // keeps the key alive
            VkImage image = VK_NULL_HANDLE;
            VmaAllocation memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            VkDescriptorSet sets[2]{}; // clamped, wrapped
            VkBuffer staging = VK_NULL_HANDLE;
            VmaAllocation stagingMemory = VK_NULL_HANDLE;
            uint64_t uploaded = 0;
            uint64_t lastUsed = 0;
            Clock::time_point lastSeen{}; // as of the frame that last used it
        };

        // One image a camera drew into: a rendered RndTex as it stood after
        // one run of draws. A target drawn, sampled, then drawn again within
        // a frame is two of these, so each sampler reads the one current at
        // its place in draw order: the crowd renders each character type into
        // one sheet in turn, drawing that type's cards between.
        struct TargetImage
        {
            VkImage color = VK_NULL_HANDLE;
            VmaAllocation colorMemory = VK_NULL_HANDLE;
            VkImageView colorView = VK_NULL_HANDLE;
            // The first level alone, which is drawn into; the rest are
            // filled from it (fillTargetLevels).
            VkImageView baseView = VK_NULL_HANDLE;
            uint32_t levels = 1;
            VkImage depth = VK_NULL_HANDLE;
            VmaAllocation depthMemory = VK_NULL_HANDLE;
            VkImageView depthView = VK_NULL_HANDLE;
            // Multisampled colour, resolved into `color`; none at one sample.
            VkImage msaa = VK_NULL_HANDLE;
            VmaAllocation msaaMemory = VK_NULL_HANDLE;
            VkImageView msaaView = VK_NULL_HANDLE;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            VkDescriptorSet sets[2]{}; // clamped, wrapped
            uint32_t width = 0;
            uint32_t height = 0;
            bool copied = false; // filled by a screen copy: colour only
            uint64_t lastUsed = 0;
            Clock::time_point lastSeen{}; // as of the frame that last drew it
        };

        // Room for this many live textures before the pool refuses.
        constexpr uint32_t kMaxTextures = 4096;

        struct FrameDataSlot
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VmaAllocation memory = VK_NULL_HANDLE;
            Vec4 *mapped = nullptr;
            uint32_t capacity = 0; // vec4s
            VkDescriptorSet set = VK_NULL_HANDLE;
        };

        // The lighting program a draw runs. PsMat::Update counts a material
        // lit when it has use_environ or is not prelit (0x19d12c). Select
        // passes the environ's program for use_environ, else 0x7c5 with
        // use_environ clear, which stores the material colour, clamped to 1,
        // to every vert (0x3e58). An unlit material, prelit alone, runs 0x614:
        // the vertex colour as it is.
        uint32_t colorMode(const DrawCall &draw)
        {
            if (!draw.material.useEnviron)
                return draw.material.prelit ? kColorVertex : kColorMaterial;
            if (draw.environment.kind == Environ::kPoint)
                return kColorPoint;
            return draw.environment.kind == Environ::kDirectional ? kColorDirectional : kColorAmbient;
        }

        // Ambient (w 1), the three light colours (w 0, unused slots black),
        // then each light's direction taken into the mesh's space through the
        // rows of its lighting matrix, as the directional program does before
        // its loop (0x3788..0x37c8): d = n . direction.
        //
        // A point light fills the same block as the point program reads it
        // (0x21b0..0x2238): its colour in [1], its position taken relative to
        // the mesh's origin (qw679) and into the mesh's space through the rows
        // in [4] with -1/range in w, and range squared in [5] w.
        void writeLighting(const DrawCall &draw, Vec4 *out)
        {
            const Environ &e = draw.environment;
            out[0] = {{e.ambient[0], e.ambient[1], e.ambient[2], 1.0f}};
            if (e.kind == Environ::kPoint)
            {
                out[1] = {{e.color[0][0], e.color[0][1], e.color[0][2], 0.0f}};
                out[2] = out[3] = out[6] = {{0.0f, 0.0f, 0.0f, 0.0f}};
                float rel[3];
                for (uint32_t c = 0; c < 3; ++c)
                    rel[c] = e.position[c] - draw.lightWorld[12 + c];
                Vec4 local{{0.0f, 0.0f, 0.0f, e.range != 0.0f ? -1.0f / e.range : 0.0f}};
                for (uint32_t row = 0; row < 3; ++row)
                    local.v[row] = draw.lightWorld[row * 4 + 0] * rel[0] + draw.lightWorld[row * 4 + 1] * rel[1] +
                                   draw.lightWorld[row * 4 + 2] * rel[2];
                out[4] = local;
                out[5] = {{0.0f, 0.0f, 0.0f, e.range * e.range}};
                return;
            }
            for (uint32_t i = 0; i < 3; ++i)
            {
                const bool present = i < e.lightCount;
                out[1 + i] = {{present ? e.color[i][0] : 0.0f, present ? e.color[i][1] : 0.0f,
                               present ? e.color[i][2] : 0.0f, 0.0f}};
                Vec4 direction{{0.0f, 0.0f, 0.0f, 0.0f}};
                if (present)
                    for (uint32_t row = 0; row < 3; ++row)
                        direction.v[row] = draw.lightWorld[row * 4 + 0] * e.toLight[i][0] +
                                           draw.lightWorld[row * 4 + 1] * e.toLight[i][1] +
                                           draw.lightWorld[row * 4 + 2] * e.toLight[i][2];
                out[4 + i] = direction;
            }
        }

        // Program 0x139, the environ tex gen (0x09c8..0x0bd8), takes the vert
        // and its normal through the lighting matrix W (qw676..679) and then
        // the material's rows M (qw691..693), the eye (qw698) through M alone,
        // and reflects the vert-to-eye vector about the normal:
        //   v = E.M - (p.W).M,  n' = n.W.M,  r = 2n'(n'.v) - v
        //   uv = r.xy * 0.5 / |v| + (0.5, 0.5)
        // The block holds W.M as three rows, then (E - W's position).M, so
        // v = [3] - p.[0..2].
        void writeEnvTexGen(const DrawCall &draw, const float eye[3], Vec4 *out)
        {
            const Matrix &w = draw.lightWorld;
            const float(&m)[3][3] = draw.material.envRows;
            for (uint32_t r = 0; r < 3; ++r)
            {
                out[r] = {{0.0f, 0.0f, 0.0f, 0.0f}};
                for (uint32_t c = 0; c < 3; ++c)
                    out[r].v[c] = w[r * 4 + 0] * m[0][c] + w[r * 4 + 1] * m[1][c] + w[r * 4 + 2] * m[2][c];
            }
            out[3] = {{0.0f, 0.0f, 0.0f, 0.0f}};
            for (uint32_t c = 0; c < 3; ++c)
                for (uint32_t k = 0; k < 3; ++k)
                    out[3].v[c] += (eye[k] - w[12 + k]) * m[k][c];
            // w: what the normal is scaled back by, the matrix's own scale,
            // where the position keeps it (a guitar drawn at 5 times its
            // size reflects wildly otherwise, gh1/screens.cpp's store).
            const float length = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            out[3].v[3] = length > 1e-6f ? 1.0f / length : 1.0f;
        }

        // Program 0x410, the projected tex gen (0x2080..0x21b0), takes the
        // vert through the lighting matrix W (qw676..679) and the material's
        // rows and offset M (qw691..694), and keeps x and y:
        //   uv = ((p.W).M).xy
        // The block holds W.M as three rows, then W's position through M.
        void writeProjTexGen(const DrawCall &draw, Vec4 *out)
        {
            const Matrix &w = draw.lightWorld;
            const float(&m)[4][3] = draw.material.projRows;
            for (uint32_t r = 0; r < 4; ++r)
            {
                out[r] = {{0.0f, 0.0f, 0.0f, 0.0f}};
                for (uint32_t c = 0; c < 3; ++c)
                    out[r].v[c] = w[r * 4 + 0] * m[0][c] + w[r * 4 + 1] * m[1][c] + w[r * 4 + 2] * m[2][c] +
                                  (r == 3 ? m[3][c] : 0.0f);
            }
        }

        // Program 0x347, the sphere tex gen (0x347..0x368), takes the normal
        // through the lighting matrix's rotation W (qw676..678) and the rows
        // G (qw691..693), keeps x and y and adds the offset (qw694):
        //   uv = (n.W.G).xy + offset
        // The block holds W.G as three rows, then the offset.
        void writeSphereTexGen(const DrawCall &draw, Vec4 *out)
        {
            const Matrix &w = draw.lightWorld;
            const float(&g)[4][3] = draw.material.sphereRows;
            for (uint32_t r = 0; r < 3; ++r)
            {
                out[r] = {{0.0f, 0.0f, 0.0f, 0.0f}};
                for (uint32_t c = 0; c < 3; ++c)
                    out[r].v[c] = w[r * 4 + 0] * g[0][c] + w[r * 4 + 1] * g[1][c] + w[r * 4 + 2] * g[2][c];
            }
            out[3] = {{g[3][0], g[3][1], g[3][2], 0.0f}};
        }

        // Whether x360 shading draws this pass: a converted 360 Mat's, with
        // a plain, transformed, projected or reflected uv, its particles and
        // flares too: every 360 Mat that 8 venues, 9 characters and the
        // track draw. The PS2's scenes (HUD, menus) keep the PS2's shading,
        // whose rigs are set for its range; so do the PS2's sphere tex gen
        // and rendered textures.
        bool shadedX360(const DrawCall &draw)
        {
            const Material &m = draw.material;
            const bool plainUv = m.texGen == milo::mat::kTexGenNone || m.texGen == milo::mat::kTexGenXfm ||
                                 m.texGen == milo::mat::kTexGenXfmOrigin ||
                                 m.texGen == milo::mat::kTexGenProjected || m.texGen == milo::mat::kTexGenEnviron;
            // An unlit Mat too: the 360 draws it with the same shader, its
            // ambient 1, so nothing holds its colour at 1 (intensify takes
            // it to 2), and one that adds has none of the GS's HIGHLIGHT
            // texturing (the glow cards on lamps, signs and bulbs).
            return m.shading && plainUv && !m.sphere && !m.spread && m.renderTarget == 0u;
        }

        // The blend an x360 draw is made with. Under an environ that fades
        // with distance a Mat that does not blend fades its alpha all the
        // same: the track's board and side rails are src on the 360's disc
        // and src alpha in two Xenia frames, their keys FADE_OUT 1.
        uint32_t fadedBlend(const DrawCall &draw)
        {
            const Environ &under = draw.environment;
            const bool fades = under.fade && under.fadeEnd > under.fadeStart;
            return fades && draw.material.blend == milo::mat::kBlendSrc ? milo::mat::kBlendSrcAlpha
                                                                        : draw.material.blend;
        }

        // The x360 block: the world transform's rows (unused when skinned),
        // the eye, the environ's ambient, then the lights' count and kind
        // (x, and y 1 for point lights), each light's world direction to it
        // or its position with one over its range in w, each light's colour,
        // the material's specular colour and power, its glow multiplier and
        // the diffuse map's intensity (standard.fx's gMultipliers), and the
        // view and projection of the shadow map the draw is lit under, if
        // any (gWorldToLightProj before its move to texture coordinates),
        // and the environ's fog.
        void writeShading(const DrawCall &draw, const float eye[3], const Matrix *shadow, Vec4 *out)
        {
            for (uint32_t row = 0; row < 4; ++row)
                out[15 + row] = shadow ? Vec4{{(*shadow)[row * 4 + 0], (*shadow)[row * 4 + 1], (*shadow)[row * 4 + 2],
                                               (*shadow)[row * 4 + 3]}}
                                       : Vec4{{0.0f, 0.0f, 0.0f, 0.0f}};
            for (uint32_t row = 0; row < 4; ++row)
                out[row] = {{draw.world[row * 4 + 0], draw.world[row * 4 + 1], draw.world[row * 4 + 2],
                             draw.world[row * 4 + 3]}};
            out[4] = {{eye[0], eye[1], eye[2], 1.0f}};
            // A Mat outside the environ has no lights and its colour in full.
            static const Environ kUnlit{Environ::kAmbient, {1.0f, 1.0f, 1.0f}};
            const Environ &e = draw.material.useEnviron ? draw.environment : kUnlit;
            out[5] = {{e.ambient[0], e.ambient[1], e.ambient[2], 1.0f}};
            const bool point = e.kind == Environ::kPoint;
            const uint32_t count = point ? e.pointCount : e.kind == Environ::kDirectional ? e.lightCount : 0u;
            out[6] = {{static_cast<float>(count), point ? 1.0f : 0.0f, 0.0f, 0.0f}};
            for (uint32_t i = 0; i < 3; ++i)
            {
                const bool present = i < count;
                if (point)
                {
                    const float range = e.pointRange[i];
                    out[7 + i] = {{e.pointPosition[i][0], e.pointPosition[i][1], e.pointPosition[i][2],
                                   range > 0.0f ? 1.0f / range : 0.0f}};
                    out[10 + i] = {{e.pointColor[i][0], e.pointColor[i][1], e.pointColor[i][2], 0.0f}};
                }
                else
                {
                    out[7 + i] = {{e.toLight[i][0], e.toLight[i][1], e.toLight[i][2], 0.0f}};
                    out[10 + i] = {{e.color[i][0], e.color[i][1], e.color[i][2], 0.0f}};
                }
                if (!present)
                    out[10 + i] = {{0.0f, 0.0f, 0.0f, 0.0f}};
            }
            // An x360 draw has its Mat's shading (shadedX360).
            const Shading &shading = *draw.material.shading;
            out[13] = {{shading.specularColor[0], shading.specularColor[1], shading.specularColor[2],
                        shading.specularColor[3]}};
            // Intensity is 2 for a Mat with intensify, as 22 draws of a Xenia
            // frame have it.
            out[14] = {{shading.emissive, draw.material.intensify ? 2.0f : 1.0f, 0.0f, 0.0f}};
            // gFogRange: the fog's end and one over its length, then whether
            // there is any; and gFogColor.
            const bool fog = e.fog && e.fogEnd > e.fogStart;
            out[19] = {{e.fogEnd, fog ? 1.0f / (e.fogEnd - e.fogStart) : 0.0f, fog ? 1.0f : 0.0f, 0.0f}};
            out[20] = {{e.fogColor[0], e.fogColor[1], e.fogColor[2], e.fogColor[3]}};
            // gFadeRange, from the environ the draw was made under whether
            // or not its Mat is lit by it (the track's unlit gems fade):
            // the fade's end and one over its length, then which way it
            // goes, as the 360's shader keys have it on a frame of battle.
            // A blended draw's alpha goes (FADE_OUT 1), an added one's
            // colour (2), and one not blended has nothing to fade into.
            const Environ &under = draw.environment;
            const uint32_t blend = fadedBlend(draw);
            const float way = !under.fade || under.fadeEnd <= under.fadeStart ? 0.0f
                              : blend == milo::mat::kBlendSrcAlpha            ? 1.0f
                              : blend == milo::mat::kBlendAdd || blend == milo::mat::kBlendSrcAlphaAdd ? 2.0f
                                                                                                       : 0.0f;
            out[21] = {{under.fadeEnd, way != 0.0f ? 1.0f / (under.fadeEnd - under.fadeStart) : 0.0f, way, 0.0f}};
        }

        // The tangents the 360 builds for a normal-mapped mesh at load,
        // which its file does not hold (.planning/gh2x-look/tools/trace/
        // tangents.py, to 1e-6 of a captured draw's): each triangle's dP/du,
        // made orthogonal to each corner's normal and unit length, summed at
        // the vertex, made orthogonal and unit length again; w is the sign
        // that makes cross(N, T) * w follow dP/dv.
        std::vector<float> buildTangents(const MeshData &mesh)
        {
            const size_t count = mesh.verts.size();
            std::vector<std::array<double, 3>> sumT(count, {0.0, 0.0, 0.0});
            std::vector<std::array<double, 3>> sumB(count, {0.0, 0.0, 0.0});
            using V = std::array<double, 3>;
            const auto dotOf = [](const V &a, const V &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
            const auto unit = [&](const V &a)
            {
                const double length = std::max(std::sqrt(dotOf(a, a)), 1e-20);
                return V{a[0] / length, a[1] / length, a[2] / length};
            };
            const auto off = [&](const V &a, const V &n)
            {
                const double d = dotOf(a, n);
                return V{a[0] - n[0] * d, a[1] - n[1] * d, a[2] - n[2] * d};
            };
            std::vector<V> normals(count);
            for (size_t v = 0; v < count; ++v)
                normals[v] = unit({mesh.verts[v].normal[0], mesh.verts[v].normal[1], mesh.verts[v].normal[2]});
            for (size_t f = 0; f + 2u < mesh.indices.size(); f += 3u)
            {
                const uint16_t corner[3] = {mesh.indices[f], mesh.indices[f + 1u], mesh.indices[f + 2u]};
                if (corner[0] >= count || corner[1] >= count || corner[2] >= count)
                    continue;
                const Vertex &a = mesh.verts[corner[0]], &b = mesh.verts[corner[1]], &c = mesh.verts[corner[2]];
                V e1, e2;
                for (int i = 0; i < 3; ++i)
                {
                    e1[i] = static_cast<double>(b.pos[i]) - a.pos[i];
                    e2[i] = static_cast<double>(c.pos[i]) - a.pos[i];
                }
                const double d1u = static_cast<double>(b.uv[0]) - a.uv[0], d1v = static_cast<double>(b.uv[1]) - a.uv[1];
                const double d2u = static_cast<double>(c.uv[0]) - a.uv[0], d2v = static_cast<double>(c.uv[1]) - a.uv[1];
                const double det = d1u * d2v - d2u * d1v;
                const double r = std::abs(det) > 1e-20 ? 1.0 / det : 0.0;
                V t, bt;
                for (int i = 0; i < 3; ++i)
                {
                    t[i] = (e1[i] * d2v - e2[i] * d1v) * r;
                    bt[i] = (e2[i] * d1u - e1[i] * d2u) * r;
                }
                for (const uint16_t v : corner)
                {
                    const V projected = unit(off(t, normals[v]));
                    for (int i = 0; i < 3; ++i)
                    {
                        sumT[v][i] += projected[i];
                        sumB[v][i] += bt[i];
                    }
                }
            }
            std::vector<float> out(count * 4u);
            for (size_t v = 0; v < count; ++v)
            {
                const V &n = normals[v];
                const V t = unit(off(sumT[v], n));
                const V cross{n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2], n[0] * t[1] - n[1] * t[0]};
                for (int i = 0; i < 3; ++i)
                    out[v * 4u + i] = static_cast<float>(t[i]);
                out[v * 4u + 3u] = dotOf(cross, sumB[v]) < 0.0 ? -1.0f : 1.0f;
            }
            return out;
        }

        // The frame's depth of field for post.frag, in the depth buffer's own
        // values: zeros unless the frame has it for the world's camera. The
        // 360's numbers (Frame::depthOfField) are for its depth, where the
        // world lies past its UI plane at 0.1: 0.1 + 0.9 (f/(f-n) -
        // nf/(f-n)/w) at a distance w. The buffer here holds what
        // viewProjection gives, c0 + c1/w, so the one is a line of the other.
        void focusOf(const Frame &frame, const Camera *world, float out[4])
        {
            if (!world || frame.depthOfField[3] <= 0.0f || frame.focusCamera != world->id || world->yFov == 0.0f)
                return;
            const double n = world->nearPlane, f = world->farPlane;
            const double k = (world->zRange[1] - world->zRange[0]) * 0.5;
            const double c0 = 1.0 - world->zRange[0] - k - k * (f + n) / (f - n);
            const double c1 = 2.0 * k * f * n / (f - n);
            const double range = f / (f - n), slope = n * f / (f - n);
            const double scale = frame.depthOfField[0], offset = frame.depthOfField[1];
            out[0] = static_cast<float>(-0.9 * slope * scale / c1);
            out[1] = static_cast<float>(scale * (0.1 + 0.9 * range + 0.9 * slope * c0 / c1) + offset);
            out[2] = frame.depthOfField[2];
            out[3] = frame.depthOfField[3];
        }

        // What post.frag is given for one pass.
        struct PostPush
        {
            float params[4];
            float focus[4];
            uint32_t mode;
            float sharpen; // 3: how much of its edge a pixel is given back, 0 for none
            uint32_t pad[2];
            float reproject[16]; // 8: this frame's clip space to the last frame's
        };
        // Joining frames softens the picture: all of AMD's contrast adaptive
        // sharpening, 0.2, puts most of its edges back. On the drum kit in
        // battle's balcony shot the mean step between neighbouring pixels is
        // 5.63 of 255 unjoined, 4.59 joined and 5.11 joined and sharpened.
        constexpr float kSteadiedSharpen = 0.2f;

        // Past either between two frames, a camera has cut to another shot.
        // Over 45 s of Shout at the Devil at 60 frames a second a shot's own
        // move was never past half a degree or 2 units a frame, and the
        // cuts that kept their camera were each past 24 degrees and 100.
        constexpr double kCutDegrees = 5.0;
        constexpr double kCutMove = 50.0;

        // The `index`th of the Halton sequence in `base`, from 1: points
        // that fill 0 to 1 evenly however many are taken.
        float halton(uint32_t index, uint32_t base)
        {
            float at = 0.0f, part = 1.0f;
            for (; index != 0u; index /= base)
            {
                part /= static_cast<float>(base);
                at += part * static_cast<float>(index % base);
            }
            return at;
        }

        // `a` undone, then `b`, for row-vector matrices. In doubles: a view
        // and projection's inverse is past a float's digits. False where `a`
        // has no inverse.
        bool undoneThen(const Matrix &a, const Matrix &b, float out[16])
        {
            double m[16], inv[16];
            for (int i = 0; i < 16; ++i)
                m[i] = a[static_cast<size_t>(i)];
            inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
                     m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
            inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
                     m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
            inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
                     m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
            inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
                      m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
            inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
                     m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
            inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
                     m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
            inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
                     m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
            inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
                      m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
            inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
                     m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
            inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
                     m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
            inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
                      m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
            inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
                      m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
            inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
                     m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
            inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
                     m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
            inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
                      m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
            inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
                      m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
            const double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
            if (det == 0.0)
                return false;
            for (int row = 0; row < 4; ++row)
                for (int col = 0; col < 4; ++col)
                {
                    double sum = 0.0;
                    for (int k = 0; k < 4; ++k)
                        sum += inv[row * 4 + k] / det * static_cast<double>(b[static_cast<size_t>(k * 4 + col)]);
                    out[row * 4 + col] = static_cast<float>(sum);
                }
            return true;
        }

        // Whether a camera went to another shot between two frames, where
        // moving through one shot it turns and travels a little each frame.
        bool cutBetween(const Camera &was, const Camera &is)
        {
            // The two views' rotations, one against the other: their trace
            // is 1 + 2 cos of the turn. Over their sizes, since a view is a
            // hair off a pure rotation and a small turn is lost in that.
            double trace = 0.0, moved = 0.0, wasSize = 0.0, isSize = 0.0;
            for (size_t row = 0; row < 3u; ++row)
            {
                for (size_t col = 0; col < 3u; ++col)
                {
                    const double a = was.view[row * 4u + col], b = is.view[row * 4u + col];
                    trace += a * b;
                    wasSize += a * a;
                    isSize += b * b;
                }
                moved += std::pow(static_cast<double>(is.eye[row]) - static_cast<double>(was.eye[row]), 2.0);
            }
            trace *= 3.0 / std::max(std::sqrt(wasSize * isSize), 1e-12);
            const double turned = std::acos(std::clamp((trace - 1.0) * 0.5, -1.0, 1.0)) * 57.29577951308232;
            return turned > kCutDegrees || std::sqrt(moved) > kCutMove;
        }

        bool check(VkResult result, const char *what)
        {
            if (result == VK_SUCCESS)
                return true;
            std::cerr << "[scene] " << what << " failed: " << result << std::endl;
            return false;
        }
    }

    struct SceneRenderer::State
    {
        VkDevice device = VK_NULL_HANDLE;
        VmaAllocator allocator = VK_NULL_HANDLE;
        // Depth with a stencil: 32-bit float where the device has it, which
        // Vulkan promises of one of these two.
        VkFormat depthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        // The main pass in parts, around a screen copy: up to the first, and
        // from each on. Same attachments, so its framebuffer and pipelines.
        VkRenderPass firstPass = VK_NULL_HANDLE;
        VkRenderPass resumePass = VK_NULL_HANDLE;
        // The last part, which nothing takes up again: its samples are not
        // kept, which at 2160 lines and four a pixel is 430 MB a frame.
        VkRenderPass lastPass = VK_NULL_HANDLE;
        // The part after the post stage, last or not, which the post stage's
        // own last draw opens over the whole picture: the colour before it
        // is not loaded, a second 265 MB at that size.
        VkRenderPass overPasses[2]{};
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkShaderModule vertexShader = VK_NULL_HANDLE;
        VkShaderModule fragmentShader = VK_NULL_HANDLE;
        // By blend and z mode, built on first use.
        VkPipeline pipelines[kPipelineCount]{};

        // The x360 shading, by the lighting setting as record last saw it: its own
        // shader pair and pipelines, a float colour target, and the post
        // stage (runPost). Its pipeline layout matches the PS2's in sets 0
        // and 1 and adds the maps as set 2 and the shadow map as set 3.
        bool x360 = false;
        VkFormat colorFormat = kColorFormat;
        VkDescriptorSetLayout mapsSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout x360Layout = VK_NULL_HANDLE;
        VkShaderModule x360Vertex = VK_NULL_HANDLE;
        VkShaderModule x360Fragment = VK_NULL_HANDLE;
        VkPipeline x360Pipelines[kPipelineCount]{};
        VkPipelineCache pipelineCache = VK_NULL_HANDLE;
        std::unordered_map<const Shading *, GpuShading> shadings;
        std::shared_ptr<const TextureData> whiteCube;
        // The frame the main pass draws into at kHdrFormat, which the post
        // stage and then the gamma ramp turn into the given target.
        VkImage output = VK_NULL_HANDLE;
        VmaAllocation hdrMemory = VK_NULL_HANDLE;
        VkImageView outputView = VK_NULL_HANDLE;
        VkFramebuffer outputFramebuffer = VK_NULL_HANDLE;

        // The post stage: the world copied out of the frame, the bloom at
        // full, half and quarter size (two at quarter for the blur's two
        // passes), a pass into those and one into the given target. Its
        // last draw goes back into the frame inside the main pass.
        enum class PostInto
        {
            kBloom,
            kFrame,
            kOutput,
            kScene, // an image of the frame's format at one sample
        };
        struct PostImage
        {
            VkImage image = VK_NULL_HANDLE;
            VmaAllocation memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            uint32_t width = 0;
            uint32_t height = 0;
        };
        PostImage postSource, bloomFull, bloomHalf, bloomA, bloomB;
        // Depth of field's low picture, and a second for its blur's two
        // passes, at the 360's 640x320 of its 1280x720. It blends by the
        // main pass's depth, read through a view of the depth alone.
        PostImage focusA, focusB;
        // The scene mixed with it, for the last draw: the mix reads the
        // depth buffer, which the pass that draw is in draws into.
        PostImage focused;
        VkImageView depthOnlyView = VK_NULL_HANDLE;
        // The temporal_aa setting: the world as the frames before this one
        // left it, in two images the frames take turns drawing into and
        // reading, and what the last frame's was drawn through.
        bool temporal = false;
        // The setting as this was made, with either lighting.
        bool temporalAsked = false;
        PostImage history[2];
        uint32_t historyInto = 0;
        uint64_t historySerial = 0; // the frame the other image holds, 0 for none
        Camera historyCamera;
        Matrix historyViewProjection{};
        // What moves on its own is not where the camera's move alone would
        // have had it: each mesh the world's camera drew, as it stood this
        // frame and last. One that moved between is drawn again by
        // motion.vert into `motion`, each pixel's step back to where it
        // was, which the joining reads in place of the camera's.
        struct Stood
        {
            Matrix world;
            std::array<Matrix, 4> bones;
            Matrix mvp;
            bool many = false; // drawn more than once a frame, each time elsewhere: which is which is not known
        };
        std::unordered_map<const MeshData *, Stood> stoodNow, stoodLast;
        uint64_t stoodSerial = 0;
        VkRenderPass motionPass = VK_NULL_HANDLE;
        VkPipeline motionPipeline = VK_NULL_HANDLE;
        VkShaderModule motionVertex = VK_NULL_HANDLE;
        VkShaderModule motionFragment = VK_NULL_HANDLE;
        VkImage motion = VK_NULL_HANDLE;
        VmaAllocation motionMemory = VK_NULL_HANDLE;
        VkImageView motionView = VK_NULL_HANDLE;
        VkImage motionDepth = VK_NULL_HANDLE;
        VmaAllocation motionDepthMemory = VK_NULL_HANDLE;
        VkImageView motionDepthView = VK_NULL_HANDLE;
        VkFramebuffer motionFramebuffer = VK_NULL_HANDLE;

        // The 360's character shadow maps (Frame::shadows): each a depth
        // image its casters are drawn into before any other pass, which
        // x360.frag reads as set 3.
        struct ShadowMap
        {
            VkImage image = VK_NULL_HANDLE;
            VmaAllocation memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            VkDescriptorSet set = VK_NULL_HANDLE;
        };
        ShadowMap shadowMaps[kMaxShadows]{};
        VkRenderPass shadowPass = VK_NULL_HANDLE;
        VkPipeline shadowPipeline = VK_NULL_HANDLE;
        VkShaderModule postWorldFragment = VK_NULL_HANDLE; // post.frag for the depth buffer's samples
        VkRenderPass bloomPass = VK_NULL_HANDLE;
        VkRenderPass outputPass = VK_NULL_HANDLE;
        // The multisampled scene into the post stage's source in place of
        // the main pass's own resolve (post.frag's 7), and the scene into a
        // history image (its 8).
        VkRenderPass scenePass = VK_NULL_HANDLE;
        VkPipeline scenePipeline = VK_NULL_HANDLE;
        VkDescriptorSetLayout postSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout postLayout = VK_NULL_HANDLE;
        VkShaderModule postVertex = VK_NULL_HANDLE;
        VkShaderModule postFragment = VK_NULL_HANDLE;
        VkPipeline bloomPipeline = VK_NULL_HANDLE;
        VkPipeline postPipeline = VK_NULL_HANDLE;
        VkDescriptorSet postSets[kRetireAfter + 1u][kPostPasses]{};

        // Attachments for the current target.
        VkImage target = VK_NULL_HANDLE;
        VkImageView targetView = VK_NULL_HANDLE;
        VkImage depth = VK_NULL_HANDLE;
        VmaAllocation depthMemory = VK_NULL_HANDLE;
        VkImageView depthView = VK_NULL_HANDLE;
        VkImage msaa = VK_NULL_HANDLE; // resolved into the target; none at one sample
        VmaAllocation msaaMemory = VK_NULL_HANDLE;
        VkImageView msaaView = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;

        std::unordered_map<const MeshData *, GpuMesh> meshes;
        // Each crowd mesh as last drawn without its triangles past the window.
        std::unordered_map<const MeshData *, std::shared_ptr<const MeshData>> trimmed;

        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        // Clamped, wrapped, wrapped between two levels (an x360 Mat's maps,
        // a smooth TextureData's), and clamped between two levels.
        VkSampler samplers[4]{};
        std::unordered_map<const TextureData *, GpuTexture> textures;
        bool madeInVenue = false; // the frame before drew a venue: what it uploaded counts for mostMade
        // What an untextured pass samples, so every pass multiplies by a
        // texture.
        std::shared_ptr<const TextureData> white;

        VkDescriptorSetLayout frameDataSetLayout = VK_NULL_HANDLE;
        FrameDataSlot frameData[kFrameSlots];
        // mesh.frag's vector fonts (render/vector_fonts.h), the frame data
        // set's second binding: the pack's glyphs, then each font table as
        // it is made, written past what any frame in flight reads.
        VkBuffer vectorBuffer = VK_NULL_HANDLE;
        VmaAllocation vectorMemory = VK_NULL_HANDLE;
        uint32_t *vectorMapped = nullptr;
        uint32_t vectorCapacity = 0; // words
        uint32_t vectorUsed = 0;
        std::vector<int32_t> vectorTables; // each table's first word, -1 for one there was no room for
        TransientSlot transientData[kFrameSlots];
        std::unordered_map<const MeshData *, MeshBinding> transientBindings; // this frame's

        // Rendered textures by RndTex, one image per generation within a
        // frame, kept for the run. Their pass has the main pass's formats, so
        // every pipeline draws into either.
        VkRenderPass targetPass = VK_NULL_HANDLE;
        std::unordered_map<uint32_t, std::vector<TargetImage>> targets;

        // Samples per pixel for every pass, from the msaa setting.
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        // The device shades each sample apart when a pipeline asks.
        bool everySample = false;

        // The frame log's and the overlay's counts. Each frame slot has a
        // pool of the GPU's times: at record's start, then at each span's
        // end (kGpuSpans).
        SceneStats stats;
        Clock::time_point frameAt{}; // when the frame being recorded began
        static constexpr uint32_t kTimes = 1u + std::size(kGpuSpans);
        VkQueryPool times[kFrameSlots]{};
        bool timed[kFrameSlots]{}; // the slot's pool has a frame's times
        float timePeriod = 0.0f;   // nanoseconds a tick
        uint32_t stamped = 0;      // times written this frame

        // The times of the frame this slot last held, which the GPU has long
        // finished, then the pool emptied for this one. Outside a render pass.
        void takeTimes(VkCommandBuffer cmd, uint64_t serial)
        {
            const uint32_t slot = serial % kFrameSlots;
            if (times[slot] == VK_NULL_HANDLE)
                return;
            uint64_t ticks[kTimes]{};
            if (timed[slot] && vkGetQueryPoolResults(device, times[slot], 0, kTimes, sizeof(ticks), ticks,
                                                     sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                for (uint32_t span = 0; span + 1u < kTimes; ++span)
                    stats.gpuMs[span] =
                        static_cast<float>(static_cast<double>(ticks[span + 1u] - ticks[span]) * timePeriod * 1e-6);
            vkCmdResetQueryPool(cmd, times[slot], 0, kTimes);
            timed[slot] = true;
            stamped = 0u;
        }

        // The next time: the frame's start, then the end of each span up to
        // `through`, those the frame has none of ending where they begin.
        // Outside a render pass: MoltenVK times a pass at its ends alone.
        void stamp(VkCommandBuffer cmd, uint64_t serial, uint32_t through)
        {
            for (; times[serial % kFrameSlots] != VK_NULL_HANDLE && stamped <= through; ++stamped)
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, times[serial % kFrameSlots], stamped);
        }

        // The main pass and the target pass, alike but for the finished
        // image's layout, so every pipeline draws into either: passes are
        // only compatible when their attachments and dependencies match.
        // Colour and depth are multisampled when `samples` is above one and
        // resolve into the finished image, attachment 2; else colour is it.
        // The finished image is read before a pass draws into it again and
        // after: blit and readback for the main pass, samplers for a target.
        //
        // A pass stopped for a screen copy and taken up again is two: `keep`
        // stores what the next needs, `resume` loads it in place of clearing,
        // the colour too unless the pass draws `over` all of it first.
        bool createPass(VkImageLayout finished, bool keep, bool resume, VkRenderPass &out, bool over = false)
        {
            const bool resolve = samples != VK_SAMPLE_COUNT_1_BIT;
            VkAttachmentDescription attachments[3]{};
            attachments[0].format = colorFormat;
            attachments[0].samples = samples;
            attachments[0].loadOp = resume ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[0].storeOp = resolve && !keep ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
            attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[0].finalLayout = resolve ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : finished;
            attachments[0].initialLayout = resume ? attachments[0].finalLayout : VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[1] = attachments[0];
            attachments[1].format = depthFormat;
            attachments[1].storeOp = keep ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[1].stencilLoadOp = attachments[1].loadOp;
            attachments[1].stencilStoreOp = attachments[1].storeOp;
            attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            attachments[1].initialLayout = resume ? attachments[1].finalLayout : VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[2] = attachments[0];
            attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[2].finalLayout = finished;
            if (over)
                attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

            VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkAttachmentReference resolveRef{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;
            subpass.pResolveAttachments = resolve ? &resolveRef : nullptr;
            subpass.pDepthStencilAttachment = &depthRef;

            VkSubpassDependency before{};
            before.srcSubpass = VK_SUBPASS_EXTERNAL;
            before.dstSubpass = 0;
            before.srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            before.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            before.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            before.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                                   VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            VkSubpassDependency after{};
            after.srcSubpass = 0;
            after.dstSubpass = VK_SUBPASS_EXTERNAL;
            after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            after.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
            const VkSubpassDependency dependencies[] = {before, after};

            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = resolve ? 3u : 2u;
            info.pAttachments = attachments;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = 2;
            info.pDependencies = dependencies;
            return check(vkCreateRenderPass(device, &info, nullptr, &out), "render pass");
        }

        // A colour or depth attachment at `samples`, or at one with `single`:
        // depth, and colour that resolves into another image. `transient`
        // when nothing outlives its pass, which the main pass's must to be
        // taken up again after a screen copy.
        bool createAttachment(VkFormat format, VkImageUsageFlags usage, bool transient, uint32_t w, uint32_t h,
                              VkImage &image, VmaAllocation &memory, VkImageView &view, bool single = false)
        {
            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = {w, h, 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = single ? VK_SAMPLE_COUNT_1_BIT : samples;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = usage | (transient ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT : 0u);
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &image, &memory, nullptr), "attachment"))
                return false;
            VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            viewInfo.image = image;
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = format;
            const VkImageAspectFlags aspect = format == depthFormat
                                                  ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                                  : VK_IMAGE_ASPECT_COLOR_BIT;
            viewInfo.subresourceRange = {aspect, 0, 1, 0, 1};
            return check(vkCreateImageView(device, &viewInfo, nullptr, &view), "attachment view");
        }

        void destroyTarget(TargetImage &t)
        {
            if (t.sets[0] != VK_NULL_HANDLE)
                vkFreeDescriptorSets(device, pool, 2, t.sets);
            if (t.framebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(device, t.framebuffer, nullptr);
            if (t.colorView != VK_NULL_HANDLE)
                vkDestroyImageView(device, t.colorView, nullptr);
            if (t.baseView != VK_NULL_HANDLE)
                vkDestroyImageView(device, t.baseView, nullptr);
            if (t.depthView != VK_NULL_HANDLE)
                vkDestroyImageView(device, t.depthView, nullptr);
            if (t.msaaView != VK_NULL_HANDLE)
                vkDestroyImageView(device, t.msaaView, nullptr);
            if (t.color != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, t.color, t.colorMemory);
            if (t.depth != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, t.depth, t.depthMemory);
            if (t.msaa != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, t.msaa, t.msaaMemory);
            t = TargetImage{};
        }

        // Fills a copied image from the main target, which the pass just
        // ended left in TRANSFER_SRC_OPTIMAL, taking its first pixel from x
        // and y. What falls outside the picture is black.
        void copyFromTarget(VkCommandBuffer cmd, const TargetImage &to, int32_t x, int32_t y)
        {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = to.color;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &barrier);

            const int32_t x0 = std::max(x, 0);
            const int32_t y0 = std::max(y, 0);
            const int32_t x1 = std::min(x + static_cast<int32_t>(to.width), static_cast<int32_t>(width));
            const int32_t y1 = std::min(y + static_cast<int32_t>(to.height), static_cast<int32_t>(height));
            const bool any = x1 > x0 && y1 > y0;
            if (!any || static_cast<uint32_t>(x1 - x0) != to.width || static_cast<uint32_t>(y1 - y0) != to.height)
            {
                const VkClearColorValue black{};
                vkCmdClearColorImage(cmd, to.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1,
                                     &barrier.subresourceRange);
            }
            if (any)
            {
                VkImageCopy region{};
                region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.srcOffset = {x0, y0, 0};
                region.dstSubresource = region.srcSubresource;
                region.dstOffset = {x0 - x, y0 - y, 0};
                region.extent = {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), 1};
                vkCmdCopyImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.color,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            }

            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &barrier);
        }

        // Fills a drawn target's smaller levels, each from the one above. The
        // pass just ended left the first in SHADER_READ_ONLY_OPTIMAL.
        void fillTargetLevels(VkCommandBuffer cmd, const TargetImage &t)
        {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = t.color;
            auto move = [&](uint32_t level, VkImageLayout from, VkImageLayout to, VkAccessFlags was, VkAccessFlags is,
                            VkPipelineStageFlags before, VkPipelineStageFlags after)
            {
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
                barrier.oldLayout = from;
                barrier.newLayout = to;
                barrier.srcAccessMask = was;
                barrier.dstAccessMask = is;
                vkCmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &barrier);
            };
            for (uint32_t level = 1; level < t.levels; ++level)
            {
                move(level - 1u, level == 1u ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     level == 1u ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_ACCESS_TRANSFER_READ_BIT,
                     level == 1u ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT);
                move(level, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 0, 1};
                blit.srcOffsets[1] = {static_cast<int32_t>(std::max(t.width >> (level - 1u), 1u)),
                                      static_cast<int32_t>(std::max(t.height >> (level - 1u), 1u)), 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                blit.dstOffsets[1] = {static_cast<int32_t>(std::max(t.width >> level, 1u)),
                                      static_cast<int32_t>(std::max(t.height >> level, 1u)), 1};
                vkCmdBlitImage(cmd, t.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.color,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                move(level - 1u, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
            if (t.levels > 1u)
                move(t.levels - 1u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }

        // The image for a target's generation, made or remade at its size.
        // `copied` is one a screen copy fills: nothing draws into it.
        uint32_t targetLevels = 4; // more when the targets are drawn larger than their own size
        TargetImage *targetImage(uint32_t tex, uint32_t generation, uint32_t w, uint32_t h, bool copied)
        {
            std::vector<TargetImage> &images = targets[tex];
            if (images.size() <= generation)
                images.resize(generation + 1u);
            TargetImage &t = images[generation];
            // Retail fills three smaller levels of a rendered texture once
            // it is drawn (PsTex::FinishDrawTarget 0x1a0a38), which the
            // crowd's cards are sampled from at a distance.
            uint32_t levels = 1;
            if (!copied && settings::get(settings::kMipmaps))
                while (levels < targetLevels && (std::min(w, h) >> levels) != 0u)
                    ++levels;
            if (t.color != VK_NULL_HANDLE && t.width == w && t.height == h && t.copied == copied && t.levels == levels)
                return &t;
            if (t.color != VK_NULL_HANDLE)
            {
                vkDeviceWaitIdle(device);
                destroyTarget(t);
            }
            t.copied = copied;
            t.levels = levels;

            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = colorFormat;
            imageInfo.extent = {w, h, 1};
            imageInfo.mipLevels = levels;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = (copied ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                              VK_IMAGE_USAGE_SAMPLED_BIT;
            if (levels > 1u)
                imageInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &t.color, &t.colorMemory, nullptr), "target"))
                return nullptr;
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = t.color;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = colorFormat;
            // The GS's copy carries the frame buffer's alpha, whose top bit
            // every material but the highway's own sets (FBA, PsMat::Select
            // 0x3d8498) and the clear sets too. The picture's alpha here is
            // the last fragment's, so a copy reads as opaque instead.
            if (copied)
                view.components.a = VK_COMPONENT_SWIZZLE_ONE;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
            bool ok = check(vkCreateImageView(device, &view, nullptr, &t.colorView), "target view");
            view.subresourceRange.levelCount = 1;
            ok = ok && check(vkCreateImageView(device, &view, nullptr, &t.baseView), "target base view");

            const bool resolve = samples != VK_SAMPLE_COUNT_1_BIT;
            if (resolve && !copied)
                ok = ok && createAttachment(colorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true, w, h, t.msaa,
                                            t.msaaMemory, t.msaaView);
            if (!copied)
                ok = ok && createAttachment(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, true, w, h,
                                            t.depth, t.depthMemory, t.depthView);
            if (ok && !copied)
            {
                const VkImageView plain[] = {t.baseView, t.depthView};
                const VkImageView resolved[] = {t.msaaView, t.depthView, t.baseView};
                VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fb.renderPass = targetPass;
                fb.attachmentCount = resolve ? 3u : 2u;
                fb.pAttachments = resolve ? resolved : plain;
                fb.width = w;
                fb.height = h;
                fb.layers = 1;
                ok = check(vkCreateFramebuffer(device, &fb, nullptr, &t.framebuffer), "target framebuffer");
            }
            if (ok)
            {
                const VkDescriptorSetLayout layouts[2] = {setLayout, setLayout};
                VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                setInfo.descriptorPool = pool;
                setInfo.descriptorSetCount = 2;
                setInfo.pSetLayouts = layouts;
                ok = check(vkAllocateDescriptorSets(device, &setInfo, t.sets), "target sets");
            }
            if (!ok)
            {
                destroyTarget(t);
                return nullptr;
            }
            for (int wrap = 0; wrap < 2; ++wrap)
            {
                VkDescriptorImageInfo image{samplers[wrap], t.colorView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = t.sets[wrap];
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image;
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }
            t.width = w;
            t.height = h;
            return &t;
        }

        bool createDescriptorState()
        {
            VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                 VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            layoutInfo.bindingCount = 1;
            layoutInfo.pBindings = &binding;
            if (!check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout), "set layout"))
                return false;
            // The fragment stage reads it too, for x360.frag's block; and
            // mesh.frag the vector fonts, its second binding.
            const VkDescriptorSetLayoutBinding frameDataBindings[2] = {
                {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                 nullptr},
                {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
            layoutInfo.bindingCount = 2;
            layoutInfo.pBindings = frameDataBindings;
            if (!check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &frameDataSetLayout),
                       "frame data set layout"))
                return false;
            // x360.frag's maps: normal, specular, glow, ramp, cube; and the
            // post stage's source, bloom, luminance map, low picture and
            // depth.
            VkDescriptorSetLayoutBinding maps[5]{};
            for (uint32_t i = 0; i < 5u; ++i)
                maps[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            layoutInfo.bindingCount = 5;
            layoutInfo.pBindings = maps;
            if (!check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &mapsSetLayout), "maps set layout"))
                return false;
            if (!check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &postSetLayout), "post set layout"))
                return false;

            const VkDescriptorPoolSize sizes[] = {
                {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                 kMaxTextures * 2u + kMaxShadings * 5u + kFrameSlots * kPostPasses * 5u + kMaxShadows},
                {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kFrameSlots * 2u},
            };
            VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
            poolInfo.maxSets =
                kMaxTextures * 2u + kFrameSlots + kMaxShadings + kFrameSlots * kPostPasses + kMaxShadows;
            poolInfo.poolSizeCount = 2;
            poolInfo.pPoolSizes = sizes;
            if (!check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool), "descriptor pool"))
                return false;

            for (FrameDataSlot &slot : frameData)
            {
                VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                setInfo.descriptorPool = pool;
                setInfo.descriptorSetCount = 1;
                setInfo.pSetLayouts = &frameDataSetLayout;
                if (!check(vkAllocateDescriptorSets(device, &setInfo, &slot.set), "frame data set") ||
                    !growFrameData(slot, kMinFrameData))
                    return false;
            }
            if (!createVectorBuffer())
                return false;
            if (x360)
                for (VkDescriptorSet(&sets)[kPostPasses] : postSets)
                {
                    VkDescriptorSetLayout layouts[kPostPasses];
                    std::fill_n(layouts, kPostPasses, postSetLayout);
                    VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                    setInfo.descriptorPool = pool;
                    setInfo.descriptorSetCount = kPostPasses;
                    setInfo.pSetLayouts = layouts;
                    if (!check(vkAllocateDescriptorSets(device, &setInfo, sets), "post sets"))
                        return false;
                }

            // PsTex's TEX1: bilinear, and for a texture with mips (RndTex
            // +0x6c) nearest mip (MMIN 4, SyncBitmap 0x1a1a94). The GS picks
            // the level by distance and a per-texture K; derivatives here.
            for (int wrap = 0; wrap < 2; ++wrap)
            {
                const VkSamplerAddressMode mode =
                    wrap ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
                info.magFilter = VK_FILTER_LINEAR;
                info.minFilter = VK_FILTER_LINEAR;
                info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
                info.addressModeU = mode;
                info.addressModeV = mode;
                info.addressModeW = mode;
                info.maxLod = VK_LOD_CLAMP_NONE;
                if (!check(vkCreateSampler(device, &info, nullptr, &samplers[wrap]), "sampler"))
                    return false;
                // A normal or specular map between two of its levels: the
                // nearest one alone has a highlight jump as a surface turns.
                info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
                if (!check(vkCreateSampler(device, &info, nullptr, &samplers[wrap ? 2 : 3]), "map sampler"))
                    return false;
            }

            auto pixel = std::make_shared<TextureData>();
            pixel->width = 1;
            pixel->height = 1;
            pixel->rgba = {255, 255, 255, 255};
            white = std::move(pixel);
            auto faces = std::make_shared<TextureData>();
            faces->width = 1;
            faces->height = 1;
            faces->rgba.assign(6u * 4u, 255u);
            faces->cube = true;
            whiteCube = std::move(faces);
            return true;
        }

        // Replaces the slot's buffer with one holding at least `count`
        // vec4s. Only called on a slot no frame in flight uses.
        bool growFrameData(FrameDataSlot &slot, uint32_t count)
        {
            if (count <= slot.capacity)
                return true;
            uint32_t capacity = slot.capacity ? slot.capacity : kMinFrameData;
            while (capacity < count)
                capacity *= 2u;
            if (slot.buffer != VK_NULL_HANDLE)
                vmaDestroyBuffer(allocator, slot.buffer, slot.memory);
            slot = FrameDataSlot{VK_NULL_HANDLE, VK_NULL_HANDLE, nullptr, 0, slot.set};

            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = static_cast<VkDeviceSize>(capacity) * sizeof(Vec4);
            info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocated{};
            if (!check(vmaCreateBuffer(allocator, &info, &alloc, &slot.buffer, &slot.memory, &allocated), "frame data"))
                return false;
            slot.mapped = static_cast<Vec4 *>(allocated.pMappedData);
            slot.capacity = capacity;

            VkDescriptorBufferInfo buffer{slot.buffer, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = slot.set;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &buffer;
            vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            return true;
        }

        // Words past the pack's glyphs for font tables: a font's is 8 plus 8
        // a character, so a thousand fonts' fit.
        static constexpr uint32_t kVectorTableWords = 1u << 18;

        // The vector font buffer with the pack's glyphs in, bound as every
        // frame data set's second binding.
        bool createVectorBuffer()
        {
            const std::vector<uint32_t> &glyphs = vector_fonts::glyphs();
            vectorCapacity = static_cast<uint32_t>(std::max<size_t>(glyphs.size(), 1u)) + kVectorTableWords;
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = static_cast<VkDeviceSize>(vectorCapacity) * 4u;
            info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocated{};
            if (!check(vmaCreateBuffer(allocator, &info, &alloc, &vectorBuffer, &vectorMemory, &allocated),
                       "vector fonts"))
                return false;
            vectorMapped = static_cast<uint32_t *>(allocated.pMappedData);
            std::memcpy(vectorMapped, glyphs.data(), glyphs.size() * 4u);
            vectorUsed = std::max<uint32_t>(static_cast<uint32_t>(glyphs.size()), 1u);
            vmaFlushAllocation(allocator, vectorMemory, 0, static_cast<VkDeviceSize>(vectorUsed) * 4u);
            vectorTables.clear();

            VkDescriptorBufferInfo buffer{vectorBuffer, 0, VK_WHOLE_SIZE};
            for (FrameDataSlot &slot : frameData)
            {
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = slot.set;
                write.dstBinding = 1;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                write.pBufferInfo = &buffer;
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }
            return true;
        }

        // Font tables made since the last frame, put after the ones before.
        void addVectorTables()
        {
            std::vector<std::vector<uint32_t>> fresh;
            vector_fonts::tablesSince(vectorTables.size(), fresh);
            for (const std::vector<uint32_t> &table : fresh)
            {
                const uint32_t words = static_cast<uint32_t>(table.size());
                if (vectorUsed + words > vectorCapacity)
                {
                    vectorTables.push_back(-1);
                    continue;
                }
                std::memcpy(vectorMapped + vectorUsed, table.data(), words * 4u);
                vmaFlushAllocation(allocator, vectorMemory, static_cast<VkDeviceSize>(vectorUsed) * 4u,
                                   static_cast<VkDeviceSize>(words) * 4u);
                vectorTables.push_back(static_cast<int32_t>(vectorUsed));
                vectorUsed += words;
            }
        }

        void destroyTexture(GpuTexture &texture)
        {
            vkFreeDescriptorSets(device, pool, 2, texture.sets);
            vkDestroyImageView(device, texture.view, nullptr);
            vmaDestroyImage(allocator, texture.image, texture.memory);
            if (texture.staging != VK_NULL_HANDLE)
                vmaDestroyBuffer(allocator, texture.staging, texture.stagingMemory);
        }

        // The texture's GPU copy, uploading it through `cmd` the first time.
        // Called outside the render pass.
        GpuTexture *gpuTexture(VkCommandBuffer cmd, const std::shared_ptr<const TextureData> &data, uint64_t serial)
        {
            auto found = textures.find(data.get());
            if (found != textures.end())
            {
                found->second.lastUsed = serial;
                found->second.lastSeen = frameAt;
                return &found->second;
            }

            GpuTexture gpu;
            gpu.source = data;
            gpu.uploaded = serial;
            gpu.lastUsed = serial;
            gpu.lastSeen = frameAt;
            // The game's levels are uploaded; with the mipmaps setting, the
            // rest down to 1x1 are blitted from the smallest of them, fonts
            // aside.
            // A cube map takes its stored levels alone, its six faces each a
            // layer, and is only sampled through an x360 material's set.
            const uint32_t layers = data->cube ? 6u : 1u;
            const uint32_t stored = 1u + static_cast<uint32_t>(data->mips.size());
            uint32_t levels = stored;
            if (settings::get(settings::kMipmaps) && !data->text && !data->cube)
                while ((std::max(data->width, data->height) >> (levels - 1u)) > 1u)
                    ++levels;
            // The levels go straight into the staging buffer, one after
            // another, with no joined copy of them made first.
            std::vector<std::pair<const void *, VkDeviceSize>> parts{{data->rgba.data(), data->rgba.size()}};
            VkDeviceSize staged = data->rgba.size();
            for (const std::vector<uint8_t> &mip : data->mips)
            {
                parts.push_back({mip.data(), mip.size()});
                staged += mip.size();
            }
            if (!createBuffer(parts, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, gpu.staging, gpu.stagingMemory))
                return nullptr;
            ++stats.texturesCreated;
            stats.uploadBytes += staged;

            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
            imageInfo.extent = {data->width, data->height, 1};
            imageInfo.mipLevels = levels;
            imageInfo.arrayLayers = layers;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT;
            if (data->cube)
                imageInfo.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &gpu.image, &gpu.memory, nullptr), "texture"))
            {
                vmaDestroyBuffer(allocator, gpu.staging, gpu.stagingMemory);
                return nullptr;
            }

            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = gpu.image;
            view.viewType = data->cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D;
            view.format = VK_FORMAT_R8G8B8A8_UNORM;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
            if (!check(vkCreateImageView(device, &view, nullptr, &gpu.view), "texture view"))
            {
                vmaDestroyImage(allocator, gpu.image, gpu.memory);
                vmaDestroyBuffer(allocator, gpu.staging, gpu.stagingMemory);
                return nullptr;
            }

            const VkDescriptorSetLayout layouts[2] = {setLayout, setLayout};
            VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            setInfo.descriptorPool = pool;
            setInfo.descriptorSetCount = 2;
            setInfo.pSetLayouts = layouts;
            if (!data->cube && !check(vkAllocateDescriptorSets(device, &setInfo, gpu.sets), "descriptor sets"))
            {
                vkDestroyImageView(device, gpu.view, nullptr);
                vmaDestroyImage(allocator, gpu.image, gpu.memory);
                vmaDestroyBuffer(allocator, gpu.staging, gpu.stagingMemory);
                return nullptr;
            }
            for (int wrap = 0; wrap < 2 && !data->cube; ++wrap)
            {
                const VkSampler sampler = data->smooth ? samplers[wrap ? 2 : 3] : samplers[wrap];
                VkDescriptorImageInfo image{sampler, gpu.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = gpu.sets[wrap];
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image;
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }

            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = gpu.image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &barrier);
            std::vector<VkBufferImageCopy> copies(stored);
            VkDeviceSize offset = 0;
            for (uint32_t level = 0; level < stored; ++level)
            {
                copies[level].bufferOffset = offset;
                copies[level].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, layers};
                copies[level].imageExtent = {std::max(data->width >> level, 1u), std::max(data->height >> level, 1u),
                                             1};
                offset += (level == 0 ? data->rgba : data->mips[level - 1u]).size();
            }
            vkCmdCopyBufferToImage(cmd, gpu.staging, gpu.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, stored,
                                   copies.data());

            // Each level is final once the next is filled: blitted levels read
            // the one above as a transfer source first.
            auto toShaderRead = [&](uint32_t level, VkImageLayout from, VkAccessFlags access)
            {
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, layers};
                barrier.oldLayout = from;
                barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                barrier.srcAccessMask = access;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                                     nullptr, 0, nullptr, 1, &barrier);
            };
            for (uint32_t level = 1; level < levels; ++level)
            {
                if (level < stored)
                {
                    toShaderRead(level - 1u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);
                    continue;
                }
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 1, 0, 1};
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                     nullptr, 0, nullptr, 1, &barrier);
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 0, 1};
                blit.srcOffsets[1] = {static_cast<int32_t>(std::max(data->width >> (level - 1u), 1u)),
                                      static_cast<int32_t>(std::max(data->height >> (level - 1u), 1u)), 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
                blit.dstOffsets[1] = {static_cast<int32_t>(std::max(data->width >> level, 1u)),
                                      static_cast<int32_t>(std::max(data->height >> level, 1u)), 1};
                vkCmdBlitImage(cmd, gpu.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gpu.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
                toShaderRead(level - 1u, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT);
            }
            toShaderRead(levels - 1u, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT);

            return &textures.emplace(data.get(), std::move(gpu)).first->second;
        }

        VkShaderModule shader(const uint32_t *code, size_t bytes)
        {
            VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            info.codeSize = bytes;
            info.pCode = code;
            VkShaderModule module = VK_NULL_HANDLE;
            check(vkCreateShaderModule(device, &info, nullptr, &module), "shader module");
            return module;
        }

        bool createLayout()
        {
            VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                      sizeof(PushConstants)};
            VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            layoutInfo.pushConstantRangeCount = 1;
            layoutInfo.pPushConstantRanges = &range;
            const VkDescriptorSetLayout setLayouts[] = {setLayout, frameDataSetLayout};
            layoutInfo.setLayoutCount = 2;
            layoutInfo.pSetLayouts = setLayouts;
            if (!check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout), "pipeline layout"))
                return false;
            vertexShader = shader(kMeshVert, sizeof(kMeshVert));
            fragmentShader = shader(kMeshFrag, sizeof(kMeshFrag));
            if (vertexShader == VK_NULL_HANDLE || fragmentShader == VK_NULL_HANDLE)
                return false;
            if (!x360)
                return true;

            // The fourth is a draw's shadow map.
            const VkDescriptorSetLayout x360Sets[] = {setLayout, frameDataSetLayout, mapsSetLayout, setLayout};
            layoutInfo.setLayoutCount = 4;
            layoutInfo.pSetLayouts = x360Sets;
            if (!check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &x360Layout), "x360 pipeline layout"))
                return false;
            x360Vertex = shader(kX360Vert, sizeof(kX360Vert));
            x360Fragment = shader(kX360Frag, sizeof(kX360Frag));

            VkPushConstantRange postRange{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostPush)};
            layoutInfo.pushConstantRangeCount = 1;
            layoutInfo.pPushConstantRanges = &postRange;
            layoutInfo.setLayoutCount = 1;
            layoutInfo.pSetLayouts = &postSetLayout;
            if (!check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &postLayout), "post pipeline layout"))
                return false;
            postVertex = shader(kPostVert, sizeof(kPostVert));
            postFragment = shader(kPostFrag, sizeof(kPostFrag));
            postWorldFragment = samples != VK_SAMPLE_COUNT_1_BIT ? shader(kPostMsFrag, sizeof(kPostMsFrag))
                                                                  : shader(kPostFrag, sizeof(kPostFrag));
            return x360Vertex != VK_NULL_HANDLE && x360Fragment != VK_NULL_HANDLE && postVertex != VK_NULL_HANDLE &&
                   postFragment != VK_NULL_HANDLE && postWorldFragment != VK_NULL_HANDLE;
        }

        // `x360Family` draws with x360.vert and x360.frag, whose verts take
        // their tangents from a second stream.
        // `shadow` is the one pipeline casters are drawn into a shadow map
        // with: the PS2 family's vertex stage alone, depth only. `motion`
        // is the one moving meshes are drawn into the motion picture with,
        // at one sample.
        VkPipeline pipeline(uint32_t blend, uint32_t zMode, bool alphaWrite, bool destAlphaTest, bool x360Family,
                            bool shadow = false, bool motion = false)
        {
            VkPipeline &slot =
                motion   ? motionPipeline
                : shadow ? shadowPipeline
                         : (x360Family ? x360Pipelines : pipelines)[((blend * milo::mat::kZModeCount + zMode) * 2u +
                                                                     (alphaWrite ? 1u : 0u)) * 2u +
                                                                    (destAlphaTest ? 1u : 0u)];
            if (slot != VK_NULL_HANDLE)
                return slot;

            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = motion ? motionVertex : x360Family ? x360Vertex : vertexShader;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = motion ? motionFragment : x360Family ? x360Fragment : fragmentShader;
            stages[1].pName = "main";

            // Captured vertices upload as they are.
            VkVertexInputBindingDescription bindings[2] = {
                {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
                {1, 4u * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
            };
            VkVertexInputAttributeDescription attributes[5] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)},
                {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, color)},
                {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
                {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
                {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
            };
            VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vertexInput.vertexBindingDescriptionCount = x360Family ? 2u : 1u;
            vertexInput.pVertexBindingDescriptions = bindings;
            vertexInput.vertexAttributeDescriptionCount = x360Family ? 5u : 4u;
            vertexInput.pVertexAttributeDescriptions = attributes;

            VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = 1;
            viewport.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            raster.lineWidth = 1.0f;
            // A Mat that passes at the depth already there lies on another
            // mesh: a lamp's glow on its bulbs. The GS's integer Z has the
            // two equal; a float's differs in its last bits by which mesh's
            // matrices it came through, and the glow shows in patches. So it
            // is drawn a little nearer (greater is nearer).
            if (!shadow && !motion && (zMode == milo::mat::kZTransparent || zMode == milo::mat::kZDecal))
            {
                raster.depthBiasEnable = VK_TRUE;
                raster.depthBiasConstantFactor = 16.0f;
                raster.depthBiasSlopeFactor = 1.0f;
            }

            VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            multisample.rasterizationSamples = shadow || motion ? VK_SAMPLE_COUNT_1_BIT : samples;
            // A 360 surface is shaded at each sample, not once a pixel: its
            // bump map puts a highlight on one pixel and not the next, a
            // different one each frame, and resolving the samples only
            // smooths a mesh's edges. The chains and chrome sparkle without.
            if (x360Family && !shadow && !motion && everySample && samples != VK_SAMPLE_COUNT_1_BIT)
            {
                multisample.sampleShadingEnable = VK_TRUE;
                multisample.minSampleShading = 1.0f;
            }

            const VkPipelineDepthStencilStateCreateInfo depth = depthState(zMode, alphaWrite, destAlphaTest);

            const VkPipelineColorBlendAttachmentState attachment = blendState(blend, alphaWrite);
            VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            colorBlend.attachmentCount = shadow ? 0u : 1u;
            colorBlend.pAttachments = &attachment;

            const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamics;

            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.stageCount = shadow ? 1u : 2u;
            info.pStages = stages;
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pDepthStencilState = &depth;
            info.pColorBlendState = &colorBlend;
            info.pDynamicState = &dynamic;
            info.layout = x360Family ? x360Layout : layout;
            info.renderPass = motion ? motionPass : shadow ? shadowPass : renderPass;
            check(vkCreateGraphicsPipelines(device, pipelineCache, 1, &info, nullptr, &slot), "pipeline");
            return slot;
        }

        // The cache every pipeline is made through, from pipelines.bin
        // beside the settings where a run before this one left it. One from
        // another driver or GPU reads as empty.
        void openPipelineCache()
        {
            std::ifstream in(settings::besideSettings("pipelines.bin"), std::ios::binary);
            const std::vector<char> data(std::istreambuf_iterator<char>(in), {});
            VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
            info.initialDataSize = data.size();
            info.pInitialData = data.data();
            check(vkCreatePipelineCache(device, &info, nullptr, &pipelineCache), "pipeline cache");
        }

        // Every pipeline made up front, so none is compiled mid-song the
        // first time its material shows: the 360's first few cost up to 8 ms
        // of a frame each on an M4 Pro, and 10 to 50 on AMD's Windows driver.
        // The cache is then left for the next run.
        void createPipelines()
        {
            const auto start = std::chrono::steady_clock::now();
            for (uint32_t blend = 0; blend < milo::mat::kBlendCount; ++blend)
                for (uint32_t zMode = 0; zMode < milo::mat::kZModeCount; ++zMode)
                    for (int alphaWrite = 0; alphaWrite < 2; ++alphaWrite)
                        for (int destAlphaTest = 0; destAlphaTest < 2; ++destAlphaTest)
                            for (int family = 0; family < (x360 ? 2 : 1); ++family)
                                pipeline(blend, zMode, alphaWrite != 0, destAlphaTest != 0, family != 0);
            if (x360)
                pipeline(milo::mat::kBlendSrc, milo::mat::kZNormal, false, false, false, true);
            if (temporal)
                pipeline(milo::mat::kBlendSrc, milo::mat::kZNormal, false, false, false, false, true);
            // Rebuilt from the cache in no time on most changes of look.
            const auto took =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            if (took >= 20 || log::verbose())
                std::cerr << "[scene] pipelines in " << took << " ms" << std::endl;
            size_t size = 0;
            vkGetPipelineCacheData(device, pipelineCache, &size, nullptr);
            std::vector<char> data(size);
            if (size == 0 || vkGetPipelineCacheData(device, pipelineCache, &size, data.data()) != VK_SUCCESS)
                return;
            std::ofstream out(settings::besideSettings("pipelines.bin"), std::ios::binary | std::ios::trunc);
            out.write(data.data(), static_cast<std::streamsize>(size));
        }

        // The pass moving meshes are drawn again in (Stood), at one sample:
        // into `motion`, left for post.frag's joining to read, over a depth
        // buffer of its own that keeps the nearest of them.
        bool createMotionPass()
        {
            VkAttachmentDescription attachments[2]{};
            attachments[0].format = kHdrFormat;
            attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
            attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            attachments[1] = attachments[0];
            attachments[1].format = depthFormat;
            attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;
            subpass.pDepthStencilAttachment = &depthRef;
            VkSubpassDependency before{};
            before.srcSubpass = VK_SUBPASS_EXTERNAL;
            before.dstSubpass = 0;
            before.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            before.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            before.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            VkSubpassDependency after{};
            after.srcSubpass = 0;
            after.dstSubpass = VK_SUBPASS_EXTERNAL;
            after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            after.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            const VkSubpassDependency dependencies[] = {before, after};
            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = 2;
            info.pAttachments = attachments;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = 2;
            info.pDependencies = dependencies;
            motionVertex = shader(kMotionVert, sizeof(kMotionVert));
            motionFragment = shader(kMotionFrag, sizeof(kMotionFrag));
            return motionVertex != VK_NULL_HANDLE && motionFragment != VK_NULL_HANDLE &&
                   check(vkCreateRenderPass(device, &info, nullptr, &motionPass), "motion pass");
        }

        // The shadow maps and the pass that draws into one, which leaves it
        // for x360.frag to read.
        bool createShadowMaps()
        {
            VkAttachmentDescription attachment{};
            attachment.format = kShadowFormat;
            attachment.samples = VK_SAMPLE_COUNT_1_BIT;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            VkAttachmentReference depthRef{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.pDepthStencilAttachment = &depthRef;
            VkSubpassDependency before{};
            before.srcSubpass = VK_SUBPASS_EXTERNAL;
            before.dstSubpass = 0;
            before.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            before.dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
            before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            before.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            VkSubpassDependency after{};
            after.srcSubpass = 0;
            after.dstSubpass = VK_SUBPASS_EXTERNAL;
            after.srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            after.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            after.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            const VkSubpassDependency dependencies[] = {before, after};
            VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            pass.attachmentCount = 1;
            pass.pAttachments = &attachment;
            pass.subpassCount = 1;
            pass.pSubpasses = &subpass;
            pass.dependencyCount = 2;
            pass.pDependencies = dependencies;
            if (!check(vkCreateRenderPass(device, &pass, nullptr, &shadowPass), "shadow pass"))
                return false;

            for (ShadowMap &map : shadowMaps)
            {
                VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                imageInfo.imageType = VK_IMAGE_TYPE_2D;
                imageInfo.format = kShadowFormat;
                imageInfo.extent = {kShadowSize, kShadowSize, 1};
                imageInfo.mipLevels = 1;
                imageInfo.arrayLayers = 1;
                imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
                imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
                imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                VmaAllocationCreateInfo alloc{};
                alloc.usage = VMA_MEMORY_USAGE_AUTO;
                if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &map.image, &map.memory, nullptr),
                           "shadow map"))
                    return false;
                VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                view.image = map.image;
                view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                view.format = kShadowFormat;
                view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
                if (!check(vkCreateImageView(device, &view, nullptr, &map.view), "shadow view"))
                    return false;
                VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fb.renderPass = shadowPass;
                fb.attachmentCount = 1;
                fb.pAttachments = &map.view;
                fb.width = kShadowSize;
                fb.height = kShadowSize;
                fb.layers = 1;
                if (!check(vkCreateFramebuffer(device, &fb, nullptr, &map.framebuffer), "shadow framebuffer"))
                    return false;
                VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                setInfo.descriptorPool = pool;
                setInfo.descriptorSetCount = 1;
                setInfo.pSetLayouts = &setLayout;
                if (!check(vkAllocateDescriptorSets(device, &setInfo, &map.set), "shadow set"))
                    return false;
                const VkDescriptorImageInfo image{samplers[0], map.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = map.set;
                write.dstBinding = 0;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image;
                vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
            }
            return true;
        }

        // A pass for the post stage: into a bloom image, which it leaves for
        // the next to sample, into an image of the frame's format, or into
        // the given target, which it leaves as the PS2 shading's main pass
        // does. The last has a bloom image's format, so the bloom pipeline
        // draws into it too.
        bool createPostPass(PostInto into, VkRenderPass &out)
        {
            VkAttachmentDescription attachment{};
            attachment.format = into == PostInto::kScene ? colorFormat : kColorFormat;
            attachment.samples = VK_SAMPLE_COUNT_1_BIT;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachment.finalLayout = into == PostInto::kBloom ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                              : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &colorRef;
            VkSubpassDependency before{};
            before.srcSubpass = VK_SUBPASS_EXTERNAL;
            before.dstSubpass = 0;
            before.srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            before.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            before.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            before.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            VkSubpassDependency after{};
            after.srcSubpass = 0;
            after.dstSubpass = VK_SUBPASS_EXTERNAL;
            after.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            after.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            after.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                                  VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            const VkSubpassDependency dependencies[] = {before, after};
            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = 1;
            info.pAttachments = &attachment;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = 2;
            info.pDependencies = dependencies;
            return check(vkCreateRenderPass(device, &info, nullptr, &out), "post pass");
        }

        // The post stage's pipeline for its bloom passes, its last draw,
        // which goes into the main pass and leaves its depth alone, or a
        // pass that reads the scene's samples or depth.
        VkPipeline createPostPipeline(PostInto into)
        {
            const bool bloom = into == PostInto::kBloom;
            const bool scene = into == PostInto::kScene;
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = postVertex;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = scene ? postWorldFragment : postFragment;
            stages[1].pName = "main";
            VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = 1;
            viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            multisample.rasterizationSamples = bloom || scene ? VK_SAMPLE_COUNT_1_BIT : samples;
            VkPipelineColorBlendAttachmentState attachment{};
            attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            colorBlend.attachmentCount = 1;
            colorBlend.pAttachments = &attachment;
            const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamics;
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &vertexInput;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pDepthStencilState = &depthStencil;
            info.pColorBlendState = &colorBlend;
            info.pDynamicState = &dynamic;
            info.layout = postLayout;
            info.renderPass = bloom ? bloomPass : scene ? scenePass : renderPass;
            VkPipeline out = VK_NULL_HANDLE;
            check(vkCreateGraphicsPipelines(device, pipelineCache, 1, &info, nullptr, &out), "post pipeline");
            return out;
        }

        void destroyAttachments()
        {
            if (framebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(device, framebuffer, nullptr);
            if (targetView != VK_NULL_HANDLE)
                vkDestroyImageView(device, targetView, nullptr);
            if (depthView != VK_NULL_HANDLE)
                vkDestroyImageView(device, depthView, nullptr);
            if (depth != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, depth, depthMemory);
            if (msaaView != VK_NULL_HANDLE)
                vkDestroyImageView(device, msaaView, nullptr);
            if (msaa != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, msaa, msaaMemory);
            if (target != VK_NULL_HANDLE && output != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, target, hdrMemory);
            if (depthOnlyView != VK_NULL_HANDLE)
                vkDestroyImageView(device, depthOnlyView, nullptr);
            depthOnlyView = VK_NULL_HANDLE;
            if (motionFramebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(device, motionFramebuffer, nullptr);
            motionFramebuffer = VK_NULL_HANDLE;
            for (VkImageView *view : {&motionView, &motionDepthView})
            {
                if (*view != VK_NULL_HANDLE)
                    vkDestroyImageView(device, *view, nullptr);
                *view = VK_NULL_HANDLE;
            }
            if (motion != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, motion, motionMemory);
            if (motionDepth != VK_NULL_HANDLE)
                vmaDestroyImage(allocator, motionDepth, motionDepthMemory);
            motion = motionDepth = VK_NULL_HANDLE;
            historySerial = 0u;
            for (PostImage *post :
                 {&postSource, &bloomFull, &bloomHalf, &bloomA, &bloomB, &focusA, &focusB, &focused, &history[0],
                  &history[1]})
            {
                if (post->framebuffer != VK_NULL_HANDLE)
                    vkDestroyFramebuffer(device, post->framebuffer, nullptr);
                if (post->view != VK_NULL_HANDLE)
                    vkDestroyImageView(device, post->view, nullptr);
                if (post->image != VK_NULL_HANDLE)
                    vmaDestroyImage(allocator, post->image, post->memory);
                *post = PostImage{};
            }
            if (outputFramebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(device, outputFramebuffer, nullptr);
            outputFramebuffer = VK_NULL_HANDLE;
            if (outputView != VK_NULL_HANDLE)
                vkDestroyImageView(device, outputView, nullptr);
            outputView = VK_NULL_HANDLE;
            framebuffer = VK_NULL_HANDLE;
            targetView = VK_NULL_HANDLE;
            depthView = VK_NULL_HANDLE;
            depth = VK_NULL_HANDLE;
            msaaView = VK_NULL_HANDLE;
            msaa = VK_NULL_HANDLE;
            target = VK_NULL_HANDLE;
            output = VK_NULL_HANDLE;
            hdrMemory = VK_NULL_HANDLE;
        }

        // An image the post stage draws into or samples, at one sample. One
        // drawn into is through `pass`, a bloom pass unless given.
        bool createPostImage(VkFormat format, VkImageUsageFlags usage, uint32_t w, uint32_t h, PostImage &out,
                             VkRenderPass pass = VK_NULL_HANDLE)
        {
            out.width = std::max(w, 1u);
            out.height = std::max(h, 1u);
            VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = format;
            imageInfo.extent = {out.width, out.height, 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            // The scene pass leaves what it drew in TRANSFER_SRC_OPTIMAL.
            if (pass == scenePass && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) != 0u)
                imageInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &out.image, &out.memory, nullptr), "post image"))
                return false;
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = out.image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (!check(vkCreateImageView(device, &view, nullptr, &out.view), "post view"))
                return false;
            if ((usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0u)
                return true;
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = pass != VK_NULL_HANDLE ? pass : bloomPass;
            fb.attachmentCount = 1;
            fb.pAttachments = &out.view;
            fb.width = out.width;
            fb.height = out.height;
            fb.layers = 1;
            return check(vkCreateFramebuffer(device, &fb, nullptr, &out.framebuffer), "post framebuffer");
        }

        // With x360 shading the main pass draws into an image of its own at
        // kHdrFormat, `target` here, and the given image is the output.
        bool ensureAttachments(VkImage image, uint32_t w, uint32_t h)
        {
            if ((x360 ? output : target) == image && image != VK_NULL_HANDLE && w == width && h == height)
                return true;
            vkDeviceWaitIdle(device);
            destroyAttachments();
            // Until all of it is made again, no size matches.
            width = height = 0u;

            VkImage frame = image;
            if (x360)
            {
                VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
                imageInfo.imageType = VK_IMAGE_TYPE_2D;
                imageInfo.format = kHdrFormat;
                imageInfo.extent = {w, h, 1};
                imageInfo.mipLevels = 1;
                imageInfo.arrayLayers = 1;
                imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
                imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
                imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT;
                VmaAllocationCreateInfo alloc{};
                alloc.usage = VMA_MEMORY_USAGE_AUTO;
                if (!check(vmaCreateImage(allocator, &imageInfo, &alloc, &frame, &hdrMemory, nullptr), "hdr frame"))
                    return false;
                output = image;
            }
            target = frame;

            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = frame;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = colorFormat;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (!check(vkCreateImageView(device, &view, nullptr, &targetView), "target view"))
                return false;

            const bool resolve = samples != VK_SAMPLE_COUNT_1_BIT;
            if (resolve && !createAttachment(colorFormat,
                                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (x360 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u),
                                             false, w, h, msaa, msaaMemory, msaaView))
                return false;
            if (!createAttachment(depthFormat,
                                  VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (x360 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u),
                                  false, w, h, depth, depthMemory, depthView))
                return false;

            const VkImageView plain[] = {targetView, depthView};
            const VkImageView resolved[] = {msaaView, depthView, targetView};
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = renderPass;
            fb.attachmentCount = resolve ? 3u : 2u;
            fb.pAttachments = resolve ? resolved : plain;
            fb.width = w;
            fb.height = h;
            fb.layers = 1;
            if (!check(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer), "framebuffer"))
                return false;
            width = w;
            height = h;
            if (!x360)
                return true;

            view.image = output;
            view.format = kColorFormat;
            if (!check(vkCreateImageView(device, &view, nullptr, &outputView), "output view"))
                return false;
            fb.renderPass = outputPass;
            fb.attachmentCount = 1;
            fb.pAttachments = &outputView;
            if (!check(vkCreateFramebuffer(device, &fb, nullptr, &outputFramebuffer), "output framebuffer"))
                return false;
            view.image = depth;
            view.format = depthFormat;
            view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            if (!check(vkCreateImageView(device, &view, nullptr, &depthOnlyView), "depth view"))
                return false;

            // The bloom at the 360's sizes over its 1280x720: extracted at
            // full size, then halved twice.
            for (PostImage &held : history)
                if (temporal && !createPostImage(kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w, h, held, scenePass))
                    return false;
            if (temporal)
            {
                if (!createAttachment(kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, false,
                                      w, h, motion, motionMemory, motionView, true) ||
                    !createAttachment(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, true, w, h, motionDepth,
                                      motionDepthMemory, motionDepthView, true))
                    return false;
                const VkImageView views[] = {motionView, motionDepthView};
                fb.renderPass = motionPass;
                fb.attachmentCount = 2;
                fb.pAttachments = views;
                if (!check(vkCreateFramebuffer(device, &fb, nullptr, &motionFramebuffer), "motion framebuffer"))
                    return false;
            }
            // Drawn into from the scene's samples, or copied into.
            return createPostImage(kHdrFormat,
                                   resolve ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT, w, h,
                                   postSource, scenePass) &&
                   createPostImage(kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w, h, focused, scenePass) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w, h, bloomFull) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w / 2u, h / 2u, bloomHalf) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w / 4u, h / 4u, bloomA) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w / 4u, h / 4u, bloomB) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w / 2u, h * 4u / 9u, focusA) &&
                   createPostImage(kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, w / 2u, h * 4u / 9u, focusB);
        }

        bool createBuffer(const void *data, VkDeviceSize bytes, VkBufferUsageFlags usage, VkBuffer &buffer,
                          VmaAllocation &memory)
        {
            return createBuffer({{data, bytes}}, usage, buffer, memory);
        }

        // A host-visible buffer filled from `parts`, back to back.
        bool createBuffer(const std::vector<std::pair<const void *, VkDeviceSize>> &parts, VkBufferUsageFlags usage,
                          VkBuffer &buffer, VmaAllocation &memory)
        {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            for (const auto &part : parts)
                info.size += part.second;
            info.usage = usage;
            VmaAllocationCreateInfo alloc{};
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
            alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo allocated{};
            if (!check(vmaCreateBuffer(allocator, &info, &alloc, &buffer, &memory, &allocated), "buffer"))
                return false;
            auto *out = static_cast<uint8_t *>(allocated.pMappedData);
            for (const auto &part : parts)
            {
                std::memcpy(out, part.first, static_cast<size_t>(part.second));
                out += part.second;
            }
            vmaFlushAllocation(allocator, memory, 0, VK_WHOLE_SIZE);
            return true;
        }

        // Every transient mesh of the frame into this slot's ring, before any
        // draw binds it: their sizes first, so the ring grows (if it must)
        // once and before use, then one copy each and one flush. A mesh some
        // normal-mapped x360 draw takes has its tangents built and put there
        // too, every frame, as its verts are new every frame.
        bool streamTransients(const Frame &frame, const std::vector<char> &x360Draws,
                              const std::vector<PushConstants> &pushes, uint64_t serial)
        {
            transientBindings.clear();
            VkDeviceSize bytes = 0;
            for (size_t i = 0; i < frame.draws.size(); ++i)
            {
                const MeshData *mesh = frame.draws[i].mesh.get();
                if (!mesh || !mesh->transient || mesh->verts.empty() || mesh->indices.empty())
                    continue;
                const auto added = transientBindings.try_emplace(mesh);
                // With room for each part to start on a multiple of its size.
                if (added.second)
                    bytes += mesh->verts.size() * sizeof(Vertex) + mesh->indices.size() * sizeof(uint16_t) + 64u;
                if (x360Draws[i] && (pushes[i].flags & kFlagNormalMap) != 0u && !added.first->second.mapped)
                {
                    added.first->second.mapped = true;
                    bytes += mesh->verts.size() * 4u * sizeof(float) + 16u;
                }
            }
            if (bytes == 0u)
                return true;

            TransientSlot &slot = transientData[serial % kFrameSlots];
            if (bytes > slot.capacity)
            {
                // This slot's last frame has retired, so the old buffer can go.
                if (slot.buffer != VK_NULL_HANDLE)
                    vmaDestroyBuffer(allocator, slot.buffer, slot.memory);
                slot = {};
                VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                info.size = std::max(kMinTransientBytes, bytes * 2u);
                info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
                VmaAllocationCreateInfo alloc{};
                alloc.usage = VMA_MEMORY_USAGE_AUTO;
                alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
                VmaAllocationInfo allocated{};
                if (!check(vmaCreateBuffer(allocator, &info, &alloc, &slot.buffer, &slot.memory, &allocated),
                           "transient meshes"))
                {
                    slot = {};
                    return false;
                }
                slot.mapped = static_cast<uint8_t *>(allocated.pMappedData);
                slot.capacity = info.size;
            }

            VkDeviceSize at = 0;
            const auto put = [&](const void *data, VkDeviceSize size, VkDeviceSize multiple) {
                at = (at + multiple - 1u) / multiple * multiple;
                std::memcpy(slot.mapped + at, data, static_cast<size_t>(size));
                at += size;
                return at - size;
            };
            for (auto &entry : transientBindings)
            {
                const MeshData &mesh = *entry.first;
                MeshBinding &binding = entry.second;
                binding.vertices = binding.indices = binding.tangents = slot.buffer;
                binding.vertexOffset = put(mesh.verts.data(), mesh.verts.size() * sizeof(Vertex), sizeof(Vertex));
                binding.indexOffset = put(mesh.indices.data(), mesh.indices.size() * sizeof(uint16_t), 4u);
                binding.indexCount = static_cast<uint32_t>(mesh.indices.size());
                binding.tangentOffset = binding.vertexOffset;
                if (binding.mapped)
                {
                    const std::vector<float> built = buildTangents(mesh);
                    binding.tangentOffset = put(built.data(), built.size() * sizeof(float), 16u);
                }
            }
            vmaFlushAllocation(allocator, slot.memory, 0, at);
            return true;
        }

        // Where `mesh` is bound from: this frame's ring for a transient one,
        // else buffers of its own, made the first time. `mapped`: the draw
        // reads tangents. Nothing to draw leaves it without vertices.
        MeshBinding bindingOf(const std::shared_ptr<const MeshData> &mesh, bool mapped, uint64_t serial)
        {
            if (mesh->transient)
            {
                const auto found = transientBindings.find(mesh.get());
                return found != transientBindings.end() ? found->second : MeshBinding{};
            }
            GpuMesh *gpu = gpuMesh(mesh, serial);
            if (!gpu)
                return {};
            MeshBinding binding{gpu->vertices, 0, gpu->indices, 0, gpu->indexCount, gpu->vertices, 0};
            if (mapped)
                binding.tangents = tangents(*gpu);
            return binding.tangents != VK_NULL_HANDLE ? binding : MeshBinding{};
        }

        GpuMesh *gpuMesh(const std::shared_ptr<const MeshData> &mesh, uint64_t serial)
        {
            auto found = meshes.find(mesh.get());
            if (found == meshes.end())
            {
                if (mesh->verts.empty() || mesh->indices.empty())
                    return nullptr;
                GpuMesh gpu;
                gpu.source = mesh;
                if (!createBuffer(mesh->verts.data(), mesh->verts.size() * sizeof(Vertex),
                                  VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, gpu.vertices, gpu.vertexMemory) ||
                    !createBuffer(mesh->indices.data(), mesh->indices.size() * sizeof(uint16_t),
                                  VK_BUFFER_USAGE_INDEX_BUFFER_BIT, gpu.indices, gpu.indexMemory))
                    return nullptr;
                gpu.indexCount = static_cast<uint32_t>(mesh->indices.size());
                ++stats.meshesCreated;
                stats.uploadBytes += mesh->verts.size() * sizeof(Vertex) + mesh->indices.size() * sizeof(uint16_t);
                found = meshes.emplace(mesh.get(), std::move(gpu)).first;
            }
            found->second.lastUsed = serial;
            found->second.lastSeen = frameAt;
            return &found->second;
        }

        // A crowd draw without what reaches behind the camera or past the
        // GS's 4096-pixel window, which XYOFFSET centres on the frame, or
        // null for none of it. GH1 sends none of those and clips nothing at
        // the near plane: a retail GS dump of small_club's SOLO_FAR02, crowd
        // full, holds no vertex past the window and none on the near plane's
        // depth. Ours clipped a member at the lens to a slice of it, so a
        // member goes without those triangles. A card, the rigid kind, goes
        // whole or not at all: retail shows none in GH1's basement on
        // flr_far_rt03, where one at the lens drew here as a few texels of
        // its sheet blown up.
        std::shared_ptr<const MeshData> inWindow(const DrawCall &draw, const float *mvp, const Frame &frame)
        {
            const MeshData &in = *draw.mesh;
            // Half the window over half the frame: where clip space meets it.
            const float xMax = 4096.0f / static_cast<float>(frame.width);
            const float yMax = 4096.0f / static_cast<float>(frame.height);
            std::vector<bool> out(in.verts.size());
            bool any = false;
            for (size_t v = 0; v < in.verts.size(); ++v)
            {
                const Vertex &vert = in.verts[v];
                float at[4] = {vert.pos[0], vert.pos[1], vert.pos[2], 1.0f};
                if (draw.skinned)
                {
                    // The skin, as mesh.vert has it: the weights are the colour.
                    std::fill(at, at + 4, 0.0f);
                    for (size_t b = 0; b < 4u; ++b)
                        for (size_t c = 0; c < 4u; ++c)
                            at[c] += vert.color[b] * (draw.bones[b][c] * vert.pos[0] + draw.bones[b][4 + c] * vert.pos[1] +
                                                      draw.bones[b][8 + c] * vert.pos[2] + draw.bones[b][12 + c]);
                }
                float clip[4];
                for (size_t c = 0; c < 4u; ++c)
                    clip[c] = mvp[c] * at[0] + mvp[4 + c] * at[1] + mvp[8 + c] * at[2] + mvp[12 + c] * at[3];
                out[v] = clip[3] <= 0.0f || std::fabs(clip[0]) > clip[3] * xMax || std::fabs(clip[1]) > clip[3] * yMax;
                any = any || out[v];
            }
            if (!any)
                return draw.mesh;
            if (!draw.skinned)
                return nullptr;
            std::vector<uint16_t> kept;
            for (size_t t = 0; t + 2u < in.indices.size(); t += 3u)
                if (!out[in.indices[t]] && !out[in.indices[t + 1u]] && !out[in.indices[t + 2u]])
                    kept.insert(kept.end(), in.indices.begin() + static_cast<std::ptrdiff_t>(t),
                                in.indices.begin() + static_cast<std::ptrdiff_t>(t + 3u));
            std::shared_ptr<const MeshData> &last = trimmed[draw.mesh.get()];
            if (!last || last->indices != kept)
                last = std::make_shared<const MeshData>(MeshData{in.verts, std::move(kept)});
            return last;
        }

        void destroyMesh(GpuMesh &mesh)
        {
            vmaDestroyBuffer(allocator, mesh.vertices, mesh.vertexMemory);
            vmaDestroyBuffer(allocator, mesh.indices, mesh.indexMemory);
            if (mesh.tangents != VK_NULL_HANDLE)
                vmaDestroyBuffer(allocator, mesh.tangents, mesh.tangentMemory);
        }

        // Frame::ahead's meshes and maps, uploaded for up to kAheadTime this
        // frame, those already up kept as if drawn, so the song's first frame
        // has nothing left to upload. The draws still to go. Called outside
        // the render pass.
        size_t uploadAhead(VkCommandBuffer cmd, const std::vector<DrawCall> &draws, uint64_t serial)
        {
            const Clock::time_point until = Clock::now() + kAheadTime;
            size_t left = 0;
            for (const DrawCall &draw : draws)
            {
                const bool room = Clock::now() < until;
                const Material &m = draw.material;
                const bool shaded = x360 && shadedX360(draw);
                const bool mesh = draw.mesh && !draw.mesh->transient;
                if (!room && !((!m.texture || textures.contains(m.texture.get())) &&
                               (!shaded || shadings.contains(m.shading.get())) &&
                               (!mesh || meshes.contains(draw.mesh.get()))))
                {
                    ++left;
                    continue;
                }
                if (m.texture)
                    gpuTexture(cmd, m.texture, serial);
                if (shaded)
                    gpuShading(cmd, m.shading, serial);
                GpuMesh *gpu = mesh ? gpuMesh(draw.mesh, serial) : nullptr;
                if (gpu && shaded && m.shading->normal)
                    tangents(*gpu);
            }
            return left;
        }

        // The mesh's tangent stream, built the first time it is asked for.
        VkBuffer tangents(GpuMesh &mesh)
        {
            if (mesh.tangents == VK_NULL_HANDLE)
            {
                const std::vector<float> built = buildTangents(*mesh.source);
                stats.uploadBytes += built.size() * sizeof(float);
                if (!createBuffer(built.data(), built.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                  mesh.tangents, mesh.tangentMemory))
                    mesh.tangents = VK_NULL_HANDLE;
            }
            return mesh.tangents;
        }

        // An x360 material's map set, its maps uploaded through `cmd` the
        // first time. A map it lacks is white. Called outside the render
        // pass.
        GpuShading *gpuShading(VkCommandBuffer cmd, const std::shared_ptr<const Shading> &shading, uint64_t serial)
        {
            const std::shared_ptr<const TextureData> *maps[5] = {&shading->normal, &shading->specular,
                                                                 &shading->glow, &shading->ramp, &shading->cube};
            VkImageView views[5]{};
            for (int i = 0; i < 5; ++i)
            {
                const auto &data = *maps[i] ? *maps[i] : (i == 4 ? whiteCube : white);
                const GpuTexture *texture = gpuTexture(cmd, data, serial);
                if (!texture)
                    return nullptr;
                views[i] = texture->view;
            }
            auto found = shadings.find(shading.get());
            if (found == shadings.end())
            {
                GpuShading gpu;
                gpu.source = shading;
                VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                setInfo.descriptorPool = pool;
                setInfo.descriptorSetCount = 1;
                setInfo.pSetLayouts = &mapsSetLayout;
                if (!check(vkAllocateDescriptorSets(device, &setInfo, &gpu.set), "maps set"))
                    return nullptr;
                found = shadings.emplace(shading.get(), std::move(gpu)).first;
            }
            GpuShading &gpu = found->second;
            gpu.lastUsed = serial;
            if (!std::equal(views, views + 5, gpu.views))
            {
                // Normal, specular and glow wrap; the ramp and the cube clamp.
                VkDescriptorImageInfo images[5];
                VkWriteDescriptorSet writes[5];
                for (uint32_t i = 0; i < 5u; ++i)
                {
                    images[i] = {samplers[i < 3u ? 2 : 0], views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    writes[i].dstSet = gpu.set;
                    writes[i].dstBinding = i;
                    writes[i].descriptorCount = 1;
                    writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    writes[i].pImageInfo = &images[i];
                }
                vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
                std::copy_n(views, 5, gpu.views);
            }
            return &gpu;
        }

        void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                          VkAccessFlags was, VkAccessFlags is, VkPipelineStageFlags before,
                          VkPipelineStageFlags after, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT)
        {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = {aspect, 0, 1, 0, 1};
            barrier.oldLayout = from;
            barrier.newLayout = to;
            barrier.srcAccessMask = was;
            barrier.dstAccessMask = is;
            vkCmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }

        // post.frag over the whole of the pass that is open.
        void postFill(VkCommandBuffer cmd, uint32_t w, uint32_t h, VkPipeline pipeline, VkDescriptorSet set,
                      const PostPush &push)
        {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {w, h}};
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, postLayout, 0, 1, &set, 0, nullptr);
            vkCmdPushConstants(cmd, postLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostPush), &push);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }

        // One full-target pass of post.frag.
        void postDraw(VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer into, uint32_t w, uint32_t h,
                      VkPipeline pipeline, VkDescriptorSet set, const PostPush &push)
        {
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass = pass;
            begin.framebuffer = into;
            begin.renderArea = {{0, 0}, {w, h}};
            vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
            postFill(cmd, w, h, pipeline, set, push);
            vkCmdEndRenderPass(cmd);
        }

        // What one pass of post.frag samples: its source, and for the world's
        // last pass its bloom, luminance map, depth of field's low picture
        // and the depth buffer. `blank` stands for what a pass does not read.
        void writePostSet(VkDescriptorSet set, VkImageView source, VkImageView blank,
                          VkImageView bloom = VK_NULL_HANDLE, VkImageView luminance = VK_NULL_HANDLE,
                          VkImageView blurred = VK_NULL_HANDLE, VkImageView depth = VK_NULL_HANDLE,
                          VkImageLayout depthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL)
        {
            const VkImageView views[5] = {source, bloom, luminance, blurred, depth};
            VkDescriptorImageInfo images[5];
            VkWriteDescriptorSet writes[5];
            for (uint32_t b = 0; b < 5u; ++b)
            {
                images[b] = {samplers[0], views[b] != VK_NULL_HANDLE ? views[b] : blank,
                             b == 4u && depth != VK_NULL_HANDLE ? depthLayout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                writes[b].dstSet = set;
                writes[b].dstBinding = b;
                writes[b].descriptorCount = 1;
                writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[b].pImageInfo = &images[b];
            }
            vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
        }

        // The 360's post stage over the world drawn so far, which the main
        // pass, just ended, left in the frame (TRANSFER_SRC_OPTIMAL): depth
        // of field's low picture and its blurs where the frame has any, bloom
        // taken from it at full size, halved twice and blurred, added back,
        // then the luminance map. All but the last of it: `last` is left for
        // postFill to draw with postPipeline and the frame slot's set 5 as
        // the main pass is taken up again (overPasses), which saves the
        // frame's samples a store and a load. `steadied`: the world was
        // drawn a part of a pixel off (record's jitter) and is first joined
        // to the frames before it. Called outside a render pass. False with
        // nothing for the last draw to read.
        bool runPost(VkCommandBuffer cmd, const Frame &frame, const Camera *world, uint64_t serial, bool steadied,
                     PostPush &last)
        {
            const GpuTexture *white1 = samples != VK_SAMPLE_COUNT_1_BIT ? gpuTexture(cmd, white, serial) : nullptr;
            if (white1)
            {
                // The scene's samples made one a pixel, straight into the
                // post stage's source, in place of what the main pass
                // resolved into the frame.
                imageBarrier(cmd, msaa, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                const VkDescriptorSet set = postSets[serial % kFrameSlots][kPostPasses - 2u];
                writePostSet(set, white1->view, white1->view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, msaaView,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                postDraw(cmd, scenePass, postSource.framebuffer, width, height, scenePipeline, set,
                         PostPush{{}, {}, 7u});
                imageBarrier(cmd, msaa, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                             VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                imageBarrier(cmd, postSource.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
            else
            {
                imageBarrier(cmd, postSource.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkImageCopy region{};
                region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.dstSubresource = region.srcSubresource;
                region.extent = {width, height, 1};
                vkCmdCopyImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, postSource.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                imageBarrier(cmd, postSource.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
            stamp(cmd, serial, 4u);

            const GpuTexture *blank = gpuTexture(cmd, white, serial);
            const GpuTexture *luminance = frame.luminance ? gpuTexture(cmd, frame.luminance, serial) : nullptr;
            if (!blank)
                return false;
            // Depth of field and the joining read the main pass's depth.
            const VkImageAspectFlags depthAspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            imageBarrier(cmd, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                         VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, depthAspect);

            VkDescriptorSet(&sets)[kPostPasses] = postSets[serial % kFrameSlots];
            // What the passes below take as the scene.
            VkImageView scene = postSource.view;
            if (steadied)
            {
                // The frames before count where the last frame was the one
                // before this, through the same camera, and the camera has
                // not cut to another shot since: a cut leaves its history
                // somewhere else in the room.
                const Matrix now = viewProjection(*world, frame.yRatio);
                PostPush join{{}, {}, 8u};
                const bool follows = historySerial != 0u && historySerial + 1u == serial &&
                                     historyCamera.id == world->id && !cutBetween(historyCamera, *world) &&
                                     undoneThen(now, historyViewProjection, join.reproject);
                join.params[2] = follows ? 1.0f : 0.0f;                PostImage &into = history[historyInto];
                writePostSet(sets[kPostPasses - 3u], postSource.view, blank->view,
                             follows ? history[historyInto ^ 1u].view : VK_NULL_HANDLE, VK_NULL_HANDLE, motionView,
                             depthOnlyView);
                postDraw(cmd, scenePass, into.framebuffer, width, height, scenePipeline, sets[kPostPasses - 3u], join);
                imageBarrier(cmd, into.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                scene = into.view;
                historyInto ^= 1u;
                historySerial = serial;
                historyCamera = *world;
                historyViewProjection = now;
            }
            writePostSet(sets[0], scene, blank->view);
            writePostSet(sets[1], bloomFull.view, blank->view);
            writePostSet(sets[2], bloomHalf.view, blank->view);
            writePostSet(sets[3], bloomA.view, blank->view);
            writePostSet(sets[4], bloomB.view, blank->view);
            writePostSet(sets[6], scene, blank->view);
            writePostSet(sets[7], focusA.view, blank->view);
            writePostSet(sets[8], focusB.view, blank->view);

            const auto texel = [](const PostImage &image)
            { return PostPush{{1.0f / static_cast<float>(image.width), 1.0f / static_cast<float>(image.height)}, {}, 1u}; };

            // Depth of field's low picture, blurred across then down by taps
            // set in the 360's 640x320 texels, whatever the size here.
            PostPush collapse = texel(postSource);
            collapse.mode = 5u;
            postDraw(cmd, bloomPass, focusA.framebuffer, focusA.width, focusA.height, bloomPipeline, sets[6], collapse);
            const float focusDown = 1.0f / 320.0f;
            const float focusAcross = 16.0f / (9.0f * 640.0f) * static_cast<float>(height) / static_cast<float>(width);
            postDraw(cmd, bloomPass, focusB.framebuffer, focusB.width, focusB.height, bloomPipeline, sets[7],
                     PostPush{{focusAcross, 0.0f}, {}, 6u});
            postDraw(cmd, bloomPass, focusA.framebuffer, focusA.width, focusA.height, bloomPipeline, sets[8],
                     PostPush{{0.0f, focusDown}, {}, 6u});

            postDraw(cmd, bloomPass, bloomFull.framebuffer, bloomFull.width, bloomFull.height, bloomPipeline, sets[0],
                     PostPush{{}, {}, 0u});
            postDraw(cmd, bloomPass, bloomHalf.framebuffer, bloomHalf.width, bloomHalf.height, bloomPipeline, sets[1],
                     texel(bloomFull));
            postDraw(cmd, bloomPass, bloomA.framebuffer, bloomA.width, bloomA.height, bloomPipeline, sets[2],
                     texel(bloomHalf));
            // One texel of the 360's 320x180 a tap, whatever the size here,
            // so the glow spreads as far across the picture.
            const float down = 1.0f / 180.0f;
            const float across = down * static_cast<float>(height) / static_cast<float>(width);
            postDraw(cmd, bloomPass, bloomB.framebuffer, bloomB.width, bloomB.height, bloomPipeline, sets[3],
                     PostPush{{0.0f, down}, {}, 2u});
            postDraw(cmd, bloomPass, bloomA.framebuffer, bloomA.width, bloomA.height, bloomPipeline, sets[4],
                     PostPush{{across, 0.0f}, {}, 2u});
            // gBloomIntensity as a Xenia frame of battle had it.
            last = PostPush{{0.0f, 0.0f, 1.0f, luminance ? 1.0f : 0.0f}, {}, 3u, steadied ? kSteadiedSharpen : 0.0f};
            PostPush mix{{}, {}, 3u, last.sharpen};
            focusOf(frame, world, mix.focus);
            if (mix.focus[3] > 0.0f)
            {
                // Depth of field's mix, and the sharpening before it, ahead
                // of the last draw.
                writePostSet(sets[9], scene, blank->view, VK_NULL_HANDLE, VK_NULL_HANDLE, focusA.view, depthOnlyView);
                postDraw(cmd, scenePass, focused.framebuffer, width, height, scenePipeline, sets[9], mix);
                imageBarrier(cmd, focused.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                scene = focused.view;
                last.sharpen = 0.0f;
            }
            writePostSet(sets[5], scene, blank->view, bloomA.view, luminance ? luminance->view : VK_NULL_HANDLE);
            imageBarrier(cmd, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                         VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                         depthAspect);
            return true;
        }

        // The finished frame into the given target through the 360's gamma
        // ramp, HUD and all as its DAC applies it, clamped to the target's
        // range. The main pass, just ended, left the frame in
        // TRANSFER_SRC_OPTIMAL; the target is left so too, as the PS2
        // shading's main pass leaves it.
        void drawOutput(VkCommandBuffer cmd, uint64_t serial)
        {
            const GpuTexture *blank = gpuTexture(cmd, white, serial);
            if (!blank)
                return;
            imageBarrier(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            const VkDescriptorSet set = postSets[serial % kFrameSlots][kPostPasses - 1u];
            writePostSet(set, targetView, blank->view);
            postDraw(cmd, outputPass, outputFramebuffer, width, height, bloomPipeline, set, PostPush{{}, {}, 4u});
        }

        // The descriptor pool holds kMaxTextures; keep a quarter spare.
        static constexpr size_t kTextureLimit = kMaxTextures - kMaxTextures / 4u;

        // Whether a mesh or texture goes, once no frame in flight reads it:
        // unused for kEvictAfter, or at once when `crowded`, or with nothing
        // but this cache holding its source, when no capture can hand that
        // pointer over again and it is garbage.
        template <typename Gpu>
        bool spent(const Gpu &gpu, bool crowded, uint64_t serial) const
        {
            if (gpu.lastUsed + kRetireAfter >= serial)
                return false;
            return crowded || gpu.lastSeen + kEvictAfter < frameAt || gpu.source.use_count() == 1;
        }

        void retire(uint64_t serial)
        {
            for (auto it = shadings.begin(); it != shadings.end();)
            {
                if (it->second.lastUsed + kRetireAfter < serial)
                {
                    vkFreeDescriptorSets(device, pool, 1, &it->second.set);
                    it = shadings.erase(it);
                }
                else
                    ++it;
            }
            // The tables are walked every kScanEvery frames, not every frame:
            // nothing in them is urgent within that.
            if (serial % kScanEvery != 0u)
                return;
            // Near the descriptor pool's end, nothing is kept past its frames
            // in flight.
            const bool crowded = textures.size() > kTextureLimit;
            for (auto it = meshes.begin(); it != meshes.end();)
            {
                if (spent(it->second, crowded, serial))
                {
                    destroyMesh(it->second);
                    it = meshes.erase(it);
                    ++stats.evicted;
                }
                else
                    ++it;
            }
            for (auto it = textures.begin(); it != textures.end();)
            {
                GpuTexture &texture = it->second;
                if (spent(texture, crowded, serial))
                {
                    destroyTexture(texture);
                    it = textures.erase(it);
                    ++stats.evicted;
                    continue;
                }
                if (texture.staging != VK_NULL_HANDLE && texture.uploaded + kRetireAfter < serial)
                {
                    vmaDestroyBuffer(allocator, texture.staging, texture.stagingMemory);
                    texture.staging = VK_NULL_HANDLE;
                    texture.stagingMemory = VK_NULL_HANDLE;
                }
                ++it;
            }
            // A rendered texture is keyed by its guest address, new with each
            // venue loaded; one not drawn for kEvictAfter goes, its key with
            // it once none of its generations is left.
            for (auto it = targets.begin(); it != targets.end();)
            {
                bool kept = false;
                for (TargetImage &t : it->second)
                {
                    if (t.color != VK_NULL_HANDLE && t.lastUsed + kRetireAfter < serial &&
                        t.lastSeen + kEvictAfter < frameAt)
                    {
                        destroyTarget(t);
                        ++stats.evicted;
                    }
                    kept = kept || t.color != VK_NULL_HANDLE;
                }
                it = kept ? std::next(it) : targets.erase(it);
            }
        }
    };

    SceneRenderer::SceneRenderer() = default;
    SceneRenderer::~SceneRenderer() = default;

    bool SceneRenderer::initialize(VkDevice device, VmaAllocator allocator, VkSampleCountFlagBits samples,
                                   bool everySample)
    {
        return create(device, allocator, samples, everySample, settings::hd(settings::kLookLighting));
    }

    bool SceneRenderer::create(VkDevice device, VmaAllocator allocator, VkSampleCountFlagBits samples, bool everySample,
                               bool x360)
    {
        m_state = std::make_unique<State>();
        m_state->device = device;
        m_state->allocator = allocator;
        m_state->samples = samples;
        m_state->everySample = everySample;
        m_state->temporalAsked = settings::get(settings::kTemporalAa) != 0;
        VmaAllocatorInfo allocatorInfo{};
        vmaGetAllocatorInfo(allocator, &allocatorInfo);
        VkFormatProperties depthProperties{};
        vkGetPhysicalDeviceFormatProperties(allocatorInfo.physicalDevice, m_state->depthFormat, &depthProperties);
        if ((depthProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0u)
            m_state->depthFormat = VK_FORMAT_D24_UNORM_S8_UINT;
        State &s = *m_state;
        s.x360 = x360;
        s.colorFormat = s.x360 ? kHdrFormat : kColorFormat;
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(allocatorInfo.physicalDevice, &properties);
        if (properties.limits.timestampComputeAndGraphics)
        {
            s.timePeriod = properties.limits.timestampPeriod;
            VkQueryPoolCreateInfo timesInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            timesInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            timesInfo.queryCount = State::kTimes;
            for (VkQueryPool &pool : s.times)
                if (vkCreateQueryPool(device, &timesInfo, nullptr, &pool) != VK_SUCCESS)
                    pool = VK_NULL_HANDLE;
        }
        if (!(s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false, false, s.renderPass) &&
              s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, true, false, s.firstPass) &&
              s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, true, true, s.resumePass) &&
              s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false, true, s.lastPass) &&
              s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false, true, s.overPasses[0], true) &&
              s.createPass(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, true, true, s.overPasses[1], true) &&
              s.createPass(VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false, false, s.targetPass) &&
              s.createDescriptorState() && s.createLayout()))
            return false;
        s.openPipelineCache();
        if (!s.x360)
        {
            s.createPipelines();
            return true;
        }
        if (!s.createPostPass(State::PostInto::kBloom, s.bloomPass) ||
            !s.createPostPass(State::PostInto::kOutput, s.outputPass))
            return false;
        s.bloomPipeline = s.createPostPipeline(State::PostInto::kBloom);
        s.postPipeline = s.createPostPipeline(State::PostInto::kFrame);
        s.temporal = settings::get(settings::kTemporalAa) != 0;
        if (!s.createPostPass(State::PostInto::kScene, s.scenePass) || (s.temporal && !s.createMotionPass()))
            return false;
        s.scenePipeline = s.createPostPipeline(State::PostInto::kScene);
        if (s.scenePipeline == VK_NULL_HANDLE)
            return false;
        if (s.bloomPipeline == VK_NULL_HANDLE || s.postPipeline == VK_NULL_HANDLE || !s.createShadowMaps())
            return false;
        s.createPipelines();
        return true;
    }

    void SceneRenderer::shutdown()
    {
        if (!m_state)
            return;
        State &s = *m_state;
        for (VkQueryPool pool : s.times)
            if (pool != VK_NULL_HANDLE)
                vkDestroyQueryPool(s.device, pool, nullptr);
        for (auto &entry : s.meshes)
            s.destroyMesh(entry.second);
        s.meshes.clear();
        for (auto &entry : s.textures)
            s.destroyTexture(entry.second);
        s.textures.clear();
        for (auto &entry : s.targets)
            for (TargetImage &image : entry.second)
                s.destroyTarget(image);
        s.targets.clear();
        for (VkSampler sampler : s.samplers)
            if (sampler != VK_NULL_HANDLE)
                vkDestroySampler(s.device, sampler, nullptr);
        for (FrameDataSlot &slot : s.frameData)
            if (slot.buffer != VK_NULL_HANDLE)
                vmaDestroyBuffer(s.allocator, slot.buffer, slot.memory);
        if (s.vectorBuffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(s.allocator, s.vectorBuffer, s.vectorMemory);
        for (TransientSlot &slot : s.transientData)
            if (slot.buffer != VK_NULL_HANDLE)
                vmaDestroyBuffer(s.allocator, slot.buffer, slot.memory);
        if (s.pool != VK_NULL_HANDLE)
            vkDestroyDescriptorPool(s.device, s.pool, nullptr);
        if (s.setLayout != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(s.device, s.setLayout, nullptr);
        if (s.frameDataSetLayout != VK_NULL_HANDLE)
            vkDestroyDescriptorSetLayout(s.device, s.frameDataSetLayout, nullptr);
        s.destroyAttachments();
        for (VkPipeline pipeline : s.pipelines)
            if (pipeline != VK_NULL_HANDLE)
                vkDestroyPipeline(s.device, pipeline, nullptr);
        if (s.pipelineCache != VK_NULL_HANDLE)
            vkDestroyPipelineCache(s.device, s.pipelineCache, nullptr);
        if (s.vertexShader != VK_NULL_HANDLE)
            vkDestroyShaderModule(s.device, s.vertexShader, nullptr);
        if (s.fragmentShader != VK_NULL_HANDLE)
            vkDestroyShaderModule(s.device, s.fragmentShader, nullptr);
        if (s.layout != VK_NULL_HANDLE)
            vkDestroyPipelineLayout(s.device, s.layout, nullptr);
        for (VkPipeline pipeline : s.x360Pipelines)
            if (pipeline != VK_NULL_HANDLE)
                vkDestroyPipeline(s.device, pipeline, nullptr);
        for (VkPipeline pipeline :
             {s.bloomPipeline, s.postPipeline, s.scenePipeline, s.shadowPipeline, s.motionPipeline})
            if (pipeline != VK_NULL_HANDLE)
                vkDestroyPipeline(s.device, pipeline, nullptr);
        for (State::ShadowMap &map : s.shadowMaps)
        {
            if (map.framebuffer != VK_NULL_HANDLE)
                vkDestroyFramebuffer(s.device, map.framebuffer, nullptr);
            if (map.view != VK_NULL_HANDLE)
                vkDestroyImageView(s.device, map.view, nullptr);
            if (map.image != VK_NULL_HANDLE)
                vmaDestroyImage(s.allocator, map.image, map.memory);
        }
        for (VkShaderModule module :
             {s.x360Vertex, s.x360Fragment, s.postVertex, s.postFragment, s.postWorldFragment, s.motionVertex,
              s.motionFragment})
            if (module != VK_NULL_HANDLE)
                vkDestroyShaderModule(s.device, module, nullptr);
        for (VkPipelineLayout layout : {s.x360Layout, s.postLayout})
            if (layout != VK_NULL_HANDLE)
                vkDestroyPipelineLayout(s.device, layout, nullptr);
        for (VkDescriptorSetLayout layout : {s.mapsSetLayout, s.postSetLayout})
            if (layout != VK_NULL_HANDLE)
                vkDestroyDescriptorSetLayout(s.device, layout, nullptr);
        for (VkRenderPass pass :
             {s.renderPass, s.firstPass, s.resumePass, s.lastPass, s.overPasses[0], s.overPasses[1], s.bloomPass,
              s.outputPass, s.scenePass, s.shadowPass, s.motionPass})
            if (pass != VK_NULL_HANDLE)
                vkDestroyRenderPass(s.device, pass, nullptr);
        if (s.targetPass != VK_NULL_HANDLE)
            vkDestroyRenderPass(s.device, s.targetPass, nullptr);
        m_state.reset();
    }

    bool SceneRenderer::record(VkCommandBuffer cmd, const Frame &frame, VkImage target, uint32_t width,
                               uint32_t height, uint64_t serial)
    {
        const VkSampleCountFlagBits samples = static_cast<VkSampleCountFlagBits>(msaaSamples());
        if (frame.hdLighting != m_state->x360 || samples != m_state->samples ||
            (settings::get(settings::kTemporalAa) != 0) != m_state->temporalAsked)
        {
            // The lighting changed, as it does between two games' songs, or
            // Video Settings changed msaa or temporal_aa: the passes,
            // pipelines and targets are all of one colour format and one
            // count of samples, so everything is made again for the other.
            const VkDevice device = m_state->device;
            const VmaAllocator allocator = m_state->allocator;
            const bool everySample = m_state->everySample;
            vkDeviceWaitIdle(device);
            shutdown();
            if (!create(device, allocator, samples, everySample, frame.hdLighting))
                return false;
        }
        State &s = *m_state;
        if (!s.ensureAttachments(target, width, height))
            return false;
        const uint32_t made = s.madeInVenue ? s.stats.meshesCreated + s.stats.texturesCreated : 0u;
        for (uint32_t most = mostMade(); made > most && !mostMade().compare_exchange_weak(most, made);)
        {
        }
        s.madeInVenue = frame.venue;
        s.stats.meshesCreated = s.stats.texturesCreated = s.stats.evicted = 0u;
        s.stats.uploadBytes = 0u;
        s.frameAt = Clock::now();
        s.takeTimes(cmd, serial);
        s.stamp(cmd, serial, 0u);

        // Textures upload before the pass begins.
        std::vector<const GpuTexture *> drawTextures(frame.draws.size(), nullptr);
        for (size_t i = 0; i < frame.draws.size(); ++i)
        {
            const std::shared_ptr<const TextureData> &data =
                frame.draws[i].material.texture ? frame.draws[i].material.texture : s.white;
            drawTextures[i] = s.gpuTexture(cmd, data, serial);
        }
        if (frame.ahead)
            aheadSeen(frame.ahead.get(), s.uploadAhead(cmd, *frame.ahead, serial));

        // Which draws x360 shading takes, with their map sets.
        std::vector<char> x360Draws(frame.draws.size(), 0);
        std::vector<const GpuShading *> drawShadings(frame.draws.size(), nullptr);
        // The shadow map each is lit under, -1 for none, and what a draw
        // without one has in its place.
        std::vector<int32_t> shadowOf(frame.draws.size(), -1);
        const size_t shadowCount = std::min<size_t>(frame.shadows.size(), kMaxShadows);
        const GpuTexture *noShadow = nullptr;
        if (s.x360)
        {
            noShadow = s.gpuTexture(cmd, s.white, serial);
            for (size_t i = 0; i < frame.draws.size(); ++i)
            {
                const DrawCall &draw = frame.draws[i];
                if (draw.shadowCaster || !shadedX360(draw) || !noShadow)
                    continue;
                drawShadings[i] = s.gpuShading(cmd, draw.material.shading, serial);
                x360Draws[i] = drawShadings[i] != nullptr;
                if (x360Draws[i] && draw.shadow != 0u && draw.shadow <= shadowCount &&
                    frame.shadows[draw.shadow - 1u] < frame.cameras.size())
                    shadowOf[i] = static_cast<int32_t>(draw.shadow - 1u);
            }
        }

        std::vector<Matrix> viewProjections;
        viewProjections.reserve(frame.cameras.size());
        for (const Camera &camera : frame.cameras)
            viewProjections.push_back(viewProjection(camera, frame.yRatio));
        // The world's camera: the one the first x360 draw into the picture
        // took.
        const Camera *worldCamera = nullptr;
        for (size_t i = 0; frame.venue && i < frame.draws.size() && !worldCamera; ++i)
            if (x360Draws[i] && frame.draws[i].camera < frame.cameras.size() &&
                frame.cameras[frame.draws[i].camera].target == 0u)
                worldCamera = &frame.cameras[frame.draws[i].camera];

        // Every skinned draw's four bones, every lit draw's lighting block
        // (or x360 block) and every environ tex gen's block, in draw order,
        // and for a mesh that moved since the last frame the matrix and
        // bones it had then (Stood).
        FrameDataSlot &data = s.frameData[serial % kFrameSlots];
        std::vector<int32_t> boneBases(frame.draws.size(), -1);
        std::vector<int32_t> lightBases(frame.draws.size(), -1);
        std::vector<int32_t> envBases(frame.draws.size(), -1);
        std::vector<int32_t> fogBases(frame.draws.size(), -1);
        std::vector<int32_t> stoodBases(frame.draws.size(), -1);
        std::vector<const State::Stood *> stood(frame.draws.size(), nullptr);
        std::vector<uint32_t> colorModes(frame.draws.size(), kColorVertex);
        s.stoodLast.swap(s.stoodNow);
        s.stoodNow.clear();
        if (s.stoodSerial + 1u != serial)
            s.stoodLast.clear();
        s.stoodSerial = serial;
        uint32_t used = 0;
        for (size_t i = 0; i < frame.draws.size(); ++i)
        {
            const DrawCall &draw = frame.draws[i];
            if (draw.skinned)
            {
                boneBases[i] = static_cast<int32_t>(used);
                used += milo::mesh::kBoneCount * 4u;
            }
            if (s.temporal && worldCamera && draw.mesh && !draw.mesh->transient && !draw.screen && !draw.crowd &&
                !draw.shadowCaster && draw.camera < frame.cameras.size() &&
                frame.cameras[draw.camera].id == worldCamera->id && frame.cameras[draw.camera].target == 0u)
            {
                const auto same = [](const State::Stood &a, const State::Stood &b)
                { return a.world == b.world && a.bones == b.bones; };
                const State::Stood stands{draw.world, draw.bones, multiply(draw.world, viewProjections[draw.camera])};
                const auto added = s.stoodNow.try_emplace(draw.mesh.get(), stands);
                if (!added.second && !same(added.first->second, stands))
                    added.first->second.many = true;
                const auto last = s.stoodLast.find(draw.mesh.get());
                if (last != s.stoodLast.end() && !last->second.many && !same(last->second, stands))
                {
                    stood[i] = &last->second;
                    stoodBases[i] = static_cast<int32_t>(used);
                    used += 4u + (draw.skinned ? milo::mesh::kBoneCount * 4u : 0u);
                }
            }
            colorModes[i] = colorMode(draw);
            if (x360Draws[i])
            {
                lightBases[i] = static_cast<int32_t>(used);
                used += kShadingVec4s;
            }
            else if (colorModes[i] == kColorAmbient || colorModes[i] == kColorDirectional ||
                     colorModes[i] == kColorPoint)
            {
                lightBases[i] = static_cast<int32_t>(used);
                used += kLightingVec4s;
            }
            if (draw.material.texGen == milo::mat::kTexGenEnviron ||
                draw.material.texGen == milo::mat::kTexGenProjected || draw.material.sphere)
            {
                envBases[i] = static_cast<int32_t>(used);
                used += kEnvTexGenVec4s;
            }
            // Fog (PsMat::Select, GH1 0x2ec130): the pass takes it and the
            // environ in use has it on. A rect in screen space has no depth
            // to fog by.
            const Environ &environment = draw.environment;
            if (!draw.screen && draw.material.fogPass && environment.fog && environment.fogStart != environment.fogEnd)
            {
                fogBases[i] = static_cast<int32_t>(used);
                used += kFogVec4s;
            }
        }
        if (!s.growFrameData(data, used))
            return false;
        for (size_t i = 0; i < frame.draws.size(); ++i)
        {
            if (fogBases[i] >= 0)
            {
                const Environ &environment = frame.draws[i].environment;
                data.mapped[fogBases[i]] = {{environment.fogStart, environment.fogEnd, 0.0f, 0.0f}};
                data.mapped[fogBases[i] + 1] = {{environment.fogColor[0], environment.fogColor[1],
                                                 environment.fogColor[2], 0.0f}};
            }
            if (boneBases[i] >= 0)
                std::memcpy(data.mapped + boneBases[i], frame.draws[i].bones.data(), sizeof(frame.draws[i].bones));
            if (stoodBases[i] >= 0)
            {
                std::memcpy(data.mapped + stoodBases[i], stood[i]->mvp.data(), sizeof(Matrix));
                if (frame.draws[i].skinned)
                    std::memcpy(data.mapped + stoodBases[i] + 4, stood[i]->bones.data(), sizeof(stood[i]->bones));
            }
            if (lightBases[i] >= 0 && x360Draws[i])
            {
                static const float kNoEye[3] = {};
                const uint32_t camera = frame.draws[i].camera;
                Matrix shadow;
                if (shadowOf[i] >= 0)
                    shadow = viewProjection(frame.cameras[frame.shadows[static_cast<size_t>(shadowOf[i])]], frame.yRatio);
                writeShading(frame.draws[i], camera < frame.cameras.size() ? frame.cameras[camera].eye : kNoEye,
                             shadowOf[i] >= 0 ? &shadow : nullptr, data.mapped + lightBases[i]);
                // The pass's samples a pixel, for a card drawn by coverage.
                data.mapped[lightBases[i] + 6].v[2] = static_cast<float>(s.samples);
            }
            else if (lightBases[i] >= 0)
                writeLighting(frame.draws[i], data.mapped + lightBases[i]);
            if (envBases[i] >= 0 && frame.draws[i].material.sphere)
                writeSphereTexGen(frame.draws[i], data.mapped + envBases[i]);
            else if (envBases[i] >= 0 && frame.draws[i].material.texGen == milo::mat::kTexGenProjected)
                writeProjTexGen(frame.draws[i], data.mapped + envBases[i]);
            else if (envBases[i] >= 0 && x360Draws[i])
            {
                // x360.vert reflects in the world: the material's rows alone.
                const float(&m)[3][3] = frame.draws[i].material.envRows;
                for (uint32_t r = 0; r < 3; ++r)
                    data.mapped[envBases[i] + r] = {{m[r][0], m[r][1], m[r][2], 0.0f}};
                data.mapped[envBases[i] + 3] = {{0.0f, 0.0f, 0.0f, 0.0f}};
            }
            else if (envBases[i] >= 0)
                writeEnvTexGen(frame.draws[i], frame.cameras[frame.draws[i].camera].eye, data.mapped + envBases[i]);
        }
        vmaFlushAllocation(s.allocator, data.memory, 0, VK_WHOLE_SIZE);

        // Which pass each draw goes into and which target image it samples.
        // A draw through a camera with a target opens that target's next
        // generation when the current one has been sampled since it was drawn.
        struct TargetRun
        {
            uint32_t tex;
            uint32_t generation;
            uint32_t width;
            uint32_t height;
            std::vector<size_t> draws;
            TargetImage *image = nullptr;
            // For a screen copy, which no draw goes into: where its texture's
            // first pixel is in the picture, and the draw it is made before.
            bool copied = false;
            int32_t x = 0;
            int32_t y = 0;
            size_t before = 0;
        };
        std::vector<TargetRun> runs;
        // A target as many times its size each way as the picture is its
        // machine's height, rounded up (two at 1080 lines for either, three
        // at 2160 for the 360's): a crowd card near the camera would show
        // its sheet's own pixels along its outline. Four at most, 16 times
        // the memory, with a level more each doubling.
        const uint32_t lines = s.x360 ? 720u : 480u;
        const uint32_t finer = std::clamp((height + lines - 1u) / lines, 1u, 4u);
        s.targetLevels = finer >= 4u ? 6u : finer >= 2u ? 5u : 4u;
        std::vector<int32_t> drawRun(frame.draws.size(), -1);
        std::vector<int32_t> sampleRun(frame.draws.size(), -1);
        std::vector<size_t> copyRuns; // in the order they are made
        {
            std::unordered_map<uint32_t, int32_t> current;
            std::unordered_map<uint32_t, bool> sampledSince;
            std::unordered_map<uint32_t, uint32_t> generations;
            // A copy is the size its texture covers of the picture as drawn
            // here, so the pixels it puts back are the ones it took.
            const float sx = static_cast<float>(width) / static_cast<float>(frame.width);
            const float sy = static_cast<float>(height) / static_cast<float>(frame.height);
            size_t nextCopy = 0;
            for (size_t i = 0; i < frame.draws.size(); ++i)
            {
                for (; nextCopy < frame.copies.size() && frame.copies[nextCopy].before <= i; ++nextCopy)
                {
                    const Frame::ScreenCopy &copy = frame.copies[nextCopy];
                    const int32_t x0 = static_cast<int32_t>(std::lround(static_cast<float>(copy.x) * sx));
                    const int32_t y0 = static_cast<int32_t>(std::lround(static_cast<float>(copy.y) * sy));
                    const int32_t x1 =
                        static_cast<int32_t>(std::lround(static_cast<float>(copy.x + static_cast<int32_t>(copy.width)) * sx));
                    const int32_t y1 =
                        static_cast<int32_t>(std::lround(static_cast<float>(copy.y + static_cast<int32_t>(copy.height)) * sy));
                    if (x1 <= x0 || y1 <= y0)
                        continue;
                    TargetRun run{copy.tex, generations[copy.tex]++, static_cast<uint32_t>(x1 - x0),
                                  static_cast<uint32_t>(y1 - y0), {}};
                    run.copied = true;
                    run.x = x0;
                    run.y = y0;
                    run.before = i;
                    runs.push_back(run);
                    copyRuns.push_back(runs.size() - 1u);
                    current.insert_or_assign(copy.tex, static_cast<int32_t>(runs.size() - 1u));
                    sampledSince[copy.tex] = false;
                }
                const DrawCall &draw = frame.draws[i];
                if (draw.camera >= frame.cameras.size())
                    continue;
                if (draw.shadowCaster)
                {
                    drawRun[i] = INT32_MAX; // into its shadow map alone
                    continue;
                }
                const uint32_t rt = draw.material.renderTarget;
                if (rt != 0u)
                {
                    const auto found = current.find(rt);
                    if (found != current.end())
                    {
                        sampleRun[i] = found->second;
                        sampledSince[rt] = true;
                    }
                }
                const Camera &camera = frame.cameras[draw.camera];
                if (camera.target == 0u)
                    continue;
                if (camera.targetWidth == 0u || camera.targetHeight == 0u)
                {
                    drawRun[i] = INT32_MAX; // into a target with no size: nowhere
                    continue;
                }
                auto found = current.find(camera.target);
                if (found == current.end() || sampledSince[camera.target])
                {
                    runs.push_back({camera.target, generations[camera.target]++, camera.targetWidth * finer,
                                    camera.targetHeight * finer, {}});
                    found = current.insert_or_assign(camera.target, static_cast<int32_t>(runs.size() - 1u)).first;
                    sampledSince[camera.target] = false;
                }
                drawRun[i] = found->second;
                runs[found->second].draws.push_back(i);
            }
        }
        // Each target's generations are sized before any is taken, since
        // growing the list would move the ones already handed out.
        for (const TargetRun &run : runs)
        {
            std::vector<TargetImage> &images = s.targets[run.tex];
            if (images.size() <= run.generation)
                images.resize(run.generation + 1u);
        }
        // Stamped once made: remade at a new size, it starts over blank.
        for (TargetRun &run : runs)
            if ((run.image = s.targetImage(run.tex, run.generation, run.width, run.height, run.copied)))
            {
                run.image->lastUsed = serial;
                run.image->lastSeen = s.frameAt;
            }

        s.addVectorTables();
        std::vector<PushConstants> pushes(frame.draws.size());
        for (size_t i = 0; i < frame.draws.size(); ++i)
        {
            const DrawCall &draw = frame.draws[i];
            if (draw.camera >= viewProjections.size())
                continue;
            const Material &material = draw.material;
            PushConstants &push = pushes[i];
            push.textBase = material.vectorTable >= 0 && static_cast<size_t>(material.vectorTable) < s.vectorTables.size()
                                ? s.vectorTables[static_cast<size_t>(material.vectorTable)]
                                : -1;
            const Matrix mvp = draw.screen ? draw.world : multiply(draw.world, viewProjections[draw.camera]);
            std::memcpy(push.mvp, mvp.data(), sizeof(push.mvp));
            std::memcpy(push.matColor, material.color, sizeof(push.matColor));
            push.flags = colorModes[i];
            if (material.prelit)
                push.flags |= kFlagPrelit;
            if (material.vertDyn)
                push.flags |= kFlagVertDyn;
            // A src-alpha blend without alpha_cut tests alpha the same way but
            // still writes Z where it fails (TEST 0x200d, PsMat::Update
            // 0x19d10c), leaving colour and the alpha bit alone. With no Z to
            // write that is alpha_cut's discard. With Z to write the fragment
            // is kept: its alpha of 0 leaves the colour, but it sets or
            // clears the bit where retail leaves it.
            const bool noZWrite = material.zMode == milo::mat::kZDisable || material.zMode == milo::mat::kZTransparent;
            const uint32_t blend = x360Draws[i] ? fadedBlend(draw) : material.blend;
            // A 360 Mat that blends by alpha and writes depth (a guitar's
            // strings, lines on a clear card over its neck) leaves no depth
            // where it is clear: what is drawn later behind the card shows.
            if (material.alphaCut || (blend == milo::mat::kBlendSrcAlpha && (noZWrite || x360Draws[i])))
                push.flags |= kFlagAlphaCut;
            // A guitar's strings are drawn straight after it, before the
            // room behind: a texel blended there mixes with the cleared
            // picture, black, and its depth keeps the room out. They are
            // drawn by coverage and not blended: the strings alone, by their
            // mesh's name, as a venue's glow card of the same Mat state is
            // faint all over and would come out a grey block.
            if (x360Draws[i] && blend == milo::mat::kBlendSrcAlpha && !noZWrite && draw.strings)
                push.flags |= kFlagCutHalf;
            // A crowd card's outline, cut at the GS's 1, runs along its
            // sheet's texels; cut at a half it runs between them, straight
            // where the sheet is drawn larger than it is.
            if (material.renderTarget != 0u && finer > 1u)
                push.flags |= kFlagCutHalf;
            if (blend == milo::mat::kBlendSrc && !material.alphaWrite)
                push.flags |= kFlagSetAlpha;
            // Intensify raises a textured pass's rgb scale from 128 to 255.
            if ((material.texture || material.renderTarget != 0u) && material.intensify)
                push.flags |= kFlagIntensify;
            push.flags |= (draw.skinBones - 1u) << kSkinBonesShift;
            if (material.highlight)
                push.flags |= kFlagHighlight;
            if (material.decal)
                push.flags |= kFlagDecal;
            if (material.add16)
                push.flags |= kFlagAdd16;
            push.boneBase = boneBases[i];
            push.lightBase = lightBases[i];
            push.envBase = envBases[i];
            push.fogBase = fogBases[i];
            // A draw on the screen has no camera and nothing to clip.
            if (!draw.screen)
                push.flags |= static_cast<uint32_t>(std::clamp(frame.cameras[draw.camera].zRange[0], 0.0f, 1.0f) * 200.0f + 0.5f)
                              << kZStartShift;
            if (material.sphere)
                push.flags |= kFlagSphere;
            if (material.spread)
                push.flags |= kFlagSpread;
            if (material.texGen == milo::mat::kTexGenProjected)
                push.flags |= kFlagProjected;
            std::memcpy(push.uvRows, material.uvXfm, sizeof(push.uvRows));
            std::memcpy(push.uvOffset, material.uvXfm + 4, sizeof(push.uvOffset));
            if (x360Draws[i])
            {
                const Shading &shading = *material.shading;
                push.flags |= (shading.normal ? kFlagNormalMap : 0u) | (shading.specular ? kFlagSpecularMap : 0u) |
                              (shading.glow ? kFlagGlowMap : 0u) | (shading.ramp ? kFlagRamp : 0u) |
                              (shading.cube ? kFlagCube : 0u) | (shading.normalize ? kFlagNormalize : 0u);
            }
            if (shadowOf[i] >= 0)
                push.flags |= kFlagShadow;
        }
        writeDrawDump(frame, pushes.data(), data.mapped, x360Draws.data(), kShadingVec4s);
        // Transient meshes into this frame's ring, before anything binds it.
        if (!s.streamTransients(frame, x360Draws, pushes, serial))
            return false;

        // The post stage runs once the world is drawn, before what is drawn
        // over it: after the last draw through the world's camera (the
        // track and HUD come later, through their own), a screen rect drawn
        // while it was current being one of them: the world's flares and
        // fades, which the 360 also draws before its post stage. The 360
        // tells them apart by depth instead (gUIPlaneDistance).
        size_t postBefore = SIZE_MAX;
        for (size_t i = 0; worldCamera && i < frame.draws.size(); ++i)
            if (drawRun[i] < 0 && frame.draws[i].camera < frame.cameras.size() &&
                (frame.draws[i].screen ? frame.draws[i].under : frame.cameras[frame.draws[i].camera].id) ==
                    worldCamera->id)
                postBefore = i + 1u;

        // The temporal_aa setting: the world is drawn a part of a pixel off
        // its place, a different part each frame of eight, and the post
        // stage joins the frames (runPost), so each pixel comes to hold what
        // lies all across it. Only where the world's camera has the whole
        // picture, which the joining takes it to.
        bool steadied = false;
        if (s.motionPipeline != VK_NULL_HANDLE && postBefore != SIZE_MAX)
        {
            const float *rect = worldCamera->rect;
            steadied = rect[0] == 0.0f && rect[1] == 0.0f && rect[2] == 1.0f && rect[3] == 1.0f;
        }
        const uint32_t turn = static_cast<uint32_t>(serial % 8u) + 1u;
        const float jitter[2] = {halton(turn, 2u) - 0.5f, halton(turn, 3u) - 0.5f};

        // Bound state outlives a render pass, so the frame data is bound once.
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 1, 1, &data.set, 0, nullptr);
        uint32_t boundCamera = UINT32_MAX;
        bool boundShifted = false;
        VkPipeline boundPipeline = VK_NULL_HANDLE;
        // One draw into whichever pass is open, `w` by `h`, `jittered` when
        // it is the world's. A rect in screen space stays put: shifted, one
        // over the whole picture leaves a column at its edge half covered.
        const auto drawOne = [&](size_t i, float w, float h, bool jittered) {
            const DrawCall &draw = frame.draws[i];
            const VkDescriptorSet *sets = drawTextures[i] ? drawTextures[i]->sets : nullptr;
            if (draw.material.renderTarget != 0u)
            {
                // A rendered texture nothing drew this frame reads as nothing.
                const TargetImage *image = sampleRun[i] >= 0 ? runs[sampleRun[i]].image : nullptr;
                sets = image ? image->sets : nullptr;
            }
            if (!draw.mesh || !sets || draw.camera >= viewProjections.size())
                return;
            if (frame.cameras[draw.camera].rect[2] <= 0.0f || frame.cameras[draw.camera].rect[3] <= 0.0f)
                return;
            const std::shared_ptr<const MeshData> shown =
                draw.crowd ? s.inWindow(draw, pushes[i].mvp, frame) : draw.mesh;
            if (!shown)
                return;
            const bool x360Family = x360Draws[i] != 0;
            const MeshBinding mesh =
                s.bindingOf(shown, x360Family && (pushes[i].flags & kFlagNormalMap) != 0u, serial);
            if (mesh.vertices == VK_NULL_HANDLE)
                return;
            const bool shifted = jittered && !draw.screen;
            if (draw.camera != boundCamera || shifted != boundShifted)
            {
                // The camera's rect, as PsCam::Select sets its viewport and
                // scissor (0x19c504).
                const float *rect = frame.cameras[draw.camera].rect;
                const float *clip = frame.cameras[draw.camera].clip;
                VkViewport viewport{rect[0] * w + (shifted ? jitter[0] : 0.0f),
                                    rect[1] * h + (shifted ? jitter[1] : 0.0f), rect[2] * w, rect[3] * h, 0.0f, 1.0f};
                const int32_t x0 = static_cast<int32_t>(std::clamp(std::max(rect[0], clip[0]), 0.0f, 1.0f) * w);
                const int32_t y0 = static_cast<int32_t>(std::clamp(std::max(rect[1], clip[1]), 0.0f, 1.0f) * h);
                const int32_t x1 = static_cast<int32_t>(std::clamp(std::min(rect[0] + rect[2], clip[2]), 0.0f, 1.0f) * w);
                const int32_t y1 = static_cast<int32_t>(std::clamp(std::min(rect[1] + rect[3], clip[3]), 0.0f, 1.0f) * h);
                VkRect2D scissor{{x0, y0}, {static_cast<uint32_t>(x1 > x0 ? x1 - x0 : 0),
                                            static_cast<uint32_t>(y1 > y0 ? y1 - y0 : 0)}};
                vkCmdSetViewport(cmd, 0, 1, &viewport);
                vkCmdSetScissor(cmd, 0, 1, &scissor);
                boundCamera = draw.camera;
                boundShifted = shifted;
            }
            const Material &material = draw.material;
            const VkPipeline pipeline = s.pipeline(x360Family ? fadedBlend(draw) : material.blend, material.zMode,
                                                   material.alphaWrite, material.destAlphaTest, x360Family);
            if (pipeline == VK_NULL_HANDLE)
                return;
            if (pipeline != boundPipeline)
            {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                boundPipeline = pipeline;
            }
            const VkPipelineLayout layout = x360Family ? s.x360Layout : s.layout;
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(PushConstants), &pushes[i]);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
                                    &sets[material.texWrap ? 1 : 0], 0, nullptr);
            if (x360Family)
            {
                const VkDescriptorSet maps[2] = {
                    drawShadings[i]->set,
                    shadowOf[i] >= 0 ? s.shadowMaps[shadowOf[i]].set : noShadow->sets[0],
                };
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 2, maps, 0, nullptr);
            }
            if (x360Family)
                vkCmdBindVertexBuffers(cmd, 1, 1, &mesh.tangents, &mesh.tangentOffset);
            vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.vertices, &mesh.vertexOffset);
            vkCmdBindIndexBuffer(cmd, mesh.indices, mesh.indexOffset, VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(cmd, mesh.indexCount, 1, 0, 0, 0);
        };

        // Each shadow map's casters, through its light's camera: depth alone,
        // cleared to the far plane.
        for (size_t map = 0; s.x360 && map < shadowCount; ++map)
        {
            VkClearValue clear{};
            clear.depthStencil = {0.0f, 0};
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass = s.shadowPass;
            begin.framebuffer = s.shadowMaps[map].framebuffer;
            begin.renderArea = {{0, 0}, {kShadowSize, kShadowSize}};
            begin.clearValueCount = 1;
            begin.pClearValues = &clear;
            vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(kShadowSize), static_cast<float>(kShadowSize),
                                      0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, {kShadowSize, kShadowSize}};
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            const VkPipeline pipeline =
                s.pipeline(milo::mat::kBlendSrc, milo::mat::kZNormal, false, false, false, true);
            for (size_t i = 0; pipeline != VK_NULL_HANDLE && i < frame.draws.size(); ++i)
            {
                const DrawCall &draw = frame.draws[i];
                if (!draw.shadowCaster || draw.camera != frame.shadows[map] || !draw.mesh)
                    continue;
                const MeshBinding mesh = s.bindingOf(draw.mesh, false, serial);
                if (mesh.vertices == VK_NULL_HANDLE)
                    continue;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(PushConstants), &pushes[i]);
                vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.vertices, &mesh.vertexOffset);
                vkCmdBindIndexBuffer(cmd, mesh.indices, mesh.indexOffset, VK_INDEX_TYPE_UINT16);
                vkCmdDrawIndexed(cmd, mesh.indexCount, 1, 0, 0, 0);
            }
            vkCmdEndRenderPass(cmd);
            boundPipeline = VK_NULL_HANDLE;
        }
        s.stamp(cmd, serial, 1u);

        // Targets first, so a draw sampling one reads what this frame drew
        // into it, in order of first use.
        for (const TargetRun &run : runs)
        {
            if (!run.image || run.copied)
                continue;
            // Transparent black, as the GS reads memory nothing drew.
            VkClearValue clears[2]{};
            clears[1].depthStencil = {0.0f, 0};
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass = s.targetPass;
            begin.framebuffer = run.image->framebuffer;
            begin.renderArea = {{0, 0}, {run.width, run.height}};
            begin.clearValueCount = 2;
            begin.pClearValues = clears;
            vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
            boundCamera = UINT32_MAX;
            for (size_t i : run.draws)
                drawOne(i, static_cast<float>(run.width), static_cast<float>(run.height), false);
            vkCmdEndRenderPass(cmd);
            s.fillTargetLevels(cmd, *run.image);
        }
        if (steadied)
        {
            // The world's meshes that moved, drawn again as steps back to
            // where they were (Stood): those that leave their depth in the
            // scene all over, which is what the joining knows a mesh by.
            VkClearValue cleared[2]{};
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            begin.renderPass = s.motionPass;
            begin.framebuffer = s.motionFramebuffer;
            begin.renderArea = {{0, 0}, {width, height}};
            begin.clearValueCount = 2;
            begin.pClearValues = cleared;
            vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &begin.renderArea);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.motionPipeline);
            for (size_t i = 0; i < postBefore; ++i)
            {
                const DrawCall &draw = frame.draws[i];
                if (stoodBases[i] < 0 || draw.material.zMode == milo::mat::kZDisable ||
                    draw.material.zMode == milo::mat::kZTransparent)
                    continue;
                const MeshBinding mesh = s.bindingOf(draw.mesh, false, serial);
                if (mesh.vertices == VK_NULL_HANDLE)
                    continue;
                PushConstants push = pushes[i];
                push.envBase = stoodBases[i]; // motion.vert's wasBase
                vkCmdPushConstants(cmd, s.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(PushConstants), &push);
                vkCmdBindVertexBuffers(cmd, 0, 1, &mesh.vertices, &mesh.vertexOffset);
                vkCmdBindIndexBuffer(cmd, mesh.indices, mesh.indexOffset, VK_INDEX_TYPE_UINT16);
                vkCmdDrawIndexed(cmd, mesh.indexCount, 1, 0, 0, 0);
            }
            vkCmdEndRenderPass(cmd);
            boundPipeline = VK_NULL_HANDLE;
        }
        s.stamp(cmd, serial, 2u);

        VkClearValue clears[2]{};
        for (int i = 0; i < 4; ++i)
            clears[0].color.float32[i] = frame.clear[i];
        // The clear writes the clear colour's alpha, whose top bit 1.0 sets.
        clears[1].depthStencil = {0.0f, frame.clear[3] >= 1.0f ? 1u : 0u};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = copyRuns.empty() && postBefore == SIZE_MAX ? s.renderPass : s.firstPass;
        begin.framebuffer = s.framebuffer;
        begin.renderArea = {{0, 0}, {width, height}};
        begin.clearValueCount = 2;
        begin.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        boundCamera = UINT32_MAX;
        size_t nextCopy = 0;
        for (size_t i = 0; i <= frame.draws.size(); ++i)
        {
            const bool post = i == postBefore;
            const bool drawn = i < frame.draws.size() && drawRun[i] < 0;
            if (!drawn && !post)
                continue;
            const bool copy = drawn && nextCopy < copyRuns.size() && runs[copyRuns[nextCopy]].before <= i;
            if (copy || post)
            {
                // The pass ends with the picture so far in the target, is
                // copied from or post processed, and goes on from what it
                // kept.
                vkCmdEndRenderPass(cmd);
                // The post stage's last draw opens the pass that follows it.
                PostPush last;
                bool over = false;
                const auto open = [&](bool more) {
                    begin.renderPass = over ? s.overPasses[more ? 1 : 0] : more ? s.resumePass : s.lastPass;
                    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
                    boundCamera = UINT32_MAX;
                    if (over)
                        s.postFill(cmd, width, height, s.postPipeline, s.postSets[serial % kFrameSlots][5], last);
                    over = false;
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 1, 1, &data.set, 0,
                                            nullptr);
                    boundPipeline = VK_NULL_HANDLE;
                };
                if (post)
                {
                    s.stamp(cmd, serial, 3u);
                    over = s.runPost(cmd, frame, worldCamera, serial, steadied, last);
                    s.stamp(cmd, serial, 5u);
                    // What draws next copies the picture as the post stage
                    // left it (the track's far end, drawn back over itself):
                    // a pass with no more in it puts that in the target.
                    if (copy)
                    {
                        open(true);
                        vkCmdEndRenderPass(cmd);
                    }
                }
                for (; copy && nextCopy < copyRuns.size() && runs[copyRuns[nextCopy]].before <= i; ++nextCopy)
                {
                    const TargetRun &run = runs[copyRuns[nextCopy]];
                    if (run.image)
                        s.copyFromTarget(cmd, *run.image, run.x, run.y);
                }
                open(nextCopy < copyRuns.size() || (postBefore != SIZE_MAX && i < postBefore));
            }
            if (drawn)
                drawOne(i, static_cast<float>(width), static_cast<float>(height), steadied && i < postBefore);
        }
        vkCmdEndRenderPass(cmd);
        s.stamp(cmd, serial, 6u);
        if (s.x360)
            s.drawOutput(cmd, serial);
        s.stamp(cmd, serial, 7u);
        s.retire(serial);
        return true;
    }

    SceneStats SceneRenderer::stats() const
    {
        return m_state ? m_state->stats : SceneStats{};
    }
}
