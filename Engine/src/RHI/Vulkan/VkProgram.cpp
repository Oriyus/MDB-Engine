// The Vulkan backend: programs (GLSL -> SPIR-V with glslang, reflection), uniforms, pipelines, descriptor sets, draw
// state, passes and draws.
#if MDB_VULKAN
#include "RHI/Vulkan/VkInternal.h"
#include "Core/Log.h"
#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Include/Types.h>
#include <SPIRV/GlslangToSpv.h>
#include <algorithm>
#include <cstring>

namespace Engine::Gfx::Vk {

    // ---- compiling ----
    static bool g_GlslangReady = false;

    static EShLanguage StageOf(int i, bool compute) { return compute ? EShLangCompute : (i == 0 ? EShLangVertex : EShLangFragment); }

    static VkShaderModule MakeModule(const std::vector<unsigned int>& spirv) {
        VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        ci.codeSize = spirv.size() * 4;
        ci.pCode = spirv.data();
        VkShaderModule m = VK_NULL_HANDLE;
        Check(vkCreateShaderModule(S().Device, &ci, nullptr, &m), "shader module");
        return m;
    }

    static VkImageViewType ViewTypeOf(const glslang::TSampler& smp) {
        switch (smp.dim) {
        case glslang::EsdCube: return smp.isArrayed() ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
        case glslang::Esd3D: return VK_IMAGE_VIEW_TYPE_3D;
        default: return smp.isArrayed() ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        }
    }
    static uint8_t SampledOf(glslang::TBasicType t) { return t == glslang::EbtInt ? 1 : t == glslang::EbtUint ? 2 : 0; }

    static std::string Strip(std::string name) {
        while (name.size() > 3 && name.compare(name.size() - 3, 3, "[0]") == 0) name.resize(name.size() - 3);
        return name;
    }

    uint32_t CreateProgram(const ProgramSource& src, std::string& error) {
        auto& s = S();
        if (!g_GlslangReady) { glslang::InitializeProcess(); g_GlslangReady = true; }
        const bool compute = !src.Compute.empty();
        const std::string* texts[2] = { compute ? &src.Compute : &src.Vertex, &src.Fragment };
        const std::string* paths[2] = { compute ? &src.ComputePath : &src.VertexPath, &src.FragmentPath };
        const int stages = compute ? 1 : 2;
        const EShMessages msg = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
        std::unique_ptr<glslang::TShader> shaders[2];
        glslang::TProgram linked;
        for (int i = 0; i < stages; i++) {
            const EShLanguage stage = StageOf(i, compute);
            shaders[i] = std::make_unique<glslang::TShader>(stage);
            glslang::TShader& sh = *shaders[i];
            const char* text = texts[i]->c_str();
            const char* name = paths[i]->c_str();
            sh.setStringsWithLengthsAndNames(&text, nullptr, &name, 1);
            sh.setPreamble("#define MDB_VULKAN 1\n");
            sh.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
            sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
            sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
            sh.setEnvInputVulkanRulesRelaxed();
            sh.setGlobalUniformBlockName("gl_DefaultUniformBlock");
            sh.setGlobalUniformSet(0);
            sh.setGlobalUniformBinding(kDefaultBlock);
            sh.setAutoMapBindings(true);
            sh.setAutoMapLocations(true);
            sh.setShiftBinding(glslang::EResTexture, kTextureBase);
            sh.setShiftBinding(glslang::EResSampler, kTextureBase);
            sh.setShiftBinding(glslang::EResSsbo, kStorageBase);
            sh.setShiftBinding(glslang::EResUbo, kUniformBase);
            sh.setShiftBinding(glslang::EResImage, kImageBase);
            if (!sh.parse(GetDefaultResources(), 450, ENoProfile, false, false, msg)) {
                error = std::string(*paths[i]) + ":\n" + sh.getInfoLog();
                return 0;
            }
            linked.addShader(&sh);
        }
        // The GLSL IO mapper matches varyings by name across the stages, as GL links them (the default resolver numbers each
        // stage's in / out by declaration order: foliage.vert declares its outputs in another order than lit.vert, and
        // lit.frag read the wrong ones: NaN grass)
        std::unique_ptr<glslang::TIoMapper> ioMapper(glslang::GetGlslIoMapper());
        std::unique_ptr<glslang::TIoMapResolver> resolver;
        bool ok = linked.link(msg);
        if (ok) {
            resolver.reset(linked.getGlslIoResolver(StageOf(0, compute)));   // (the mapper needs one; it covers every stage)
            ok = resolver && linked.mapIO(resolver.get(), ioMapper.get());
        }
        if (!ok) {
            error = std::string("link: ") + linked.getInfoLog();
            return 0;
        }
        linked.buildReflection(EShReflectionDefault | EShReflectionSeparateBuffers | EShReflectionAllBlockVariables);

        auto p = std::make_unique<Program>();
        p->Compute = compute;
        p->Name = compute ? src.ComputePath : src.VertexPath + " + " + src.FragmentPath;
        for (int i = 0; i < stages; i++) {
            std::vector<unsigned int> spirv;
            glslang::SpvOptions opt;
            opt.disableOptimizer = true;
            glslang::GlslangToSpv(*linked.getIntermediate(StageOf(i, compute)), spirv, &opt);
            p->Modules[i] = MakeModule(spirv);
        }

        // ---- reflection: resources ----
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        auto addBinding = [&](uint32_t binding, VkDescriptorType type, uint32_t count) {
            for (auto& b : bindings) if (b.binding == binding) return false;
            VkDescriptorSetLayoutBinding b{};
            b.binding = binding;
            b.descriptorType = type;
            b.descriptorCount = std::max(1u, count);
            b.stageFlags = VK_SHADER_STAGE_ALL;
            bindings.push_back(b);
            return true;
        };
        int blockIndex = -1;
        for (int i = 0; i < linked.getNumUniformBlocks(); i++) {
            const glslang::TObjectReflection& b = linked.getUniformBlock(i);
            const int binding = b.getBinding();
            if (binding < 0) continue;
            Program::Res r;
            r.Binding = (uint32_t)binding;
            r.Name = b.name;
            if (b.name == "gl_DefaultUniformBlock") {
                r.K = Program::Kind::Block;
                blockIndex = i;
                p->Block.assign((size_t)std::max(b.size, 16), 0);
                addBinding(r.Binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1);
            }
            else {
                r.K = Program::Kind::Uniform;
                r.Slot = r.Binding - kUniformBase;
                addBinding(r.Binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1);
            }
            p->Resources.push_back(r);
        }
        for (int i = 0; i < linked.getNumBufferBlocks(); i++) {
            const glslang::TObjectReflection& b = linked.getBufferBlock(i);
            const int binding = b.getBinding();
            if (binding < 0) continue;
            Program::Res r;
            r.Binding = (uint32_t)binding;
            r.K = Program::Kind::Storage;
            r.Slot = r.Binding - kStorageBase;
            r.Name = b.name;
            if (addBinding(r.Binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1)) p->Resources.push_back(r);
        }
        for (int i = 0; i < linked.getNumUniformVariables(); i++) {
            const glslang::TObjectReflection& u = linked.getUniform(i);
            const glslang::TType* t = u.getType();
            if (t && t->getBasicType() == glslang::EbtSampler) {
                const glslang::TSampler& smp = t->getSampler();
                Program::Res r;
                r.Binding = (uint32_t)std::max(0, u.getBinding());
                r.Name = Strip(u.name);
                const uint32_t count = t->isArray() ? (uint32_t)t->getOuterArraySize() : 1;
                if (smp.isImage()) {
                    r.K = Program::Kind::Image;
                    r.Slot = r.Binding - kImageBase;
                    if (!addBinding(r.Binding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count)) continue;
                }
                else {
                    r.K = Program::Kind::Texture;
                    r.Slot = r.Binding - kTextureBase;
                    r.View = ViewTypeOf(smp);
                    r.Sampled = SampledOf(smp.type);
                    r.Shadow = smp.isShadow();
                    if (!addBinding(r.Binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count)) continue;
                }
                p->Resources.push_back(r);
                Program::Uniform un;
                un.Res = (int)p->Resources.size() - 1;
                p->Uniforms[r.Name] = un;
                continue;
            }
            if (u.index != blockIndex || blockIndex < 0 || u.offset < 0) continue;
            Program::Uniform un;
            un.Offset = (uint32_t)u.offset;
            un.GLType = u.glDefineType;
            un.ArraySize = (uint32_t)std::max(1, u.size);
            un.Stride = (uint32_t)u.arrayStride;
            // The default block is std140: array elements are 16 bytes apart at least (glslang's reflection says 4 for float[]:
            // the offsets after such an array show the real size)
            if (un.ArraySize > 1 || (u.getType() && u.getType()->isArray())) un.Stride = std::max(16u, (un.Stride + 15u) & ~15u);
            p->Uniforms[Strip(u.name)] = un;
        }
        if (const char* dump = std::getenv("MDB_VK_DUMP"); dump && *dump && p->Name.find(dump) != std::string::npos) {   // debugging aid
            ENGINE_INFO("vk program {}: block {} bytes", p->Name, p->Block.size());
            for (const auto& [n, u] : p->Uniforms) {
                if (u.Res >= 0) {
                    const Program::Res& r = p->Resources[(size_t)u.Res];
                    ENGINE_INFO("  sampler {}: binding {}, slot {}, view {}, sampled {}, shadow {}", n, r.Binding, r.Slot, (int)r.View, (int)r.Sampled, r.Shadow);
                }
                else ENGINE_INFO("  {}: offset {}, type 0x{:x}, size {}, stride {}", n, u.Offset, u.GLType, u.ArraySize, u.Stride);
            }
            for (const Program::Res& r : p->Resources)
                if (r.K != Program::Kind::Texture) ENGINE_INFO("  resource {}: kind {}, binding {}, slot {}", r.Name, (int)r.K, r.Binding, r.Slot);
        }
        for (int i = 0; i < linked.getNumPipeInputs() && !compute; i++) {
            const glslang::TObjectReflection& in = linked.getPipeInput(i);
            const glslang::TType* t = in.getType();
            if (!t || in.name.rfind("gl_", 0) == 0) continue;
            const unsigned loc = t->getQualifier().hasLocation() ? t->getQualifier().layoutLocation : in.layoutLocation();
            if (loc >= kMaxAttribs) continue;
            p->Inputs.push_back({ loc, SampledOf(t->getBasicType()) });
        }

        VkDescriptorSetLayoutCreateInfo lci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        lci.bindingCount = (uint32_t)bindings.size();
        lci.pBindings = bindings.data();
        Check(vkCreateDescriptorSetLayout(s.Device, &lci, nullptr, &p->SetLayout), "descriptor set layout");
        VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &p->SetLayout;
        Check(vkCreatePipelineLayout(s.Device, &pli, nullptr, &p->Layout), "pipeline layout");

        if (compute) {
            VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, p->Modules[0], "main", nullptr };
            ci.layout = p->Layout;
            Check(vkCreateComputePipelines(s.Device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->ComputePipeline), "compute pipeline");
        }
        for (auto& r : p->Resources) for (auto& b : bindings) if (b.binding == r.Binding) r.Count = b.descriptorCount;
        return Add(s.Programs, std::move(p));
    }

    static void DestroyProgram(Program& p) {
        auto& s = S();
        for (auto m : p.Modules) if (m) vkDestroyShaderModule(s.Device, m, nullptr);
        for (auto& [k, pl] : p.Pipelines) vkDestroyPipeline(s.Device, pl, nullptr);
        if (p.ComputePipeline) vkDestroyPipeline(s.Device, p.ComputePipeline, nullptr);
        if (p.Layout) vkDestroyPipelineLayout(s.Device, p.Layout, nullptr);
        if (p.SetLayout) vkDestroyDescriptorSetLayout(s.Device, p.SetLayout, nullptr);
    }

    void DeleteProgram(uint32_t program) {
        auto& s = S();
        if (!Get(s.Programs, program)) return;
        Program* raw = s.Programs[program - 1].release();
        if (s.Program == program) s.Program = 0;
        Defer([raw]() { DestroyProgram(*raw); delete raw; });
    }

    void ShutdownPrograms() {
        auto& s = S();
        for (auto& p : s.Programs) if (p) DestroyProgram(*p);
        s.Programs.clear();
    }

    void UseProgram(uint32_t program) { S().Program = program; }
    uint32_t CurrentProgram() { return S().Program; }

    // ---- uniforms ----
    static Program::Uniform* FindUniform(Program& p, const std::string& name, uint32_t& index) {
        index = 0;
        auto it = p.Uniforms.find(name);
        if (it != p.Uniforms.end()) return &it->second;
        const size_t br = name.rfind('[');
        if (br != std::string::npos && name.back() == ']') {
            it = p.Uniforms.find(name.substr(0, br));
            if (it != p.Uniforms.end()) { index = (uint32_t)std::atoi(name.c_str() + br + 1); return &it->second; }
        }
        return nullptr;
    }

    bool HasUniform(uint32_t program, const std::string& name) {
        Program* p = Get(S().Programs, program);
        uint32_t i;
        return p && FindUniform(*p, name, i);
    }

    bool SetUniform(uint32_t program, const std::string& name, UniformType type, const void* data, uint32_t count) {
        Program* p = Get(S().Programs, program);
        if (!p) return false;
        uint32_t index = 0;
        Program::Uniform* u = FindUniform(*p, name, index);
        if (!u) return false;
        if (u->Res >= 0) {   // a sampler: SetInt chooses its texture unit
            if (type == UniformType::Int) p->Resources[(size_t)u->Res].Slot = (uint32_t)*(const int*)data;
            return true;
        }
        static const uint32_t sizes[] = { 4, 4, 8, 12, 16, 16, 64 };
        const uint32_t elem = sizes[(int)type];
        const bool mat3 = u->GLType == 0x8B5B;   // GL_FLOAT_MAT3: three std140 columns of a vec4 each
        const uint32_t stride = u->Stride ? u->Stride : (mat3 ? 48 : elem);
        for (uint32_t i = 0; i < count && index + i < u->ArraySize; i++) {
            const size_t at = u->Offset + size_t(index + i) * stride;
            const uint8_t* from = (const uint8_t*)data + size_t(i) * elem;
            if (mat3 && type == UniformType::Mat4) {
                if (at + 48 > p->Block.size()) break;
                for (int c = 0; c < 3; c++) std::memcpy(p->Block.data() + at + c * 16, from + c * 16, 12);
            }
            else {
                const uint32_t n = std::min(elem, mat3 ? 48u : (u->GLType == 0x1406 || u->GLType == 0x1404 || u->GLType == 0x8B56 || u->GLType == 0x1405 ? 4u : elem));
                if (at + n > p->Block.size()) break;
                std::memcpy(p->Block.data() + at, from, n);
            }
        }
        p->BlockDirty = true;
        return true;
    }

    // ---- passes ----
    void BeginPassIfNeeded() {
        auto& s = S();
        if (s.Rendering) return;
        VkRenderingAttachmentInfo colors[8]{};
        VkRenderingAttachmentInfo depthAtt{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = 1, count = 0;
        bool hasDepth = false;
        s.PassColor.fill(VK_FORMAT_UNDEFINED);
        s.PassColorInt.fill(false);
        s.PassDepth = VK_FORMAT_UNDEFINED;
        s.PassToWindow = s.FB == 0;
        auto view = [&](const Framebuffer::Att& a, Image& img) {
            const uint32_t all = img.D.Type == TextureType::Tex3D ? img.D.Layers : img.D.Layers;
            const bool layered = a.Layer < 0 && all > 1;
            if (layered) layers = std::max(layers, all);
            w = std::min(w, std::max(1u, img.D.Width >> a.Level));
            h = std::min(h, std::max(1u, img.D.Height >> a.Level));
            return ViewOf(img, layered ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, a.Level, 1, a.Layer < 0 ? 0 : (uint32_t)a.Layer, layered ? all : 1);
        };
        if (s.FB == 0) {
            if (!s.Tgt->HaveImage) return;
            Image* img = Get(s.Images, s.Tgt->SwapHandles[s.Tgt->SwapIndex]);
            colors[0] = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            colors[0].imageView = ViewOf(*img, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1);
            colors[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            colors[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            s.PassColor[0] = img->F;
            count = 1;
            w = s.Tgt->SwapExtent.width;
            h = s.Tgt->SwapExtent.height;
        }
        else {
            Framebuffer* fb = Get(s.FBs, s.FB);
            if (!fb) return;
            for (uint32_t i = 0; i < 8; i++) {
                colors[i] = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
                Image* img = Get(s.Images, fb->Color[i].Tex);
                if (!img) continue;
                colors[i].imageView = view(fb->Color[i], *img);
                colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                s.PassColor[i] = img->F;
                s.PassColorInt[i] = IsInteger(img->D.Fmt);
                count = i + 1;
            }
            if (Image* img = Get(s.Images, fb->Depth.Tex)) {
                depthAtt.imageView = view(fb->Depth, *img);
                depthAtt.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                depthAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                depthAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                s.PassDepth = img->F;
                hasDepth = true;
            }
            if (w == UINT32_MAX) return;   // nothing attached
        }
        Barrier();
        VkRenderingInfo ri{ VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { w, h } };
        ri.layerCount = layers;
        ri.colorAttachmentCount = count;
        ri.pColorAttachments = colors;
        ri.pDepthAttachment = hasDepth ? &depthAtt : nullptr;
        vkCmdBeginRendering(Cmd(), &ri);
        s.Rendering = true;
        s.PassW = w;
        s.PassH = h;
        s.PassColorCount = count;
        s.StateDirty = true;
        s.BoundPipeline = VK_NULL_HANDLE;
        s.FrameStats.Passes++;
    }

    // ---- pipelines ----
    static uint32_t TopologyClass(Primitive p) { return p == Primitive::Points ? 2 : (p == Primitive::Lines || p == Primitive::LineStrip) ? 1 : 0; }
    static VkPrimitiveTopology Topology(Primitive p) {
        switch (p) {
        case Primitive::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case Primitive::Lines: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case Primitive::LineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case Primitive::Points: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        }
    }

    static VkPipeline PipelineFor(Program& p, Primitive prim) {
        auto& s = S();
        uint64_t key = 1469598103934665603ull;
        auto mix = [&](uint64_t v) { key = (key ^ v) * 1099511628211ull; };
        for (uint32_t i = 0; i < s.PassColorCount; i++) mix((uint64_t)s.PassColor[i]);
        mix(s.PassColorCount);
        mix((uint64_t)s.PassDepth);
        mix(TopologyClass(prim));
        auto it = p.Pipelines.find(key);
        if (it != p.Pipelines.end()) return it->second;

        VkPipelineShaderStageCreateInfo stages[2] = {
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, p.Modules[0], "main", nullptr },
            { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, p.Modules[1], "main", nullptr },
        };
        VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = Topology(prim);
        VkPipelineViewportDepthClipControlCreateInfoEXT clip{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT };
        clip.negativeOneToOne = VK_TRUE;   // GL's depth range: projections stay as they are
        VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        vp.pNext = &clip;
        VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
        VkPipelineColorBlendAttachmentState att[8]{};
        for (auto& a : att) a.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        cb.attachmentCount = s.PassColorCount;
        cb.pAttachments = att;
        static const VkDynamicState dyn[] = {
            VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT, VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_DEPTH_BIAS,
            VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
            VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT, VK_DYNAMIC_STATE_POLYGON_MODE_EXT,
            VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        };
        VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dy.dynamicStateCount = (uint32_t)std::size(dyn);
        dy.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rci{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        rci.colorAttachmentCount = s.PassColorCount;
        rci.pColorAttachmentFormats = s.PassColor.data();
        rci.depthAttachmentFormat = s.PassDepth;
        if (s.PassDepth == VK_FORMAT_D24_UNORM_S8_UINT || s.PassDepth == VK_FORMAT_D32_SFLOAT_S8_UINT) rci.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo ci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        ci.pNext = &rci;
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &ds;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &dy;
        ci.layout = p.Layout;
        VkPipeline pl = VK_NULL_HANDLE;
        Check(vkCreateGraphicsPipelines(s.Device, VK_NULL_HANDLE, 1, &ci, nullptr, &pl), "graphics pipeline");
        p.Pipelines[key] = pl;
        s.FrameStats.Pipelines++;
        return pl;
    }

    // ---- state ----
    void SetDepthTest(bool on) { auto& s = S(); s.DepthTest = on; s.StateDirty = true; }
    void SetDepthWrite(bool on) { auto& s = S(); s.DepthWrite = on; s.StateDirty = true; }
    bool DepthWrite() { return S().DepthWrite; }
    void SetDepthFunc(Compare c) { auto& s = S(); s.DepthFunc = c; s.StateDirty = true; }
    void SetCull(Cull c) { auto& s = S(); s.CullFace = c; s.StateDirty = true; }
    Cull CullMode() { return S().CullFace; }
    void SetBlend(int i, const BlendState& b) {
        auto& s = S();
        if (i < 0) s.Blend.fill(b); else if (i < 8) s.Blend[(size_t)i] = b;
        s.StateDirty = true;
    }
    void SetColorMask(int i, bool r, bool g, bool b, bool a) {
        auto& s = S();
        const uint8_t m = uint8_t((r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0));
        if (i < 0) s.Mask.fill(m); else if (i < 8) s.Mask[(size_t)i] = m;
        s.StateDirty = true;
    }
    void SetPolygonOffset(bool on, float factor, float units) { auto& s = S(); s.PolyOffset = on; s.OffsetFactor = factor; s.OffsetUnits = units; s.StateDirty = true; }
    void SetWireframe(bool on) { auto& s = S(); s.Wireframe = on; s.StateDirty = true; }
    void SetLineWidth(float w) { auto& s = S(); s.LineWidth = w; s.StateDirty = true; }
    void Viewport(int x, int y, int w, int h) { auto& s = S(); s.ViewX = x; s.ViewY = y; s.ViewW = w; s.ViewH = h; s.StateDirty = true; }
    void GetViewport(int out[4]) { auto& s = S(); out[0] = s.ViewX; out[1] = s.ViewY; out[2] = s.ViewW; out[3] = s.ViewH; }
    void Scissor(bool on, int x, int y, int w, int h) { auto& s = S(); s.ScissorOn = on; s.ScX = x; s.ScY = y; s.ScW = w; s.ScH = h; s.StateDirty = true; }

    void BindTexture(uint32_t unit, uint32_t tex) { if (unit < kMaxUnits) S().Units[unit] = tex; }
    void BindImage(uint32_t unit, uint32_t tex, uint32_t level, Format) { if (unit < 8) S().ImageBinds[unit] = { tex, level }; }
    void BindSampler(uint32_t unit, const SamplerDesc* sd) {
        auto& s = S();
        if (unit >= kMaxUnits) return;
        s.UnitSamplerOn[unit] = sd != nullptr;
        if (sd) s.UnitSampler[unit] = *sd;
    }
    void BindStorageBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes) { if (binding < kMaxBuffers) S().Storage[binding] = { buf, offset, bytes }; }
    void BindUniformBuffer(uint32_t binding, uint32_t buf, size_t offset, size_t bytes) { if (binding < kMaxBuffers) S().UniformBufs[binding] = { buf, offset, bytes }; }

    static VkBlendFactor VkFactor(BlendFactor f) {
        static const VkBlendFactor k[] = { VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                           VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
                                           VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA };
        return k[(int)f];
    }
    static VkBlendOp VkOp(BlendOp o) {
        static const VkBlendOp k[] = { VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX };
        return k[(int)o];
    }

    static void ApplyState(VkCommandBuffer cb) {
        auto& s = S();
        if (!s.StateDirty) return;
        s.StateDirty = false;
        VkViewport v{};
        if (s.PassToWindow) { v = { (float)s.ViewX, (float)(s.PassH - s.ViewY), (float)s.ViewW, -(float)s.ViewH, 0.0f, 1.0f }; }
        else v = { (float)s.ViewX, (float)s.ViewY, (float)s.ViewW, (float)s.ViewH, 0.0f, 1.0f };
        vkCmdSetViewportWithCount(cb, 1, &v);
        VkRect2D sc{ { 0, 0 }, { s.PassW, s.PassH } };
        if (s.ScissorOn) {
            int y = s.PassToWindow ? (int)s.PassH - s.ScY - s.ScH : s.ScY;
            int x = s.ScX, w = s.ScW, h = s.ScH;
            if (x < 0) { w += x; x = 0; }
            if (y < 0) { h += y; y = 0; }
            sc = { { x, y }, { (uint32_t)std::max(0, w), (uint32_t)std::max(0, h) } };
        }
        vkCmdSetScissorWithCount(cb, 1, &sc);
        vkCmdSetLineWidth(cb, 1.0f);
        vkCmdSetDepthBias(cb, s.OffsetUnits, 0.0f, s.OffsetFactor);
        vkCmdSetDepthBiasEnable(cb, s.PolyOffset);
        vkCmdSetCullMode(cb, s.CullFace == Cull::None ? VK_CULL_MODE_NONE : s.CullFace == Cull::Back ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_BIT);
        // GL's counter-clockwise front, seen through this backend's unflipped viewport (the window's is flipped)
        vkCmdSetFrontFace(cb, s.PassToWindow ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
        vkCmdSetDepthTestEnable(cb, s.DepthTest && s.PassDepth != VK_FORMAT_UNDEFINED);
        vkCmdSetDepthWriteEnable(cb, s.DepthWrite && s.DepthTest && s.PassDepth != VK_FORMAT_UNDEFINED);
        static const VkCompareOp ops[] = { VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
                                           VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS };
        vkCmdSetDepthCompareOp(cb, ops[(int)s.DepthFunc]);
        vkCmdSetDepthBoundsTestEnable(cb, VK_FALSE);
        vkCmdSetStencilTestEnable(cb, VK_FALSE);
        vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
        vkCmdSetRasterizerDiscardEnable(cb, VK_FALSE);
        vkCmdSetPolygonModeEXT(cb, s.Wireframe ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL);
        if (s.PassColorCount) {
            VkBool32 enables[8];
            VkColorBlendEquationEXT eq[8];
            VkColorComponentFlags masks[8];
            uint32_t drawMask = 1;
            if (s.FB) if (Framebuffer* fb = Get(s.FBs, s.FB)) drawMask = fb->DrawMask;
            for (uint32_t i = 0; i < s.PassColorCount; i++) {
                const BlendState& b = s.Blend[i];
                enables[i] = b.On && !s.PassColorInt[i];
                eq[i] = { VkFactor(b.Src), VkFactor(b.Dst), VkOp(b.Op), VkFactor(b.SrcA), VkFactor(b.DstA), VkOp(b.OpA) };
                masks[i] = (drawMask & (1u << i)) ? (VkColorComponentFlags)s.Mask[i] : 0;
            }
            vkCmdSetColorBlendEnableEXT(cb, 0, s.PassColorCount, enables);
            vkCmdSetColorBlendEquationEXT(cb, 0, s.PassColorCount, eq);
            vkCmdSetColorWriteMaskEXT(cb, 0, s.PassColorCount, masks);
        }
    }

    // ---- descriptor sets ----
    static uint32_t CountOf(Program&, const Program::Res& r) { return r.Count; }

    static VkSampler ImageSampler(Image& img, uint32_t unit, bool shadow) {
        auto& s = S();
        SamplerDesc sd = (unit < kMaxUnits && s.UnitSamplerOn[unit]) ? s.UnitSampler[unit] : img.S;
        if (IsInteger(img.D.Fmt)) { sd.Min = sd.Mag = sd.Mip = Filter::Nearest; sd.Anisotropy = 1.0f; }
        if (!IsDepth(img.D.Fmt) || !shadow) sd.CompareOn = false;
        else if (shadow) sd.CompareOn = true;
        if (img.D.Levels <= 1) sd.Mipmaps = false;
        return SamplerFor(sd);
    }

    // Writes (or reuses) the program's set for what is bound now; returns false if it can't draw
    static bool BindResources(Program& p, VkCommandBuffer cb, VkPipelineBindPoint point) {
        auto& s = S();
        // the default uniform block: a copy for this draw if it changed
        uint32_t dynOffset = 0;
        bool hasBlock = false;
        const uint64_t frameId = s.FrameNo * 2 + (s.Cur == &s.Init ? 1 : 0);
        for (auto& r : p.Resources) if (r.K == Program::Kind::Block) hasBlock = true;
        if (hasBlock) {
            if (p.BlockDirty || p.BlockFrame != frameId) {
                size_t off = 0;
                VkBuffer buf = VK_NULL_HANDLE;
                uint8_t* dst = s.Cur->Uniforms.Alloc(p.Block.size(), (size_t)s.Props.limits.minUniformBufferOffsetAlignment, buf, off);
                std::memcpy(dst, p.Block.data(), p.Block.size());
                p.BlockBuffer = buf;
                p.BlockOffset = (uint32_t)off;
                p.BlockFrame = frameId;
                p.BlockDirty = false;
            }
            dynOffset = p.BlockOffset;
        }
        // what the set would hold now
        std::vector<uint64_t> key;
        key.reserve(p.Resources.size() * 3 + 2);
        key.push_back((uint64_t)(uintptr_t)p.BlockBuffer);
        for (auto& r : p.Resources) {
            const uint32_t n = CountOf(p, r);
            switch (r.K) {
            case Program::Kind::Texture:
                for (uint32_t e = 0; e < n; e++) {
                    const uint32_t unit = r.Slot + e;
                    const uint32_t tex = unit < kMaxUnits ? s.Units[unit] : 0;
                    Image* img = Get(s.Images, tex);
                    key.push_back(((uint64_t)tex << 32) | (img ? img->Generation : 0));
                    key.push_back(unit < kMaxUnits && s.UnitSamplerOn[unit] ? (uint64_t)(uintptr_t)SamplerFor(s.UnitSampler[unit]) : 0);
                }
                break;
            case Program::Kind::Storage: case Program::Kind::Uniform: {
                const State::BufBind& b = r.K == Program::Kind::Storage ? s.Storage[r.Slot % kMaxBuffers] : s.UniformBufs[r.Slot % kMaxBuffers];
                Buffer* buf = Get(s.Buffers, b.Buf);
                key.push_back(((uint64_t)b.Buf << 32) | (buf ? buf->Generation : 0));
                key.push_back(b.Offset ^ (b.Bytes << 40));
                break;
            }
            case Program::Kind::Image:
                for (uint32_t e = 0; e < n; e++) {
                    const uint32_t unit = r.Slot + e;
                    const State::ImgBind b = unit < 8 ? s.ImageBinds[unit] : State::ImgBind{};
                    Image* img = Get(s.Images, b.Tex);
                    key.push_back(((uint64_t)b.Tex << 32) | (img ? img->Generation : 0));
                    key.push_back(b.Level);
                }
                break;
            default: break;
            }
        }
        VkDescriptorSet set = p.LastSet;
        if (p.LastSetFrame != frameId || key != p.LastKey || !set) {
            set = AllocSet(p.SetLayout);
            if (!set) return false;
            std::vector<VkWriteDescriptorSet> writes;
            std::vector<VkDescriptorImageInfo> images;
            std::vector<VkDescriptorBufferInfo> buffers;
            images.reserve(256);
            buffers.reserve(64);
            for (auto& r : p.Resources) {
                const uint32_t n = CountOf(p, r);
                VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
                w.dstSet = set;
                w.dstBinding = r.Binding;
                w.descriptorCount = n;
                switch (r.K) {
                case Program::Kind::Texture: {
                    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    const size_t first = images.size();
                    for (uint32_t e = 0; e < n; e++) {
                        const uint32_t unit = r.Slot + e;
                        Image* img = Get(s.Images, unit < kMaxUnits ? s.Units[unit] : 0);
                        // a texture that doesn't fit what the shader reads (none, the window's, integer vs float, colour vs shadow)
                        if (!img || img->Swapchain || IsInteger(img->D.Fmt) != (r.Sampled != 0) || (r.Shadow && !IsDepth(img->D.Fmt)))
                            img = Get(s.Images, DummyTexture(r.View, r.Sampled, r.Shadow));
                        if (!img) return false;
                        images.push_back({ ImageSampler(*img, unit, r.Shadow), SampledView(*img, r.View), VK_IMAGE_LAYOUT_GENERAL });
                    }
                    w.pImageInfo = images.data() + first;
                    break;
                }
                case Program::Kind::Storage: case Program::Kind::Uniform: {
                    const bool storage = r.K == Program::Kind::Storage;
                    w.descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                    const State::BufBind& b = storage ? s.Storage[r.Slot % kMaxBuffers] : s.UniformBufs[r.Slot % kMaxBuffers];
                    Buffer* buf = Get(s.Buffers, b.Buf);
                    if (!buf || !buf->B) buf = Get(s.Buffers, s.DummyBuffer);
                    size_t range = b.Bytes ? b.Bytes : (buf->Size > b.Offset ? buf->Size - b.Offset : 16);
                    if (buf == Get(s.Buffers, s.DummyBuffer)) range = buf->Size;
                    if (!storage) range = std::min<size_t>(range, s.Props.limits.maxUniformBufferRange);
                    buffers.push_back({ buf->B, buf == Get(s.Buffers, s.DummyBuffer) ? 0 : b.Offset, std::max<size_t>(range, 4) });
                    w.descriptorCount = 1;
                    w.pBufferInfo = &buffers.back();
                    break;
                }
                case Program::Kind::Block:
                    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
                    buffers.push_back({ p.BlockBuffer, 0, p.Block.size() });
                    w.descriptorCount = 1;
                    w.pBufferInfo = &buffers.back();
                    break;
                case Program::Kind::Image: {
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                    const size_t first = images.size();
                    for (uint32_t e = 0; e < n; e++) {
                        const uint32_t unit = r.Slot + e;
                        const State::ImgBind b = unit < 8 ? s.ImageBinds[unit] : State::ImgBind{};
                        Image* img = Get(s.Images, b.Tex);
                        if (img && !img->Swapchain && b.Level < img->D.Levels && img->D.Type == TextureType::Tex2D)
                            images.push_back({ VK_NULL_HANDLE, ViewOf(*img, VK_IMAGE_VIEW_TYPE_2D, b.Level, 1, 0, 1), VK_IMAGE_LAYOUT_GENERAL });
                        else {
                            img = Get(s.Images, DummyTexture(VK_IMAGE_VIEW_TYPE_2D, 0, false));
                            images.push_back({ VK_NULL_HANDLE, SampledView(*img, VK_IMAGE_VIEW_TYPE_2D), VK_IMAGE_LAYOUT_GENERAL });
                        }
                    }
                    w.pImageInfo = images.data() + first;
                    break;
                }
                }
                writes.push_back(w);
            }
            vkUpdateDescriptorSets(s.Device, (uint32_t)writes.size(), writes.data(), 0, nullptr);
            p.LastSet = set;
            p.LastSetFrame = frameId;
            p.LastKey = std::move(key);
        }
        vkCmdBindDescriptorSets(cb, point, p.Layout, 0, 1, &set, hasBlock ? 1u : 0u, &dynOffset);
        return true;
    }

    // ---- vertex input ----
    static VkFormat AttribFormat(AttribType t) {
        switch (t) {
        case AttribType::Float: return VK_FORMAT_R32_SFLOAT;
        case AttribType::Float2: return VK_FORMAT_R32G32_SFLOAT;
        case AttribType::Float3: return VK_FORMAT_R32G32B32_SFLOAT;
        case AttribType::Int4: return VK_FORMAT_R32G32B32A32_SINT;
        case AttribType::UByte4Norm: return VK_FORMAT_R8G8B8A8_UNORM;
        default: return VK_FORMAT_R32G32B32A32_SFLOAT;
        }
    }

    static void BindVertexInput(Program& p, VkCommandBuffer cb) {
        auto& s = S();
        VertexArray* vao = Get(s.VAOs, s.VAO);
        VkVertexInputBindingDescription2EXT binds[32];
        VkVertexInputAttributeDescription2EXT attrs[kMaxAttribs];
        uint32_t nb = 0, na = 0;
        uint32_t boundMask = 0;
        for (const auto& in : p.Inputs) {
            VkVertexInputAttributeDescription2EXT a{ VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT };
            a.location = in.Location;
            const VertexArray::Attr* at = vao ? &vao->Attrs[in.Location] : nullptr;
            Buffer* vb = (at && at->On) ? Get(s.Buffers, vao->Binds[at->Binding].Buf) : nullptr;
            if (vb && vb->B) {
                a.binding = at->Binding;
                a.format = AttribFormat(at->Type);
                a.offset = at->Offset;
                if (!(boundMask & (1u << at->Binding))) {
                    boundMask |= 1u << at->Binding;
                    VkVertexInputBindingDescription2EXT b{ VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT };
                    b.binding = at->Binding;
                    b.stride = vao->Binds[at->Binding].Stride;
                    b.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                    b.divisor = 1;
                    binds[nb++] = b;
                    const VkDeviceSize off = vao->Binds[at->Binding].Offset;
                    vkCmdBindVertexBuffers(cb, at->Binding, 1, &vb->B, &off);
                }
            }
            else {   // GL's generic value: a 16-byte constant read with stride 0
                const uint32_t binding = kMaxAttribs + in.Location;
                VkBuffer buf = VK_NULL_HANDLE;
                size_t off = 0;
                uint8_t* dst = s.Cur->Uniforms.Alloc(16, 16, buf, off);
                std::memcpy(dst, &s.Generic[in.Location], 16);
                if (in.Base == 0 && s.GenericInt[in.Location]) { glm::ivec4 iv; std::memcpy(&iv, dst, 16); glm::vec4 f(iv); std::memcpy(dst, &f, 16); }
                a.binding = binding;
                a.format = in.Base == 1 ? VK_FORMAT_R32G32B32A32_SINT : in.Base == 2 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
                a.offset = 0;
                VkVertexInputBindingDescription2EXT b{ VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT };
                b.binding = binding;
                b.stride = 0;
                b.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                b.divisor = 1;
                binds[nb++] = b;
                const VkDeviceSize o = off;
                vkCmdBindVertexBuffers(cb, binding, 1, &buf, &o);
            }
            attrs[na++] = a;
        }
        vkCmdSetVertexInputEXT(cb, nb, binds, na, attrs);
    }

    // Everything a draw needs; false = nothing to draw into (or no program)
    static Program* PrepareDraw(Primitive prim, VkCommandBuffer& cb) {
        auto& s = S();
        Program* p = Get(s.Programs, s.Program);
        if (!p || p->Compute) return nullptr;
        // Binding the resources can end the pass: the first use of a dummy texture makes it, and making an image
        // records its layout change outside any pass. The draw would then be recorded outside a pass (and lost: the
        // first face of the first sky bake came out black), so the pass is begun again and everything bound again.
        for (int attempt = 0; attempt < 2; attempt++) {
            BeginPassIfNeeded();
            if (!s.Rendering) return nullptr;
            cb = Cmd();
            const VkPipeline pl = PipelineFor(*p, prim);
            if (pl != s.BoundPipeline) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl); s.BoundPipeline = pl; }
            ApplyState(cb);
            vkCmdSetPrimitiveTopology(cb, Topology(prim));
            if (!BindResources(*p, cb, VK_PIPELINE_BIND_POINT_GRAPHICS)) return nullptr;
            if (s.Rendering) break;
        }
        if (!s.Rendering) return nullptr;
        BindVertexInput(*p, cb);
        s.FrameStats.Draws++;
        return p;
    }

    void DrawArrays(Primitive p, uint32_t first, uint32_t count, uint32_t instances) {
        VkCommandBuffer cb;
        if (!count || !instances || !PrepareDraw(p, cb)) return;
        vkCmdDraw(cb, count, instances, first, 0);
    }

    static bool BindIndices(VkCommandBuffer cb) {
        auto& s = S();
        VertexArray* vao = Get(s.VAOs, s.VAO);
        Buffer* ib = vao ? Get(s.Buffers, vao->Index) : nullptr;
        if (!ib || !ib->B) return false;
        vkCmdBindIndexBuffer(cb, ib->B, 0, VK_INDEX_TYPE_UINT32);
        return true;
    }

    void DrawElements(Primitive p, uint32_t count, uint32_t firstIndex, uint32_t instances, int baseVertex, uint32_t baseInstance) {
        VkCommandBuffer cb;
        if (!count || !instances || !PrepareDraw(p, cb) || !BindIndices(cb)) return;
        vkCmdDrawIndexed(cb, count, instances, firstIndex, baseVertex, baseInstance);
    }

    void DrawElementsIndirect(Primitive p, uint32_t buffer, size_t offset, uint32_t drawCount, uint32_t stride) {
        VkCommandBuffer cb;
        Buffer* b = Get(S().Buffers, buffer);
        if (!b || !b->B || !PrepareDraw(p, cb) || !BindIndices(cb)) return;
        vkCmdDrawIndexedIndirect(cb, b->B, offset, drawCount, stride);
    }

    void DrawArraysIndirect(Primitive p, uint32_t buffer, size_t offset) {
        VkCommandBuffer cb;
        Buffer* b = Get(S().Buffers, buffer);
        if (!b || !b->B || !PrepareDraw(p, cb)) return;
        vkCmdDrawIndirect(cb, b->B, offset, 1, 16);
    }

    void Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        auto& s = S();
        Program* p = Get(s.Programs, s.Program);
        if (!p || !p->Compute || !x || !y || !z) return;
        EndPass();
        Barrier();
        VkCommandBuffer cb = Cmd();
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->ComputePipeline);
        s.BoundPipeline = VK_NULL_HANDLE;
        if (!BindResources(*p, cb, VK_PIPELINE_BIND_POINT_COMPUTE)) return;
        vkCmdDispatch(cb, x, y, z);
        s.NeedBarrier = true;
    }

    void ComputeBarrier() { S().NeedBarrier = true; }

    // ---- clears (inside the pass) ----
    static void ClearAttachment(VkClearAttachment c) {
        auto& s = S();
        BeginPassIfNeeded();
        if (!s.Rendering) return;
        if (c.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && (c.colorAttachment >= s.PassColorCount || s.PassColor[c.colorAttachment] == VK_FORMAT_UNDEFINED)) return;
        if (c.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT && s.PassDepth == VK_FORMAT_UNDEFINED) return;
        uint32_t layers = 1;
        if (s.FB) if (Framebuffer* fb = Get(s.FBs, s.FB)) {
            const Framebuffer::Att& a = c.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT ? fb->Depth : fb->Color[c.colorAttachment];
            if (Image* img = Get(s.Images, a.Tex)) if (a.Layer < 0) layers = img->D.Layers;
        }
        VkClearRect r{ { { 0, 0 }, { s.PassW, s.PassH } }, 0, layers };
        if (s.ScissorOn) {          // (GL clears keep to the scissor: the shadow atlas clears one square)
            int x0 = std::max(s.ScX, 0), y0 = std::max(s.ScY, 0);
            int x1 = std::min(s.ScX + s.ScW, (int)s.PassW), y1 = std::min(s.ScY + s.ScH, (int)s.PassH);
            if (x1 <= x0 || y1 <= y0) return;
            if (s.FB == 0) { const int t = (int)s.PassH - y1; y1 = (int)s.PassH - y0; y0 = t; }   // the window is drawn flipped
            r.rect = { { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } };
        }
        vkCmdClearAttachments(Cmd(), 1, &c, 1, &r);
    }
    void ClearColor(uint32_t attachment, const glm::vec4& col) {
        VkClearAttachment c{ VK_IMAGE_ASPECT_COLOR_BIT, attachment, {} };
        std::memcpy(c.clearValue.color.float32, &col.x, 16);
        ClearAttachment(c);
    }
    void ClearColorInt(uint32_t attachment, const glm::ivec4& col) {
        VkClearAttachment c{ VK_IMAGE_ASPECT_COLOR_BIT, attachment, {} };
        std::memcpy(c.clearValue.color.int32, &col.x, 16);
        ClearAttachment(c);
    }
    void ClearDepth(float depth) {
        VkClearAttachment c{ VK_IMAGE_ASPECT_DEPTH_BIT, 0, {} };
        c.clearValue.depthStencil = { depth, 0 };
        ClearAttachment(c);
    }

} // namespace Engine::Gfx::Vk
#endif
