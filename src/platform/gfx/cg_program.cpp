// cg_program.cpp - see cg_program.h.
#include "platform/gfx/cg_program.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "platform/gfx/cg_preproc.h"
#include "platform/gfx/device.h"
#include "platform/gfx/gl.h"
#include "platform/gfx/glsl_mobile.h"
#include "platform/gfx/glsl_scalarize.h"
#include "platform/gfx/mesh.h"
#include "platform/gfx/perf.h"
#include "platform/hostfs.h"
#include "platform/log.h"
#include "platform/sdl/app.h"
#ifdef __ANDROID__
#include <SDL3/SDL_system.h>
#endif

namespace dotd::gfx::cg {
namespace {

// ---- the pixel shaders at half precision (DOTD_FP16=1) ---------------------------------------------------------
// The PS3 game compiles its pixel shaders with -fastprecision -fastmath (ShaderGen_BuildCompilerArgs_maybe 0xfe518
// builds the arguments, ShaderGen_CompileCgSource_maybe 0xfe818 hands them to the built-in Cg compiler for
// sce_fp_rsx): float arithmetic at the RSX's faster 16-bit precision. GLSL ES says the same with mediump, which phone
// GPUs run at twice the rate (a desktop GPU ignores it). The translated pixel GLSL gets a default "precision mediump
// float" and stays highp where 16 bits would show:
//   - the varyings and every struct field (the interpolated texture coordinates and positions as they come in);
//   - every vec2: the uber-shader's 2-vectors are texture coordinates (its helpers take them as float2 parameters
//     and locals: GetNormalTextureVector(float2 texCoord), f2Basetex, ...);
//   - every uniform but a few colours and directions (kHalfUniforms), and those too when the vertex stage declares
//     them (GLSL ES: a uniform of both stages has one precision).
// Integers and samplers keep the header's highp. Off unless DOTD_FP16=1 (README "Half precision").
const std::set<std::string> kHalfUniforms = {
    "u_f4PixelDirLight", "u_f4PixelDirLightColor", "u_f4PixelAmbientColor", "u_f4PixelPointLightColor",
    "u_f4SpecularColor", "u_f4PixelMaterialColor", "u_f4PixelMatFx", "u_f4SpecialLight", "u_f3MinMaxShadow",
    "u_af4Gauss5x5", "dotd_alphaRef",
};

bool HalfPrecision() {
    static const int on = [] {
        const char* env = std::getenv("DOTD_FP16");
        return env != nullptr && std::strcmp(env, "1") == 0 ? 1 : 0;
    }();
    return on == 1;
}

bool IsFloatType(const std::string& t) { return t == "float" || t.rfind("vec", 0) == 0 || t.rfind("mat", 0) == 0; }

// "  TYPE name..." after `prefix` (e.g. "uniform "): the type and the name (empty when the line is not one).
void SplitDeclaration(const std::string& line, size_t at, std::string* type, std::string* name) {
    type->clear();
    name->clear();
    const size_t t0 = line.find_first_not_of(' ', at);
    if (t0 == std::string::npos) return;
    const size_t t1 = line.find(' ', t0);
    if (t1 == std::string::npos) return;
    *type = line.substr(t0, t1 - t0);
    const size_t n0 = line.find_first_not_of(' ', t1);
    size_t n1 = n0;
    while (n1 < line.size() && (std::isalnum(static_cast<unsigned char>(line[n1])) != 0 || line[n1] == '_')) ++n1;
    if (n0 != std::string::npos) *name = line.substr(n0, n1 - n0);
}

// Every "vec2 <identifier>" (a declaration, a parameter, a return type; not a constructor "vec2(") as highp.
std::string HighpVec2(const std::string& line) {
    std::string out;
    size_t i = 0;
    while (i < line.size()) {
        const size_t at = line.find("vec2", i);
        if (at == std::string::npos) break;
        const bool startsWord = at == 0 || !(std::isalnum(static_cast<unsigned char>(line[at - 1])) != 0 || line[at - 1] == '_');
        size_t next = at + 4;
        const bool endsWord = next >= line.size() || !(std::isalnum(static_cast<unsigned char>(line[next])) != 0 || line[next] == '_');
        while (next < line.size() && line[next] == ' ') ++next;
        const bool declares = next < line.size() && (std::isalpha(static_cast<unsigned char>(line[next])) != 0 || line[next] == '_');
        const bool qualified = at >= 6 && line.compare(at - 6, 6, "highp ") == 0;
        out += line.substr(i, at - i);
        if (startsWord && endsWord && declares && !qualified) out += "highp ";
        out += "vec2";
        i = at + 4;
    }
    return out + line.substr(i);
}

// The pixel GLSL with the half precision above; `vertexUniforms` are the vertex stage's.
std::string PixelAtHalfPrecision(const std::string& glsl, const std::vector<UniformInfo>& vertexUniforms) {
    std::set<std::string> shared;
    for (const UniformInfo& u : vertexUniforms) shared.insert(u.name);
    std::istringstream in(glsl);
    std::string line, out, type, name;
    bool inStruct = false;
    while (std::getline(in, line)) {
        if (line.rfind("#version", 0) == 0) {
            out += line + "\nprecision mediump float;\n";
            continue;
        }
        if (line.rfind("struct ", 0) == 0) {
            inStruct = true;
        } else if (inStruct && line.rfind("};", 0) == 0) {
            inStruct = false;
        } else if (inStruct) {
            SplitDeclaration(line, 0, &type, &name);
            if (IsFloatType(type)) line.insert(line.find(type), "highp ");
        } else if (line.rfind("uniform ", 0) == 0) {
            SplitDeclaration(line, 8, &type, &name);
            const bool half = kHalfUniforms.count(name) != 0 && shared.count(name) == 0;
            if (IsFloatType(type) && !half) line.insert(8, "highp ");
        } else if (line.rfind("in ", 0) == 0) {
            SplitDeclaration(line, 3, &type, &name);
            if (IsFloatType(type)) line.insert(3, "highp ");
        }
        out += HighpVec2(line) + "\n";
    }
    return out;
}

// After both stages of a variant are translated.
void ApplyPrecision(Program* program) {
    if (ScalarizeEnabled()) Scalarize(&program->vertex.glsl, &program->pixel.glsl);  // (glsl_scalarize.h)
    if (UnrollSkinEnabled()) program->vertex.glsl = UnrollSkinLoop(program->vertex.glsl);  // (glsl_mobile.h)
    if (TrimVaryingsEnabled()) TrimVaryings(&program->vertex.glsl, &program->pixel.glsl);  // (glsl_mobile.h)
    if (HalfPrecision()) program->pixel.glsl = PixelAtHalfPrecision(program->pixel.glsl, program->vertex.uniforms);
    if (DiscardSplitEnabled()) program->pixelWithoutTail = WithoutAlphaTestTail(program->pixel.glsl);  // (glsl_mobile.h)
}

Sources g_sources;
bool g_sourcesLoaded = false;

// ---- stage translations, kept (perf) -----------------------------------------------------------------------------------
// The translator is a pure function of the preprocessed text, and define lists that differ only in defines whose tests
// do not change a stage's text preprocess to the same text: the key bits the original's matchers ignore
// (ShaderVariantKey_MatchesVertexShader / MatchesPixelShader) mostly are such defines, and a level's variants differ
// from the shader cache's keys in exactly those. So a stage text translated once is not translated again: the next
// variant with that text pays for the preprocessor only (about 3 ms of the 3.8). Shared by the prebuild's threads
// (g_translationMutex). The key: two 64-bit hashes of the text and its length. (Keeping translations by the defines
// each preprocessing read instead was measured: the stages test those bits too, so nearly every variant read differently.)
struct TextKey {
    uint64_t a = 0, b = 0;
    size_t size = 0;
    bool operator<(const TextKey& o) const {
        return a != o.a ? a < o.a : b != o.b ? b < o.b : size < o.size;
    }
};
std::mutex g_translationMutex;
std::map<TextKey, std::shared_ptr<const Translation>> g_translations[2];  // [vertex, pixel]: by preprocessed text

TextKey KeyOfText(const std::string& text) {
    TextKey key;
    key.a = 0xcbf29ce484222325ull;
    key.b = 0x84222325cbf29ce4ull;
    for (const char c : text) {
        key.a = (key.a ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
        key.b = (key.b + static_cast<unsigned char>(c) + 1) * 0x9e3779b97f4a7c15ull;
        key.b ^= key.b >> 29;
    }
    key.size = text.size();
    return key;
}

// BuildStage (cg_to_glsl.h) with the translations of earlier texts looked up after the preprocessor.
bool TranslateStage(Stage stage, const std::vector<Define>& defines, Translation* out, std::string* error) {
    const int index = stage == Stage::kVertex ? 0 : 1;
    std::string text;
    if (!Preprocess(stage == Stage::kVertex ? g_sources.vertex : g_sources.pixel, defines, &text, error)) return false;
    const TextKey key = KeyOfText(text);
    {
        std::lock_guard<std::mutex> lock(g_translationMutex);
        const auto found = g_translations[index].find(key);
        if (found != g_translations[index].end()) {
            *out = *found->second;
            return true;
        }
    }
    if (!Translate(text, stage, stage == Stage::kVertex ? "VertexShaderMain" : "PixelShaderMain", out, error)) return false;
    std::lock_guard<std::mutex> lock(g_translationMutex);
    g_translations[index].emplace(key, std::make_shared<const Translation>(*out));
    return true;
}

struct ShaderObject {
    uint32_t gl = 0;
    uint32_t id = 0;
    std::string error;
    bool unchecked = false;  // background builds: compiled, its status not asked yet
};
std::map<std::string, ShaderObject> g_vertexShaders;  // GLSL text -> compiled shader
std::map<std::string, ShaderObject> g_pixelShaders;
std::map<std::string, std::unique_ptr<Program>> g_programs;           // define list -> program
std::map<std::pair<uint32_t, uint32_t>, uint32_t> g_linked;           // (vertex id, pixel id) -> GL program
Statistics g_stats;
uint32_t g_generation = 0;  // DestroyPrograms calls (ProgramsGeneration)

}  // namespace

std::string DescribeProgram(uint32_t glProgram) {
    for (const auto& [key, program] : g_programs) {
        const bool twin = program->tailFreeState == 2 && program->tailFreeProgram == glProgram;  // (DOTD_DISCARD_SPLIT)
        if (program->glProgram != glProgram && !twin) continue;
        size_t lines = 0;
        for (char c : program->pixel.glsl) lines += c == '\n';
        return "ps" + std::to_string(program->pixelShaderId) + " vs" + std::to_string(program->vertexShaderId) + " fslines " +
               std::to_string(lines) + (twin ? " no-alpha-test" : "") + " | " + key;
    }
    return std::string();
}

namespace {

std::string DefineKey(const std::vector<Define>& defines) {
    std::string key;
    for (const Define& d : defines) {
        key += d.name;
        key += '=';
        key += d.value;
        key += ';';
    }
    return key;
}

// ---- the variant list (cg_program.h) ----------------------------------------------------------------------------------
constexpr const char* kVariantListHeader = "dotd-shader-variants 1";
constexpr size_t kVariantListMaxLine = 8192;
constexpr size_t kVariantListMaxEntries = 20000;
bool g_listChecked = false;   // the environment variable was looked at
bool g_listOn = false;
std::string g_listPath;
int g_listGroup = -1;
std::map<int, std::vector<std::string>> g_listByGroup;      // group -> define keys, in file order
std::set<std::pair<int, std::string>> g_listEntries;         // what the file holds

std::string DefaultVariantListPath() {
    namespace fs = std::filesystem;
#ifdef __ANDROID__
    if (const char* intPath = SDL_GetAndroidInternalStoragePath()) {
        if (*intPath != 0) return (fs::path(intPath) / "cache" / "shader-variants.txt").string();
    }
#endif
    if (const char* local = std::getenv("LOCALAPPDATA")) {
        if (*local != 0) return (fs::path(local) / "dotd" / "cache" / "shader-variants.txt").string();
    }
    if (const char* home = std::getenv("HOME")) {
        if (*home != 0) return (fs::path(home) / ".cache" / "dotd" / "shader-variants.txt").string();
    }
    return std::string();
}

// "name=value;name=value;" (DefineKey) back into the define list; false for anything else.
bool ParseDefineKey(const std::string& key, std::vector<Define>* defines) {
    defines->clear();
    size_t at = 0;
    while (at < key.size()) {
        const size_t end = key.find(';', at);
        if (end == std::string::npos) return false;
        const size_t equals = key.find('=', at);
        if (equals == std::string::npos || equals > end || equals == at) return false;
        Define define;
        define.name = key.substr(at, equals - at);
        define.value = key.substr(equals + 1, end - equals - 1);
        defines->push_back(std::move(define));
        at = end + 1;
    }
    return !defines->empty();
}

void LoadVariantList() {
    g_listByGroup.clear();
    g_listEntries.clear();
    std::ifstream file(g_listPath);
    std::string line;
    if (!file || !std::getline(file, line)) return;  // no file yet
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != kVariantListHeader) {
        DOTD_LOG("cg: %s is not a variant list of this version: started again", g_listPath.c_str());
        file.close();
        std::error_code ignored;
        std::filesystem::remove(g_listPath, ignored);
        return;
    }
    std::vector<Define> defines;
    while (std::getline(file, line) && g_listEntries.size() < kVariantListMaxEntries) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.size() > kVariantListMaxLine) continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0) continue;
        char* end = nullptr;
        const long group = std::strtol(line.c_str(), &end, 10);
        if (end != line.c_str() + tab || group < 0 || group > 100000) continue;
        std::string key = line.substr(tab + 1);
        if (!ParseDefineKey(key, &defines)) continue;
        if (g_listEntries.emplace(static_cast<int>(group), key).second) g_listByGroup[static_cast<int>(group)].push_back(std::move(key));
    }
}

// DOTD_SHADER_LIST (once): a path turns the list on, "off" keeps it off whatever EnableVariantList is given.
bool g_listForcedOff = false;
void CheckVariantListEnvironment() {
    if (g_listChecked) return;
    g_listChecked = true;
    const char* env = std::getenv("DOTD_SHADER_LIST");
    if (env == nullptr || *env == 0) return;
    if (std::string(env) == "off") {
        g_listForcedOff = true;
        return;
    }
    g_listPath = env;
    g_listOn = true;
    LoadVariantList();
}

// A variant was built: listed under the current group when it is not there yet (appended to the file at once: the run
// may end without a shutdown).
void NoteVariantBuilt(const std::string& key) {
    CheckVariantListEnvironment();
    if (!g_listOn || g_listGroup < 0 || key.size() > kVariantListMaxLine || g_listEntries.size() >= kVariantListMaxEntries) return;
    if (!g_listEntries.emplace(g_listGroup, key).second) return;
    g_listByGroup[g_listGroup].push_back(key);
    std::error_code ignored;
    const std::filesystem::path path(g_listPath);
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ignored);
    const bool fresh = !std::filesystem::exists(path, ignored);
    std::ofstream file(g_listPath, std::ios::app);
    if (!file) return;
    if (fresh) file << kVariantListHeader << '\n';
    file << g_listGroup << '\t' << key << '\n';
}

ShaderObject& Compile(std::map<std::string, ShaderObject>& cache, const std::string& glsl, bool vertex) {
    auto found = cache.find(glsl);
    if (found != cache.end()) return found->second;
    const perf::Scope scope(perf::kWorkShaderCompile);
    ShaderObject object;
    object.id = static_cast<uint32_t>(cache.size());
    object.gl = gl::glCreateShader(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
    const std::string source = gl::ShaderSourceForContext(glsl.c_str());
    const char* text = source.c_str();
    gl::glShaderSource(object.gl, 1, &text, nullptr);
    gl::glCompileShader(object.gl);
    GLint ok = 0;
    gl::glGetShaderiv(object.gl, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        gl::glGetShaderInfoLog(object.gl, sizeof log, nullptr, log);
        object.error = std::string(vertex ? "vertex" : "pixel") + " shader: " + log;
        gl::glDeleteShader(object.gl);
        object.gl = 0;
    }
    if (vertex) ++g_stats.vertexShaders;
    else ++g_stats.pixelShaders;
    return cache.emplace(glsl, object).first->second;
}

// The samplers' texture units are their register numbers (after a link).
void SetSamplerUnits(GLuint p, const Program& program) {
    GlUseProgram(p);  // (stays current: mesh.h)
    for (const SamplerInfo& sampler : program.pixel.samplers) {
        const GLint loc = gl::glGetUniformLocation(p, sampler.name.c_str());
        if (loc >= 0) gl::glUniform1i(loc, sampler.unit);
    }
}

// ---- builds beside the game (cg_program.h) -----------------------------------------------------------------------------
// The web build's background builds and the native prebuild: a build is translated, then handed to the driver without
// waiting for it (with KHR_parallel_shader_compile its shaders compile and its program links on the driver's threads),
// then finished once the driver says it is done (or at once, waiting, when a draw needs it).
constexpr GLenum kCompletionStatus = 0x91B1;  // GL_COMPLETION_STATUS_KHR / _ARB
#ifdef __EMSCRIPTEN__
constexpr double kStartBudgetMs = 8.0;        // per frame: the translations of the variants first met in play
#endif

struct Build {
    Program* program = nullptr;      // the web: in g_programs; the prebuild: `owned` until it is finished
    std::unique_ptr<Program> owned;  // (the prebuild)
    std::string key;                 // the define list (DefineKey)
    std::vector<Define> defines;
    std::atomic<int> translation{0};  // the prebuild: 0 waiting, 1 being translated (a worker or the main thread), 2 done
    std::string translateError;       // empty when both stages translated
    bool started = false;        // translated, its shaders compiling, its program linking
    bool finished = false;       // ready or failed
    ShaderObject* vs = nullptr;
    ShaderObject* ps = nullptr;
    GLuint link = 0;             // the program being linked (shared by the builds of the same shader pair)
};
std::list<Build> g_builds;  // (the web)
std::map<std::pair<uint32_t, uint32_t>, GLuint> g_linking;           // (vertex id, pixel id) -> program being linked
std::map<std::pair<uint32_t, uint32_t>, std::string> g_failedLinks;  // pairs that did not link
#ifdef __EMSCRIPTEN__
double g_startedMs = 0.0;     // this frame's StartBuild time
#endif
int g_backgroundBuilds = -1;  // -1: not looked yet

bool BackgroundBuilds() {
    if (g_backgroundBuilds < 0) {
        g_backgroundBuilds = 0;
        GLint count = 0;
        gl::glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        for (GLint i = 0; i < count; ++i) {
            const char* ext = reinterpret_cast<const char*>(gl::glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
            if (ext == nullptr) continue;
            if (std::strcmp(ext, "GL_KHR_parallel_shader_compile") == 0) g_backgroundBuilds = 1;
#ifndef __EMSCRIPTEN__
            if (std::strcmp(ext, "GL_ARB_parallel_shader_compile") == 0) g_backgroundBuilds = 1;
#endif
        }
#ifdef __EMSCRIPTEN__
        DOTD_LOG("cg: shader programs are built %s",
                 g_backgroundBuilds ? "in the background (KHR_parallel_shader_compile)" : "at their first use");
        if (HalfPrecision()) DOTD_LOG("cg: pixel shaders at half precision (DOTD_FP16=1)");
        const char* alphaTest = std::getenv("DOTD_ALPHATEST");
        if (alphaTest != nullptr && std::strcmp(alphaTest, "0") == 0) {
            DOTD_LOG("cg: no alpha test in the pixel shaders (DOTD_ALPHATEST=0: a measurement, cut-outs draw solid)");
        }
#else
        // The driver's compiler threads: as many as it likes (0xFFFFFFFF; the extension's default may be none). AMD's GL
        // driver compiles in the calls themselves either way (measured 2026-11-28).
        typedef void(DOTD_GLAPI * PFN_MaxShaderCompilerThreads)(GLuint count);
        auto setThreads = reinterpret_cast<PFN_MaxShaderCompilerThreads>(
            platform::sdl::GetGLProcAddress("glMaxShaderCompilerThreadsKHR"));
        if (setThreads == nullptr) {
            setThreads = reinterpret_cast<PFN_MaxShaderCompilerThreads>(
                platform::sdl::GetGLProcAddress("glMaxShaderCompilerThreadsARB"));
        }
        if (setThreads != nullptr) setThreads(0xFFFFFFFFu);
        else g_backgroundBuilds = 0;
        DOTD_LOG("cg: parallel_shader_compile %s (the prebuild hands over a few ms of programs per frame)",
                 g_backgroundBuilds ? "asked for" : "not there");
#endif
    }
    return g_backgroundBuilds == 1;
}

void FailBuild(Build& b, const std::string& why) {
    b.program->error = why;
    b.program->building = false;
    b.finished = true;
    ++g_stats.failures;
    DOTD_LOG("cg: variant failed: %s", why.c_str());
}

// A shader object compiling: nothing is asked back, so the driver (the browser) compiles it beside the game.
ShaderObject& CompileNoWait(std::map<std::string, ShaderObject>& cache, const std::string& glsl, bool vertex) {
    auto found = cache.find(glsl);
    if (found != cache.end()) return found->second;
    ShaderObject object;
    object.id = static_cast<uint32_t>(cache.size());
    object.gl = gl::glCreateShader(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
    const std::string source = gl::ShaderSourceForContext(glsl.c_str());
    const char* text = source.c_str();
    gl::glShaderSource(object.gl, 1, &text, nullptr);
    gl::glCompileShader(object.gl);
    object.unchecked = true;
    if (vertex) ++g_stats.vertexShaders;
    else ++g_stats.pixelShaders;
    return cache.emplace(glsl, object).first->second;
}

void CheckShader(ShaderObject& object, bool vertex) {
    if (!object.unchecked) return;
    object.unchecked = false;
    GLint ok = 0;
    gl::glGetShaderiv(object.gl, GL_COMPILE_STATUS, &ok);
    if (ok) return;
    char log[2048];
    gl::glGetShaderInfoLog(object.gl, sizeof log, nullptr, log);
    object.error = std::string(vertex ? "vertex" : "pixel") + " shader: " + log;
    gl::glDeleteShader(object.gl);
    object.gl = 0;
}

// The variant's two stages translated (no GL, no shared state: the prebuild's worker threads run it).
void TranslateBuild(Build& b) {
    std::string error;
    bool translated = TranslateStage(Stage::kVertex, b.defines, &b.program->vertex, &error);
    if (!translated) error = "vertex stage: " + error;
    if (translated) {
        translated = TranslateStage(Stage::kPixel, b.defines, &b.program->pixel, &error);
        if (!translated) error = "pixel stage: " + error;
        if (translated) ApplyPrecision(b.program);
    }
    b.translateError = translated ? std::string() : error;
}

// The translated variant handed to the driver: its two shaders compile and its program links from here on (or it is
// ready at once: the same pair linked before).
void SubmitBuild(Build& b) {
    b.started = true;
    if (!b.translateError.empty()) {
        FailBuild(b, b.translateError);
        return;
    }
    b.vs = &CompileNoWait(g_vertexShaders, b.program->vertex.glsl, true);
    b.ps = &CompileNoWait(g_pixelShaders, b.program->pixel.glsl, false);
    b.program->vertexShaderId = b.vs->id;
    b.program->pixelShaderId = b.ps->id;
    const std::pair<uint32_t, uint32_t> pair(b.vs->id, b.ps->id);
    if (b.vs->gl == 0) {
        FailBuild(b, b.vs->error);
    } else if (b.ps->gl == 0) {
        FailBuild(b, b.ps->error);
    } else if (g_linked.count(pair) == 0 && g_failedLinks.count(pair) == 0) {
        auto linking = g_linking.find(pair);
        if (linking == g_linking.end()) {
            const GLuint p = gl::glCreateProgram();
            gl::glAttachShader(p, b.vs->gl);
            gl::glAttachShader(p, b.ps->gl);
            gl::glLinkProgram(p);
            linking = g_linking.emplace(pair, p).first;
        }
        b.link = linking->second;
    }
}

#ifdef __EMSCRIPTEN__
void StartBuild(Build& b) {
    const auto start = std::chrono::steady_clock::now();
    const perf::Scope scope(perf::kWorkShader);
    {
        const perf::Scope translate(perf::kWorkShaderTranslate);
        TranslateBuild(b);
    }
    SubmitBuild(b);
    g_startedMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}
#endif

// Completes a build the driver has finished (`wait`: whether it has or not, waiting for it). True when the build is
// over, ready or failed. (The web: an unstarted build is started first.)
bool FinishBuild(Build& b, bool wait) {
    if (b.finished) return true;
#ifdef __EMSCRIPTEN__
    if (!b.started) {
        if (!wait) return false;
        StartBuild(b);
        if (b.finished) return true;
    }
#endif
    const std::pair<uint32_t, uint32_t> pair(b.vs->id, b.ps->id);
    auto linked = g_linked.find(pair);
    if (linked == g_linked.end()) {
        const auto failed = g_failedLinks.find(pair);
        if (failed != g_failedLinks.end()) {
            FailBuild(b, failed->second);
            return true;
        }
        if (!wait) {
            GLint complete = 0;
            gl::glGetProgramiv(b.link, kCompletionStatus, &complete);
            if (!complete) return false;
        }
        const perf::Scope scope(perf::kWorkShader);
        const perf::Scope linkScope(perf::kWorkShaderLink);
        CheckShader(*b.vs, true);
        CheckShader(*b.ps, false);
        std::string error = b.vs->gl == 0 ? b.vs->error : b.ps->gl == 0 ? b.ps->error : std::string();
        if (error.empty()) {
            GLint ok = 0;
            gl::glGetProgramiv(b.link, GL_LINK_STATUS, &ok);
            if (!ok) {
                char log[2048];
                gl::glGetProgramInfoLog(b.link, sizeof log, nullptr, log);
                error = std::string("link: ") + log;
            }
        }
        g_linking.erase(pair);
        if (!error.empty()) {
            gl::glDeleteProgram(b.link);
            g_failedLinks[pair] = error;
            FailBuild(b, error);
            return true;
        }
        SetSamplerUnits(b.link, *b.program);
        linked = g_linked.emplace(pair, b.link).first;
        ++g_stats.linkedPrograms;
    }
    b.program->glProgram = linked->second;
    b.program->building = false;
    b.finished = true;
    return true;
}

// ---- the prebuild (cg_program.h; native) ------------------------------------------------------------------------------
// Translation threads take the queue in order and translate (pure CPU). The main thread hands the translated builds to
// the driver and finishes them, about 2 ms per frame (PollBuilds): with parallel_shader_compile the driver compiles and
// links on its own threads and the main thread only asks whether it is done. AMD's GL driver compiles inside
// glCompileShader / glLinkProgram whatever is asked (1-2 ms a program with its shader cache warm, 10-120 ms cold), and
// it serialises the compiles of every context (measured 2026-11-28: three compile threads with shared contexts took as
// long and blocked the main thread's GL calls throughout), so the compiles stay on the main thread, a slice per frame.
#ifndef __EMSCRIPTEN__
#if defined(__ANDROID__)
constexpr double kPrebuildBudgetMs = 2.0;  // per frame: the main thread's part (handing programs over, finishing them)
#else
// [spyro port] The PC: the game's own frame is 2-3 ms of the 16.7, so 4 ms of programs a frame (a warm driver cache
// finishes the list in about 3 s; a cold one, about 3.5 ms a program, two a frame instead of six).
constexpr double kPrebuildBudgetMs = 4.0;
#endif
constexpr size_t kPrebuildInFlight = 96;   // programs handed to the driver and not finished, at most
std::vector<std::unique_ptr<Build>> g_prebuild;  // in queue order; kept until the threads are joined
std::map<std::string, Build*> g_prebuildByKey;   // define list -> its build, until it is finished
std::vector<std::thread> g_translators;
std::atomic<size_t> g_nextTranslation{0};
std::atomic<bool> g_stopWorkers{false};
size_t g_submitNext = 0;       // the first build not handed to the driver yet (queue order)
std::list<Build*> g_inFlight;  // handed to the driver, not finished
size_t g_prebuildDone = 0;
std::chrono::steady_clock::time_point g_prebuildStart;
double g_prebuildMainMs = 0.0;  // the main thread's time in the prebuild (statistics)

void TranslationThread() {
    for (;;) {
        if (g_stopWorkers.load(std::memory_order_relaxed)) return;
        const size_t i = g_nextTranslation.fetch_add(1);
        if (i >= g_prebuild.size()) return;
        Build& b = *g_prebuild[i];
        int expected = 0;
        if (!b.translation.compare_exchange_strong(expected, 1)) continue;  // the main thread took it
        TranslateBuild(b);
        b.translation.store(2, std::memory_order_release);
    }
}

void JoinWorkers() {
    g_stopWorkers = true;
    for (std::thread& t : g_translators) {
        if (t.joinable()) t.join();
    }
    g_translators.clear();
    g_stopWorkers = false;
}

// The threads stopped before the process ends (a std::thread still running at exit would end it with terminate).
struct WorkerJoiner {
    ~WorkerJoiner() { JoinWorkers(); }
} g_workerJoiner;

// A finished build goes where GetProgram finds it; its GLSL text is let go (the shader table keeps one copy per text).
void AdoptPrebuild(Build& b) {
    b.program->vertex.glsl = std::string();
    b.program->pixel.glsl = std::string();
    g_prebuildByKey.erase(b.key);
    g_programs.emplace(b.key, std::move(b.owned));
    ++g_prebuildDone;
}

// Translated and handed to the driver (`wait`: translated here when no thread has it yet, or the thread waited for).
// True once it is finished (adopted); false when it is not translated yet (not `wait`) or the driver is building it.
bool SubmitPrebuild(Build& b, bool wait) {
    if (b.finished) return true;
    if (b.translation.load(std::memory_order_acquire) != 2) {
        if (!wait) return false;
        int expected = 0;
        if (b.translation.compare_exchange_strong(expected, 1)) {
            const perf::Scope translate(perf::kWorkShaderTranslate);
            TranslateBuild(b);
            b.translation.store(2, std::memory_order_release);
        } else {
            while (b.translation.load(std::memory_order_acquire) != 2) std::this_thread::yield();
        }
    }
    if (!b.started) {
        SubmitBuild(b);
        if (b.finished) {
            AdoptPrebuild(b);
            return true;
        }
    }
    return false;
}

// Moves a prebuild on: translated, handed to the driver, finished (`wait`: all of it now). True once it is finished.
bool AdvancePrebuild(Build& b, bool wait) {
    if (SubmitPrebuild(b, wait)) return true;
    if (!b.started || !FinishBuild(b, wait)) return false;
    AdoptPrebuild(b);
    return true;
}

void EndPrebuild(const char* how) {
    JoinWorkers();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_prebuildStart).count();
    DOTD_LOG("cg: prebuild %s: %zu of %zu variants in %.0f ms (main thread %.0f ms; %zu vertex and %zu pixel texts)", how,
             g_prebuildDone, g_prebuild.size(), ms, g_prebuildMainMs, g_translations[0].size(), g_translations[1].size());
    // A build not finished (stopped early) has no program in g_programs: its variant builds at first use. Its link, if
    // one was started, is deleted by DestroyPrograms (g_linking).
    g_prebuild.clear();
    g_prebuildByKey.clear();
    g_inFlight.clear();
    g_submitNext = 0;
    g_prebuildDone = 0;
    g_nextTranslation = 0;
}

void PollPrebuild() {
    if (g_prebuild.empty()) return;
    const auto start = std::chrono::steady_clock::now();
    auto spent = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); };
    // [spyro port] The budget holds for the finishing too: a finish is where the driver does its work (NVIDIA, its cache
    // cold: 3-7 ms a program), and every finished one in flight (up to kPrebuildInFlight) was taken in one frame.
    for (auto it = g_inFlight.begin(); it != g_inFlight.end() && spent() < kPrebuildBudgetMs;) {
        if (AdvancePrebuild(**it, false)) it = g_inFlight.erase(it);
        else ++it;
    }
    while (g_submitNext < g_prebuild.size() && g_inFlight.size() < kPrebuildInFlight && spent() < kPrebuildBudgetMs) {
        Build& b = *g_prebuild[g_submitNext];
        if (b.finished) {
            ++g_submitNext;
            continue;
        }
        if (b.translation.load(std::memory_order_acquire) != 2) break;  // (the threads go in the same order)
        ++g_submitNext;
        if (!AdvancePrebuild(b, false)) g_inFlight.push_back(&b);
    }
    g_prebuildMainMs += spent();
    if (g_prebuildDone == g_prebuild.size()) EndPrebuild("done beside the game");
}
#endif

}  // namespace

// ---- the variants' twins without the alpha-test tail (cg_program.h, DOTD_DISCARD_SPLIT) -----------------------------
namespace {
std::map<std::pair<uint32_t, uint32_t>, GLuint> g_tailFreeLinking;  // (vertex id, pixel id) -> twin being linked (the web)

bool FinishTailFree(const Program& program, GLuint link, uint32_t vsId, ShaderObject& ps) {
    CheckShader(ps, false);
    GLint ok = 0;
    if (ps.gl != 0) gl::glGetProgramiv(link, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        if (ps.gl != 0) gl::glGetProgramInfoLog(link, sizeof log, nullptr, log);
        DOTD_LOG("cg: the variant's program without the alpha-test tail failed (%s): %s", ps.gl == 0 ? ps.error.c_str() : "link", log);
        gl::glDeleteProgram(link);
        return false;
    }
    SetSamplerUnits(link, program);
    g_linked[std::make_pair(vsId, ps.id)] = link;
    ++g_stats.linkedPrograms;
    return true;
}
}  // namespace

uint32_t AlphaTestFreeProgram(const Program* program) {
    if (program == nullptr || program->glProgram == 0 || program->pixelWithoutTail.empty() || !IsReady()) return 0;
    if (program->tailFreeState == 2) return program->tailFreeProgram;
    if (program->tailFreeState == 3) return 0;
    // The pixel shader object of the tail-free text (shared by every variant with that text), linked with the variant's
    // vertex shader object.
    ShaderObject* vs = nullptr;
    for (auto& entry : g_vertexShaders) {
        if (entry.second.id == program->vertexShaderId) vs = &entry.second;
    }
    if (vs == nullptr || vs->gl == 0) {
        program->tailFreeState = 3;
        return 0;
    }
#ifdef __EMSCRIPTEN__
    const bool background = BackgroundBuilds();
#else
    const bool background = false;
#endif
    ShaderObject& ps = background ? CompileNoWait(g_pixelShaders, program->pixelWithoutTail, false)
                                  : Compile(g_pixelShaders, program->pixelWithoutTail, false);
    const std::pair<uint32_t, uint32_t> pair(vs->id, ps.id);
    const auto linked = g_linked.find(pair);
    if (linked != g_linked.end()) {
        program->tailFreeProgram = linked->second;
        program->tailFreeState = 2;
        return linked->second;
    }
    GLuint link = 0;
    auto linking = g_tailFreeLinking.find(pair);
    if (linking == g_tailFreeLinking.end()) {
        if (ps.gl == 0 && !ps.unchecked) {
            DOTD_LOG("cg: the variant's program without the alpha-test tail failed: %s", ps.error.c_str());
            program->tailFreeState = 3;
            return 0;
        }
        link = gl::glCreateProgram();
        gl::glAttachShader(link, vs->gl);
        gl::glAttachShader(link, ps.gl);
        gl::glLinkProgram(link);
        if (!background) {
            if (!FinishTailFree(*program, link, vs->id, ps)) {
                program->tailFreeState = 3;
                return 0;
            }
            program->tailFreeProgram = link;
            program->tailFreeState = 2;
            return link;
        }
        linking = g_tailFreeLinking.emplace(pair, link).first;
    }
    // (the web: asked again at the variant's later draws, drawn with the tail meanwhile)
    link = linking->second;
    GLint complete = 0;
    gl::glGetProgramiv(link, kCompletionStatus, &complete);
    if (!complete) {
        program->tailFreeState = 1;
        return 0;
    }
    g_tailFreeLinking.erase(linking);
    if (!FinishTailFree(*program, link, vs->id, ps)) {
        program->tailFreeState = 3;
        return 0;
    }
    program->tailFreeProgram = link;
    program->tailFreeState = 2;
    return link;
}

void PollBuilds() {
#ifndef __EMSCRIPTEN__
    PollPrebuild();
#else
    g_startedMs = 0.0;
    if (g_builds.empty()) return;
    for (auto it = g_builds.begin(); it != g_builds.end();) {
        if (FinishBuild(*it, false)) it = g_builds.erase(it);
        else ++it;
    }
    for (Build& b : g_builds) {
        if (b.started) continue;
        if (g_startedMs >= kStartBudgetMs) break;
        StartBuild(b);
    }
#endif
}

void FlushBuilds() {
#ifdef __EMSCRIPTEN__
    // Everything handed to the browser first (it builds several at a time), then each one waited for.
    for (Build& b : g_builds) {
        if (!b.started && !b.finished) StartBuild(b);
    }
    for (Build& b : g_builds) FinishBuild(b, true);
    g_builds.clear();
#endif
}

std::string GameExecutablePath(const std::string& usrdir) {
    const std::string elf = usrdir + "/EBOOT.elf";
    dotd::platform::hostfs::Info info;
    if (dotd::platform::hostfs::Stat(elf, &info)) return elf;
    return usrdir + "/EBOOT.BIN";
}

bool InitSources(const char* ebootPath, std::string* error) {
    if (g_sourcesLoaded) return true;
    if (!LoadGameSources(ebootPath, &g_sources, error)) return false;
    g_sourcesLoaded = true;
    return true;
}

bool SourcesLoaded() { return g_sourcesLoaded; }
const Sources& GameSources() { return g_sources; }

const Program* GetProgram(const std::vector<Define>& defines) {
    const std::string key = DefineKey(defines);
    auto found = g_programs.find(key);
    if (found != g_programs.end()) return found->second.get();
#ifndef __EMSCRIPTEN__
    // A variant the prebuild has not finished yet: finished now (translated here unless a worker has it).
    const auto pending = g_prebuildByKey.find(key);
    if (pending != g_prebuildByKey.end()) {
        const perf::Scope scope(perf::kWorkShader);
        const auto start = std::chrono::steady_clock::now();
        Build& b = *pending->second;
        g_inFlight.remove(&b);
        AdvancePrebuild(b, true);
        g_prebuildMainMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        NoteVariantBuilt(key);  // (the variant list, cg_program.h: it was used)
        found = g_programs.find(key);
        return found != g_programs.end() ? found->second.get() : nullptr;
    }
#endif
#ifdef __EMSCRIPTEN__
    if (IsReady() && g_sourcesLoaded && BackgroundBuilds()) {
        NoteVariantBuilt(key);  // (the variant list, cg_program.h)
        ++g_stats.variants;
        Program* program = g_programs.emplace(key, std::unique_ptr<Program>(new Program())).first->second.get();
        program->building = true;
        g_builds.emplace_back();
        Build& b = g_builds.back();
        b.program = program;
        b.defines = defines;
        if (g_startedMs < kStartBudgetMs) StartBuild(b);  // (else PollBuilds starts it in a later frame)
        return program;
    }
#endif
    const perf::Scope scope(perf::kWorkShader);
    if (IsReady()) NoteVariantBuilt(key);  // (the variant list, cg_program.h)
    ++g_stats.variants;
    std::unique_ptr<Program> program(new Program());
    auto fail = [&](const std::string& why) {
        program->error = why;
        ++g_stats.failures;
        DOTD_LOG("cg: variant failed: %s", why.c_str());
        return g_programs.emplace(key, std::move(program)).first->second.get();
    };
    if (!g_sourcesLoaded) return fail("the Cg sources are not loaded");
    std::string error;
    {
        const perf::Scope translate(perf::kWorkShaderTranslate);
        if (!TranslateStage(Stage::kVertex, defines, &program->vertex, &error)) return fail("vertex stage: " + error);
        if (!TranslateStage(Stage::kPixel, defines, &program->pixel, &error)) return fail("pixel stage: " + error);
        ApplyPrecision(program.get());
    }
    if (const char* dumpDir = std::getenv("DOTD_DUMP_GLSL")) {  // DEV: the generated GLSL of every variant, for debugging
        static int dumped = 0;
        const std::string base = std::string(dumpDir) + "/variant" + std::to_string(dumped++);
        std::ofstream(base + ".vs.glsl") << program->vertex.glsl;
        std::ofstream(base + ".fs.glsl") << program->pixel.glsl;
        std::ofstream(base + ".defines.txt") << key;
    }
    if (!IsReady()) {
        // No GL context (headless): translation only; glProgram stays 0 but the interface is filled.
        return g_programs.emplace(key, std::move(program)).first->second.get();
    }
    ShaderObject& vs = Compile(g_vertexShaders, program->vertex.glsl, true);
    ShaderObject& ps = Compile(g_pixelShaders, program->pixel.glsl, false);
    CheckShader(vs, true);  // (compiled by a build beside the game: its status not asked yet)
    CheckShader(ps, false);
    program->vertexShaderId = vs.id;
    program->pixelShaderId = ps.id;
    if (vs.gl == 0) return fail(vs.error);
    if (ps.gl == 0) return fail(ps.error);
    const std::pair<uint32_t, uint32_t> pair(vs.id, ps.id);
    auto link = g_linked.find(pair);
    if (link != g_linked.end()) {
        program->glProgram = link->second;
    } else {
        const perf::Scope linkScope(perf::kWorkShaderLink);
        GLuint p = 0;
        const auto linking = g_linking.find(pair);  // a build beside the game is linking the pair: that link, waited for
        if (linking != g_linking.end()) {
            p = linking->second;
            g_linking.erase(linking);
        } else {
            p = gl::glCreateProgram();
            gl::glAttachShader(p, vs.gl);
            gl::glAttachShader(p, ps.gl);
            gl::glLinkProgram(p);
        }
        GLint ok = 0;
        gl::glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048];
            gl::glGetProgramInfoLog(p, sizeof log, nullptr, log);
            gl::glDeleteProgram(p);
            g_failedLinks[pair] = std::string("link: ") + log;
            return fail(std::string("link: ") + log);
        }
        SetSamplerUnits(p, *program);
        g_linked[pair] = p;
        ++g_stats.linkedPrograms;
        program->glProgram = p;
    }
    return g_programs.emplace(key, std::move(program)).first->second.get();
}

Statistics GetStatistics() { return g_stats; }

void DestroyPrograms() {
#ifndef __EMSCRIPTEN__
    if (!g_prebuild.empty()) EndPrebuild("stopped (the programs were destroyed)");
#endif
    std::set<GLuint> programs;  // (a program can be in more than one table)
    for (auto& entry : g_linking) programs.insert(entry.second);
    for (auto& entry : g_linked) programs.insert(entry.second);
    for (auto& entry : g_tailFreeLinking) programs.insert(entry.second);
    g_tailFreeLinking.clear();
    g_builds.clear();
    g_linking.clear();
    g_failedLinks.clear();
    if (IsReady()) {
        ForgetPrograms();  // (mesh.h: the backend's per-program state and the current program)
        for (GLuint p : programs) gl::glDeleteProgram(p);
        for (auto& entry : g_vertexShaders) {
            if (entry.second.gl != 0) gl::glDeleteShader(entry.second.gl);
        }
        for (auto& entry : g_pixelShaders) {
            if (entry.second.gl != 0) gl::glDeleteShader(entry.second.gl);
        }
    }
    g_vertexShaders.clear();
    g_pixelShaders.clear();
    g_programs.clear();
    g_linked.clear();
    g_stats = Statistics();
    ++g_generation;
}

uint32_t ProgramsGeneration() { return g_generation; }

namespace {
bool g_prebuildEnabled = false;
}  // namespace

void EnablePrebuild(bool on) { g_prebuildEnabled = on; }

void StartPrebuild(const std::vector<std::vector<Define>>& variants) {
#ifndef __EMSCRIPTEN__
    bool enabled = g_prebuildEnabled;
    if (const char* env = std::getenv("DOTD_SHADER_PREBUILD")) enabled = std::strcmp(env, "0") != 0;
    if (!enabled || !IsReady() || !g_sourcesLoaded || !g_prebuild.empty()) return;
    g_prebuildStart = std::chrono::steady_clock::now();
    g_prebuildMainMs = 0.0;
    std::set<std::string> seen;
    auto add = [&](const std::vector<Define>& defines) {
        std::string key = DefineKey(defines);
        if (g_programs.count(key) != 0 || !seen.insert(key).second) return;
        std::unique_ptr<Build> b(new Build());
        b->owned.reset(new Program());
        b->program = b->owned.get();
        b->defines = defines;
        b->key = std::move(key);
        g_prebuildByKey[b->key] = b.get();
        g_prebuild.push_back(std::move(b));
        ++g_stats.variants;
    };
    // The listed variants first (every group's: each one was drawn in an earlier run), then the caller's.
    CheckVariantListEnvironment();
    std::vector<Define> defines;
    for (const auto& group : g_listByGroup) {
        for (const std::string& key : group.second) {
            if (ParseDefineKey(key, &defines)) add(defines);
        }
    }
    for (const std::vector<Define>& v : variants) add(v);
    if (g_prebuild.empty()) return;
    BackgroundBuilds();  // (looked now: the driver's compiler threads asked for, logged)
    const unsigned cores = std::thread::hardware_concurrency();
    unsigned translators = cores >= 4 ? cores / 2 - 1 : 1;  // (the game and the driver want the rest)
    if (translators > 6) translators = 6;
    for (unsigned i = 0; i < translators; ++i) g_translators.emplace_back(TranslationThread);
    DOTD_LOG("cg: prebuild of %zu shader variants started (%u translation threads)", g_prebuild.size(), translators);
#else
    (void)variants;
#endif
}

bool PrebuildRunning() {
#ifndef __EMSCRIPTEN__
    return !g_prebuild.empty();
#else
    return false;
#endif
}

void FinishPrebuild() {
#ifndef __EMSCRIPTEN__
    if (g_prebuild.empty()) return;
    const auto start = std::chrono::steady_clock::now();
    const size_t left = g_prebuild.size() - g_prebuildDone;
    // In chunks: a chunk handed to the driver (with parallel_shader_compile its threads build several at a time), then
    // each of it waited for.
    constexpr size_t kChunk = 128;
    for (size_t first = 0; first < g_prebuild.size(); first += kChunk) {
        const size_t last = first + kChunk < g_prebuild.size() ? first + kChunk : g_prebuild.size();
        for (size_t i = first; i < last; ++i) SubmitPrebuild(*g_prebuild[i], true);
        for (size_t i = first; i < last; ++i) AdvancePrebuild(*g_prebuild[i], true);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    g_prebuildMainMs += ms;
    DOTD_LOG("cg: prebuild: the last %zu variants waited for in %.0f ms", left, ms);
    EndPrebuild("finished on a loading screen");
#endif
}

void StopPrebuild() {
#ifndef __EMSCRIPTEN__
    if (!g_prebuild.empty()) EndPrebuild("stopped");
#endif
}

void EnableVariantList(const char* path) {
    CheckVariantListEnvironment();
    if (g_listForcedOff || g_listOn) return;  // the environment variable's choice stays
    g_listPath = path != nullptr && *path != 0 ? std::string(path) : DefaultVariantListPath();
    if (g_listPath.empty()) return;
    g_listOn = true;
    LoadVariantList();
}

void SetVariantGroup(int group) { g_listGroup = group; }

int PrewarmVariantGroup(int group, void (*built)(const Program* program)) {
    CheckVariantListEnvironment();
    if (!g_listOn || !IsReady() || !g_sourcesLoaded) return 0;
    const auto listed = g_listByGroup.find(group);
    if (listed == g_listByGroup.end()) return 0;
    const std::vector<std::string> keys = listed->second;  // (a copy: GetProgram may add to the list)
    const auto start = std::chrono::steady_clock::now();
    int count = 0;
    std::vector<Define> defines;
#ifdef __EMSCRIPTEN__
    std::vector<const Program*> programs;  // (background builds: started in the loop, all waited for after it)
#endif
    for (const std::string& key : keys) {
        if (g_programs.find(key) != g_programs.end()) continue;
        if (!ParseDefineKey(key, &defines)) continue;
        const Program* program = GetProgram(defines);
        ++count;
#ifdef __EMSCRIPTEN__
        programs.push_back(program);
#else
        if (built != nullptr && program != nullptr && program->glProgram != 0) built(program);
#endif
    }
#ifdef __EMSCRIPTEN__
    FlushBuilds();
    for (const Program* program : programs) {
        if (built != nullptr && program != nullptr && program->glProgram != 0) built(program);
    }
#endif
    if (count != 0) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        DOTD_LOG("cg: %d shader variant(s) of group %d built ahead in %.0f ms (%s)", count, group, ms, g_listPath.c_str());
    }
    return count;
}

}  // namespace dotd::gfx::cg
