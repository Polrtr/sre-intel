#pragma once

#include "sre/framebuffer.hpp"

#include <string>
#include <variant>

namespace sre {

// These values identify which future adapter supplied a normalized command.
// They do not mean native API capture or interception is implemented.
enum class CommandOrigin {
    Internal,
    Direct3D12Adapter,
    VulkanAdapter
};

struct ClearColor {
    Color color;
};

struct DrawTriangle {
    Vertex a;
    Vertex b;
    Vertex c;
    Color color;
};

struct UnsupportedCommand {
    std::string name;
};

using ApiPayload = std::variant<ClearColor, DrawTriangle, UnsupportedCommand>;

struct ApiCommand {
    CommandOrigin origin = CommandOrigin::Internal;
    ApiPayload payload;
};

// Internal representation. API-specific adapters should normalize their
// supported operations into ApiCommand before this translation step.
struct RenderClear {
    Color color;
};

struct RenderTriangle {
    Vertex a;
    Vertex b;
    Vertex c;
    Color color;
};

using RenderCommand = std::variant<RenderClear, RenderTriangle>;

struct TranslationResult {
    bool success = false;
    std::string message;
};

class CommandTranslator {
public:
    TranslationResult translate(const ApiCommand& source,
                                RenderCommand& destination) const;
};

class SoftwareCommandExecutor {
public:
    explicit SoftwareCommandExecutor(Framebuffer& framebuffer) noexcept;
    bool execute(const RenderCommand& command) noexcept;

private:
    Framebuffer& framebuffer_;
};

} // namespace sre
