#include "ASpineView.h"

#include <AUI/Platform/AWindow.h>
#include <AUI/Render/ACanvas.hpp>
// GL-обёртки AUI (aui.views ARender/GL: gl::Program, gl::Texture2D, gl::State) удалены на
// aui-framework/aui@8c0e4658. Ниже — локальные минимумы GlProgram/GlTexture2D, повторяющие
// поведение старых классов (тот же #version-префикс, атрибуты 0–3 через glBindAttribLocation),
// и прямые glad-вызовы вместо passthrough-обёрток gl::State.
#include <AUI/GL/gl.h>
#include <AUI/GL/Loader.h>

ASpineView::TextureLoader ASpineView::TEXTURE_LOADER{};

static constexpr auto LOG_TAG = "ASpineView";

namespace {
struct Vertex {
    glm::vec2 pos;
    glm::vec2 uv;
    uint32_t color;
    uint32_t darkColor;
};

/**
 * AUI renders with premultiplied alpha, so the shader always outputs a premultiplied color and only the
 * premultiplied variants of spine blend modes are used.
 */
struct BlendMode {
    GLenum sourceColor;
    GLenum destColor;
    GLenum sourceAlpha;
};

constexpr BlendMode BLEND_MODES[] = {
    { GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE },                         // normal
    { GL_ONE, GL_ONE, GL_ONE },                                         // additive
    { GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA },   // multiply
    { GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR },         // screen
};

constexpr auto VERTEX_SHADER = R"(
in vec2 pos;
in vec2 uv;
in vec4 lightColor;
in vec4 darkColor;
out vec2 pass_uv;
out vec4 pass_lightColor;
out vec4 pass_darkColor;
uniform mat4 transform;
void main() {
    gl_Position = transform * vec4(pos, 0.0, 1.0);
    pass_uv = uv;
    pass_lightColor = vec4(lightColor.rgb * lightColor.a, lightColor.a);
    pass_darkColor = darkColor;
}
)";

// two color tint, the formula of spine runtimes for premultiplied textures
constexpr auto FRAGMENT_SHADER = R"(
in vec2 pass_uv;
in vec4 pass_lightColor;
in vec4 pass_darkColor;
out vec4 fragColor;
uniform sampler2D albedo;
uniform int premultiplied;
void main() {
    vec4 texColor = texture(albedo, pass_uv);
    if (premultiplied == 0) {
        texColor.rgb *= texColor.a;
    }
    fragColor.a = texColor.a * pass_lightColor.a;
    fragColor.rgb = ((texColor.a - 1.0) * pass_darkColor.a + 1.0 - texColor.rgb) * pass_darkColor.rgb
                  + texColor.rgb * pass_lightColor.rgb;
}
)";

// Локальный минимум вместо удалённого gl::Program: тот же #version-префикс (330 core / 300 es)
// и порядок вызовов (loadBoth → bindAttribute → compile), uniform'ы — без кэша значений
// (старый gl::Program кэшировал по id Uniform; spine рисует немного батчей, некритично).
class GlProgram {
public:
    GlProgram() { mProgram = glCreateProgram(); }
    ~GlProgram() {
        if (mProgram == 0) {
            return;
        }
        glDetachShader(mProgram, mVertex);
        glDetachShader(mProgram, mFragment);
        glDeleteShader(mVertex);
        glDeleteShader(mFragment);
        glDeleteProgram(mProgram);
    }
    GlProgram(const GlProgram&) = delete;
    GlProgram& operator=(const GlProgram&) = delete;

    void loadBoth(std::string_view vertex, std::string_view fragment) {
        mVertex = loadShader(vertex, GL_VERTEX_SHADER);
        mFragment = loadShader(fragment, GL_FRAGMENT_SHADER);
    }

    void bindAttribute(GLuint index, const char* name) { glBindAttribLocation(mProgram, index, name); }

    void compile() {
        glAttachShader(mProgram, mVertex);
        glAttachShader(mProgram, mFragment);
        glLinkProgram(mProgram);

        GLint success;
        glGetProgramiv(mProgram, GL_LINK_STATUS, &success);
        if (!success) {
            char buf[8192];
            GLsizei len;
            glGetProgramInfoLog(mProgram, sizeof(buf), &len, buf);
            if (len) {
                ALogger::warn("OpenGL") << "Shader program link message: " << buf;
            }
            throw AException("Failed to link shader program");
        }
    }

    void label(const char* name) {
        if (!glObjectLabel) {
            return;
        }
        glObjectLabel(GL_PROGRAM, mProgram, -1, name);
        std::string s(name);
        glObjectLabel(GL_SHADER, mVertex, -1, (s + "/Vertex").c_str());
        glObjectLabel(GL_SHADER, mFragment, -1, (s + "/Fragment").c_str());
    }

    void use() const { glUseProgram(mProgram); }

    void set(const char* name, int value) const {
        auto loc = glGetUniformLocation(mProgram, name);
        if (loc >= 0) {
            glUniform1i(loc, value);
        }
    }

    void set(const char* name, const glm::mat4& value) const {
        auto loc = glGetUniformLocation(mProgram, name);
        if (loc >= 0) {
            glUniformMatrix4fv(loc, 1, GL_FALSE, &value[0][0]);
        }
    }

private:
    static GLuint loadShader(std::string_view code, GLenum type) {
        // префикс версии — как у старого gl::Program::load
        std::string prefix;
        if (gl::isES()) {
            prefix = "#version 300 es\n";
        } else {
            prefix = "#version 330 core\n";
        }
        prefix += "precision highp float;\nprecision highp int;\n";

        const char* codeData[2] { prefix.data(), code.data() };
        const GLint codeLen[2] { GLint(prefix.size()), GLint(code.size()) };

        GLuint shader = glCreateShader(type);
        glShaderSource(shader, 2, codeData, codeLen);
        glCompileShader(shader);

        GLint success;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
        if (!success) {
            char buf[8192];
            GLsizei len;
            glGetShaderInfoLog(shader, sizeof(buf), &len, buf);
            if (len) {
                ALogger::warn("OpenGL") << "Shader compile message: " << buf;
            }
            throw AException("Failed to compile shader");
        }
        return shader;
    }

    GLuint mProgram = 0;
    GLuint mVertex = 0;
    GLuint mFragment = 0;
};

// Локальный минимум вместо удалённого gl::Texture2D: как старый tex2D(AImageView) —
// bind + glTexImage2D с распознаванием формата (упрощённая копия TextureFormatRecognition).
class GlTexture2D {
public:
    GlTexture2D() { glGenTextures(1, &mHandle); }
    ~GlTexture2D() {
        if (mHandle == 0) {
            return;
        }
        glDeleteTextures(1, &mHandle);
    }
    GlTexture2D(const GlTexture2D&) = delete;
    GlTexture2D& operator=(const GlTexture2D&) = delete;

    void tex2D(AImageView image) {
        bind();
        GLint internalformat = GL_RGBA8;
        GLenum format = GL_RGBA;
        GLenum type = GL_UNSIGNED_BYTE;
        switch (image.format()) {
            case APixelFormat::R8G8B8_UNORM:
                internalformat = GL_RGB8;
                format = GL_RGB;
                break;
            case APixelFormat::R8G8B8A8_UNORM:
                break;
            case APixelFormat::B8G8R8A8_UNORM:
#if defined(GL_BGRA_EXT) && !defined(GL_BGRA)
                format = GL_BGRA_EXT;
#elif defined(GL_BGRA)
                format = GL_BGRA;
#endif
                break;
            default:
                ALogger::warn("ASpineView") << "Unhandled format: " << static_cast<int>(image.format())
                                            << " (defaulting to RGBA8)";
                break;
        }
        glTexImage2D(GL_TEXTURE_2D, 0, internalformat, image.width(), image.height(), 0, format, type,
                     image.buffer().empty() ? nullptr : image.buffer().data());
    }

    void bind(uint8_t index = 0) {
        glActiveTexture(GL_TEXTURE0 + index);
        glBindTexture(GL_TEXTURE_2D, mHandle);
    }

private:
    GLuint mHandle = 0;
};

constexpr const char* UNIFORM_ALBEDO = "albedo";
constexpr const char* UNIFORM_PREMULTIPLIED = "premultiplied";
constexpr const char* UNIFORM_TRANSFORM = "transform";   // бывший aui::ShaderUniforms::TRANSFORM

GlProgram& shader() {
    static AOptional<GlProgram> program;
    if (!program) {
        program.emplace();
        program->loadBoth(VERTEX_SHADER, FRAGMENT_SHADER);
        program->bindAttribute(0, "pos");
        program->bindAttribute(1, "uv");
        program->bindAttribute(2, "lightColor");
        program->bindAttribute(3, "darkColor");
        program->compile();
        program->label("ASpineView");
    }
    return *program;
}

struct Batch {
    GlTexture2D* texture;
    spine::BlendMode blendMode;
    size_t firstIndex;
    size_t indexCount;
};

struct Geometry {
    AVector<Vertex> vertices;
    AVector<uint32_t> indices;
    AVector<Batch> batches;
};

/**
 * GL objects shared by all spine views: the context is shared and the draw list executes the views one by one.
 */
struct GlObjects {
    GLuint vao = 0;
    GLuint vertexBuffer = 0;
    GLuint indexBuffer = 0;

    GlObjects() {
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vertexBuffer);
        glGenBuffers(1, &indexBuffer);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*) offsetof(Vertex, pos));
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*) offsetof(Vertex, uv));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*) offsetof(Vertex, color));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*) offsetof(Vertex, darkColor));
        glEnableVertexAttribArray(3);
        glBindVertexArray(0);
    }
};

void drawGeometry(const glm::mat4& transform, const Geometry& geometry, bool usePma) {
    static GlObjects objects;

    auto& program = shader();
    program.use();
    program.set(UNIFORM_TRANSFORM, transform);
    program.set(UNIFORM_ALBEDO, 0);
    program.set(UNIFORM_PREMULTIPLIED, usePma ? 1 : 0);

    glBindVertexArray(objects.vao);
    glBindBuffer(GL_ARRAY_BUFFER, objects.vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(geometry.vertices.size() * sizeof(Vertex)), geometry.vertices.data(),
                 GL_STREAM_DRAW);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(geometry.indices.size() * sizeof(uint32_t)),
                 geometry.indices.data(), GL_STREAM_DRAW);

    glEnable(GL_BLEND);
    for (const auto& batch : geometry.batches) {
        const auto& blendMode = BLEND_MODES[batch.blendMode];
        glBlendFuncSeparate(blendMode.sourceColor, blendMode.destColor, blendMode.sourceAlpha, blendMode.destColor);
        batch.texture->bind(0);
        glDrawElements(GL_TRIANGLES, GLsizei(batch.indexCount), GL_UNSIGNED_INT,
                       reinterpret_cast<const void*>(batch.firstIndex * sizeof(uint32_t)));
    }

    // AUI doesn't know what we've touched; leave its state consistent.
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

}   // namespace

ASpineView::ASpineView(_<spine::Atlas> atlas, _<spine::SkeletonData> skeletonData, _<spine::AnimationStateData> animationStateData)
  : mAtlas(std::move(atlas))
  , mSkeletonData(std::move(skeletonData))
  , mAnimationStateData(std::move(animationStateData))
  , mSkeleton(mSkeletonData.get())
  , mAnimationState(mAnimationStateData.get()) {}

ASpineView::~ASpineView() = default;

constexpr uint32_t remapColor(uint32_t color) {
    return (color & 0xFF00FF00) | ((color & 0x00FF0000) >> 16) | ((color & 0x000000FF) << 16);
}

void ASpineView::render(ARenderContext ctx) {
    AView::render(ctx);

    if (!mSkeletonRenderer) {
        mSkeletonRenderer.emplace();
    }

    const auto now = std::chrono::high_resolution_clock::now();
    float delta = std::chrono::duration_cast<std::chrono::milliseconds>(now - mStartTime).count() / 1000.f;
    mStartTime = now;

    // Update and apply the animation state to the skeleton
    mAnimationState.update(delta);
    mAnimationState.apply(mSkeleton);

    // Update the skeleton time (used for physics)
    mSkeleton.update(delta);

    // Calculate the new pose
    mSkeleton.updateWorldTransform();

    // the geometry is collected right away: the draw list executes the callback later.
    Geometry geometry;
    for (auto command = mSkeletonRenderer->render(mSkeleton); command != nullptr; command = command->next) {
        const auto baseVertex = uint32_t(geometry.vertices.size());
        for (int i = 0; i < command->numVertices; ++i) {
            geometry.vertices.push_back(Vertex {
              .pos = { command->positions[i * 2], command->positions[i * 2 + 1] },
              .uv = { command->uvs[i * 2], command->uvs[i * 2 + 1] },
              .color = remapColor(command->colors[i]),
              .darkColor = remapColor(command->darkColors[i]),
            });
        }
        const auto firstIndex = geometry.indices.size();
        for (int i = 0; i < command->numIndices; ++i) {
            geometry.indices.push_back(baseVertex + command->indices[i]);
        }
        geometry.batches.push_back(Batch {
          .texture = static_cast<GlTexture2D*>(command->texture),
          .blendMode = command->blendMode,
          .firstIndex = firstIndex,
          .indexCount = size_t(command->numIndices),
        });
    }

    auto local = glm::translate(glm::mat4(1.f), glm::vec3(glm::vec2(*size()) / 2.f, 0.f));
    if (mSizing == Sizing::UNIFORM) {
        float scale = glm::min(size()->x / mSkeletonData->getWidth(), size()->y / mSkeletonData->getHeight()) * 0.5f;
        local = glm::scale(local, glm::vec3(scale, scale, 1.f));
    }

    if (!geometry.batches.empty()) {
        ctx.canvas.enqueueGlCallback(
            [backend = &ctx.backend, local, geometry = std::move(geometry), usePma = mUsePma](const glm::mat4& transform) {
                drawGeometry(backend->getProjectionMatrix() * transform * local, geometry, usePma);
            });
    }
    redraw();
}

static GLint parseFilter(spine::TextureFilter filter) {
    switch (filter) {
        case spine::TextureFilter_Nearest:
            return GL_NEAREST;

        default:
            return GL_LINEAR;
    }
}

static GLint parseWrap(spine::TextureWrap wrap) {
    switch (wrap) {
        default:
        case spine::TextureWrap_ClampToEdge:
            return GL_CLAMP_TO_EDGE;

        case spine::TextureWrap_Repeat:
            return GL_REPEAT;

        case spine::TextureWrap_MirroredRepeat:
            return GL_MIRRORED_REPEAT;
    }
}

void ASpineView::TextureLoader::load(spine::AtlasPage &page, const spine::String &path) {
    auto image = AImage::fromUrl(path.buffer());
    if (!image) {
        throw AException("can't load spine texture atlas: {}"_format(path.buffer()));
    }
    auto texture = new GlTexture2D;
    texture->tex2D(*image);

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, parseFilter(page.minFilter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, parseFilter(page.magFilter));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, parseWrap(page.uWrap));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, parseWrap(page.vWrap));

    page.width = image->width();
    page.height = image->height();

    page.setRendererObject(texture);
}

void ASpineView::TextureLoader::unload(void *texture) {
    delete static_cast<GlTexture2D*>(texture);
}

spine::SpineExtension *spine::getDefaultExtension() {
    return new spine::DefaultSpineExtension();
}
