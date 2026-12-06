#include "ASpineView.h"

#include <AUI/Platform/AWindow.h>
#include <AUI/Render/ACanvas.hpp>
#include <AUI/Render/ARender/IRendererBackend.h>
#include <AUI/Render/ARender/GL/gl.h>
#include <AUI/Render/ARender/GL/State.h>
#include <AUI/Render/ARender/GL/Program.h>
#include <AUI/Render/ARender/GL/Texture2D.h>
#include <AUI/Render/ARender/GL/Vao.h>
#include <AUI/Render/ARender/GL/Vbo.h>
#include <AUI/Render/ARender/GL/ShaderUniforms.h>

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

const gl::Program::Uniform UNIFORM_ALBEDO("albedo");
const gl::Program::Uniform UNIFORM_PREMULTIPLIED("premultiplied");

gl::Program& shader() {
    static AOptional<gl::Program> program;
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
    gl::Texture2D* texture;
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
        gl::State::bindVertexArray(vao);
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
        gl::State::bindVertexArray(0);
    }
};

void drawGeometry(const glm::mat4& transform, const Geometry& geometry, bool usePma) {
    static GlObjects objects;

    auto& program = shader();
    program.use();
    program.set(aui::ShaderUniforms::TRANSFORM, transform);
    program.set(UNIFORM_ALBEDO, 0);
    program.set(UNIFORM_PREMULTIPLIED, usePma ? 1 : 0);

    gl::State::bindVertexArray(objects.vao);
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

    // AUI doesn't know what we've touched; leave its state cache consistent.
    gl::State::bindVertexArray(0);
    gl::State::activeTexture(0);
    gl::State::bindTexture(GL_TEXTURE_2D, 0);
    gl::State::useProgram(0);
    gl::Program::currentShader() = nullptr;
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
          .texture = static_cast<gl::Texture2D*>(command->texture),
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
    auto texture = new gl::Texture2D;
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
    delete static_cast<gl::Texture2D*>(texture);
}

spine::SpineExtension *spine::getDefaultExtension() {
    return new spine::DefaultSpineExtension();
}
