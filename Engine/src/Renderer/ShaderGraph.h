#pragma once
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Shader;
    class Texture2D;

    // ---------------------------------------------------------------- the file
    // A shader graph, Assets/Shaders/<name>.shadergraph (JSON), edited in the Shader Graph Editor and used by material
    // files ("shader": "Shaders/x.shadergraph"). Nodes are wired into the Output node, whose inputs are a surface:
    // base colour, alpha, metallic, roughness, specular, normal (tangent space) and emission. The graph describes the
    // surface only: lights, shadows, image-based light, fog and the rest of lit.frag stay the engine's, so a graph
    // material is lit and shadowed like any other.
    //
    //   { "version": 1, "settings": { "unlit": false },
    //     "params": [ { "name": "Tint", "type": "color", "default": [1, 1, 1] },
    //                 { "name": "Albedo", "type": "texture", "default": "Textures/x.png", "linear": false } ],
    //     "nodes":  [ { "id": 1, "type": "Output", "pos": [400, 0], "values": { "Roughness": [0.5] } }, ... ],
    //     "links":  [ { "from": [2, "RGB"], "to": [1, "BaseColor"] } ] }
    //
    // Params are exposed to materials: a material using the graph sets them ("params": { "Tint": [1, 0, 0] }).
    // Types: float, vec2, vec3, vec4, color (sRGB in the file and pickers, linear in the shader), texture.
    // A node's "values" hold the literals of its unconnected inputs (1-4 numbers) and its settings ("param", "texture").
    struct SGParam {
        std::string Name;
        std::string Type = "float";               // float vec2 vec3 vec4 color texture
        glm::vec4 Default{ 0.0f };                // numbers (color: sRGB rgb, a)
        std::string Texture;                      // texture: the default image (Assets-relative)
        bool Linear = false;                      // texture: data, not colour (normal, roughness, masks)
    };
    struct SGNode {
        int Id = 0;
        std::string Type;
        glm::vec2 Pos{ 0.0f };
        nlohmann::json Values = nlohmann::json::object();
    };
    struct SGLink {
        int FromNode = 0; std::string FromPin;
        int ToNode = 0;   std::string ToPin;
    };
    // A sub-graph's input or output (a pin of the Subgraph node that uses it). Types as params (no "color": vec3).
    // Default (inputs, when the user's node leaves the pin unconnected and unset): numbers, a texture path, or the name
    // of an Input node (DefaultNode: "UV", "Position", "Normal", "View Direction", "Screen Position", "Time").
    struct SGPort {
        std::string Name;
        std::string Type = "float";               // float vec2 vec3 vec4 texture
        glm::vec4 Default{ 0.0f };
        std::string Texture;                      // texture inputs: the default image
        std::string DefaultNode;                  // an Input node's output as the default instead of numbers
    };
    // Sub-graphs: a .shadergraph with "subgraph": true is a node for other graphs (the "Subgraph" node, values
    // { "graph": "Shaders/x.shadergraph" }): its "inputs" become the node's input pins and its "outputs" its output pins.
    // Inside, "Subgraph Input" nodes (values { "input": name }) give an input and one "Subgraph Output" node takes the
    // outputs. Its params join the using graph's (by name; the using graph's own win), so materials can set them.
    //   { "subgraph": true, "inputs": [ { "name": "UV", "type": "vec2", "default": "UV" } ],
    //     "outputs": [ { "name": "Height", "type": "float" } ], "nodes": [...], "links": [...] }
    // Compiling expands every Subgraph node in place (ResolveShaderGraph), sub-graphs in sub-graphs too (8 deep).
    struct ShaderGraph {
        bool Unlit = false;                       // settings: its colour only, no lighting
        bool IsSubgraph = false;                  // a node for other graphs (no Output node)
        std::vector<SGPort> Inputs, Outputs;      // sub-graphs: the pins
        std::vector<SGParam> Params;
        std::vector<SGNode> Nodes;
        std::vector<SGLink> Links;

        nlohmann::json ToJson() const;
        static ShaderGraph FromJson(const nlohmann::json& j);   // lenient: bad entries are skipped
        static ShaderGraph Default();             // a new graph: an Output node fed by a Color property
        const SGNode* Find(int id) const;
        SGNode* Find(int id);
        int NextId() const;
        const SGParam* Param(const std::string& name) const;
    };

    // ---------------------------------------------------------------- the node library
    // Pin types: 1 float, 2 vec2, 3 vec3, 4 vec4, 5 texture; 0 = dynamic (the widest of the node's dynamic inputs).
    // A float goes into any vector (all components); a wider vector into a narrower one keeps its first components;
    // a narrower one into a wider one fills with 0 (and 1 for alpha).
    struct SGPinDef {
        std::string Name;
        int Type = 1;
        glm::vec4 Default{ 0.0f };
        std::string Expr;                         // an input's default as GLSL instead of Default ("IN.UV")
    };
    struct SGNodeDef {
        std::string Type, Category, Help;
        std::vector<SGPinDef> In, Out;
        std::vector<std::string> OutExpr;         // per output: GLSL with $0.. = inputs, $T = the dynamic type
        bool Special = false;                     // compiled by hand (Output, Property, constants, texture samples)
    };
    const std::vector<SGNodeDef>& ShaderGraphNodes();
    const SGNodeDef* ShaderGraphNode(const std::string& type);
    // The pins of a node as placed (a Property's output takes its param's type; a Subgraph node's come from its file,
    // Subgraph Input / Output from the graph's own ports)
    std::vector<SGPinDef> ShaderGraphOutputs(const ShaderGraph& g, const SGNode& n);
    std::vector<SGPinDef> ShaderGraphInputs(const ShaderGraph& g, const SGNode& n);

    // How a Subgraph node finds its file (Assets path -> the graph as written, null = can't read it). ResourceLibrary
    // sets it (the editor's unsaved copy wins); without one, sub-graphs fail to compile.
    using ShaderGraphLoader = std::function<std::shared_ptr<const ShaderGraph>(const std::string& path)>;
    void SetShaderGraphLoader(ShaderGraphLoader loader);
    std::shared_ptr<const ShaderGraph> LoadShaderGraphFile(const std::string& path);   // through the loader
    // Every Subgraph node expanded in place: the result has no Subgraph nodes. Origin maps each node of the result to
    // the node of g it came from (its own id, or the Subgraph node it is inside); Uses = every file reached (deps).
    struct SGResolved {
        ShaderGraph Graph;
        std::map<int, int> Origin;
        std::vector<std::string> Uses;
        std::vector<std::string> Errors;          // a missing / looping / too deep file: "node 4: ..." style messages
        std::map<int, std::string> NodeErrors;    // per node of g
    };
    SGResolved ResolveShaderGraph(const ShaderGraph& g);
    bool ShaderGraphHasSubgraphs(const ShaderGraph& g);
    const char* ShaderGraphTypeName(int type);    // "float" "vec2" ... "texture"

    // ---------------------------------------------------------------- compiling
    // The graph as GLSL put into lit.frag, depth_prepass.frag, shadow.frag and sun_shadow.frag at "// @GRAPH_CODE"
    // (with MDB_GRAPH defined): the structs SGIn / SGOut, the param uniforms and SGOut GraphSurface(SGIn IN).
    struct SGCompiled {
        bool Ok = false;
        std::string Code;
        std::vector<std::string> Errors;          // whole-graph problems
        std::map<int, std::string> NodeErrors;    // per node id
        std::vector<SGParam> Params;              // every uniform it reads: the exposed params, then hidden ones
        std::vector<std::string> Uniforms;        // per Params entry: its GLSL name
        std::vector<int> TextureUnits;            // per Params entry: the unit of a texture (else -1)
        bool WritesAlpha = false;                 // Alpha is connected: the depth pre-pass and shadows need the graph
        std::string VertexCode;                   // Vertex Offset connected: vec3 GraphVertexOffset(SGIn IN), for the vertex shaders
        bool HasVertexOffset = false;             // (then every pass draws the graph's programs, so depth and shadows move with it)
        bool Spatial = false;                     // previews: it depends on position / normal / view (shown on a sphere)
        bool UsesSceneColor = false;              // a Scene Color node feeds the surface (the renderer copies the scene for it)
        bool Unlit = false;
        bool WritesNormal = false;                // Normal (tangent) is connected
        std::vector<std::string> Uses;            // the sub-graph files it expanded (a change to one recompiles it)
    };
    // How to compile: the function's name, the uniforms' prefix, whether to include the shared structs and helpers
    // (ShaderGraphCommonCode) and whether samplers get layout(binding) units (else units are set after linking).
    // Terrain layers compile each layer graph as TerrainGraph<n> with prefix u_TG<n>_ into one program.
    struct SGCompileOptions {
        std::string Function = "GraphSurface";
        std::string Prefix = "u_SG";
        bool Common = true;
        bool SamplerBindings = true;
        int FirstUnit = 22;
    };
    SGCompiled CompileShaderGraph(const ShaderGraph& g);
    SGCompiled CompileShaderGraph(const ShaderGraph& g, const SGCompileOptions& options);
    std::string ShaderGraphCommonCode();          // SGIn / SGOut and the node helpers
    // One node output alone, for the editor's thumbnails: vec4 GraphPreview(SGIn IN) (a float as grey, a vec2 as red / green)
    SGCompiled CompileShaderGraphPreview(const ShaderGraph& g, int nodeId, int output);

    // ---------------------------------------------------------------- running it
    // The programs of one compiled graph: 0 lit (lit.vert + lit.frag), 1 depth pre-pass, 2 point shadow, 3 sun shadow.
    // Made on first use (a GL context is needed); shared by every graph with the same code.
    class SGProgram {
    public:
        explicit SGProgram(std::string code, std::string vertexCode = "", std::string defines = "#define MDB_GRAPH 1");
        ~SGProgram();
        Shader* Get(int variant);                 // null if it failed to compile (Error says why)
        const std::string& Error() const { return m_Error; }
        const std::string& Code() const { return m_Code; }
        // Where the engine's shaders are (SceneRenderer sets it), and the program for some code (cached)
        static void SetShaderDir(const std::string& dir);
        // defines: what the host shaders are told (terrain layer programs: MDB_TERRAIN_GRAPH, MDB_TG<n>, not MDB_GRAPH)
        static std::shared_ptr<SGProgram> For(const std::string& code, const std::string& vertexCode = "",
                                              const std::string& defines = "#define MDB_GRAPH 1");
        static void ReloadAll();                  // F5: build every variant again
    private:
        std::string m_Code, m_VertexCode, m_Defines, m_Error;
        std::unique_ptr<Shader> m_Variants[4];
        bool m_Tried[4] = {};
    };

    // A material's use of a graph: the program and the values of its params (textures loaded)
    struct SGBinding {
        std::shared_ptr<SGProgram> Program;
        struct Value { std::string Uniform; int Kind = 1; glm::vec4 V{ 0.0f }; std::shared_ptr<Texture2D> Tex; int Unit = -1; };
        std::vector<Value> Values;
        bool WritesAlpha = false;
        bool HasVertexOffset = false;             // its programs move the mesh: every pass must use them
        bool UsesSceneColor = false;              // reads the scene behind it (Scene Color node): see-through pass only
        void Apply(Shader& s) const;              // set the uniforms, bind the textures
    };

} // namespace Engine

namespace Engine {

    // The Shader Graph Editor's node thumbnails: each node's first output drawn into a small texture by its own program
    // (tonemap.vert + sg_preview.frag with CompileShaderGraphPreview's code). Programs are rebuilt when a node's code
    // changes, a few per Update so an edit doesn't stall; every node is redrawn each Update so Time nodes animate.
    // Params take the graph's defaults. Needs a GL context; restores the framebuffer, viewport and program it found.
    class SGNodePreviews {
    public:
        static constexpr int Size = 96;           // pixels
        SGNodePreviews();
        ~SGNodePreviews();
        SGNodePreviews(const SGNodePreviews&) = delete;
        SGNodePreviews& operator=(const SGNodePreviews&) = delete;

        // revision: anything that changes whenever the graph does. textureFor: the image of a texture param (or null).
        void Update(const ShaderGraph& g, size_t revision, float time,
                    const std::function<std::shared_ptr<Texture2D>(const SGParam&)>& textureFor, int compileBudget = 3);
        uint32_t Texture(int nodeId) const;       // the GL texture, 0 = none (yet)
        static bool Previewable(const ShaderGraph& g, const SGNode& n);
        void Clear();

    private:
        struct Entry;
        std::map<int, std::unique_ptr<Entry>> m_Entries;
        size_t m_Revision = (size_t)-1;
        uint32_t m_Vao = 0;
    };

} // namespace Engine
