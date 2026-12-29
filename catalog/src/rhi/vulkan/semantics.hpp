// Direct3D joins two stages, and a vertex buffer with a shader, by the names of what is handed on; Vulkan by numbers. Here every name has its number: for the build, that writes it into the
// shaders (shader_header.cpp), and for the program, that describes its vertices (device.cpp).
#pragma once
#include <cctype>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

namespace uz {

// All shaders of the catalogue together. A new name is added here; 32 is what every card has.
inline constexpr std::string_view kSemantics[] = {"POSITION0", "POSITION1", "NORMAL0", "NORMAL1", "TANGENT0", "TEXCOORD0", "TEXCOORD1", "TEXCOORD2", "TEXCOORD3", "COLOR0", "COLOR1", "COLOR2", "COLOR3", "COLOR4",
                                                  "COLOUR0", "PLACE0", "PLACE1", "UV0", "PIECE0", "PART0", "SKIN0", "BONES0", "JOINTS0", "WEIGHTS0"};
static_assert(std::size(kSemantics) <= 32);

inline uint32_t LocationOf(std::string_view semantic) {   // as Direct3D compares them: capitals, and 0 where no number is written
    std::string wanted;
    for (const char c : semantic) wanted += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (!wanted.empty() && !std::isdigit(static_cast<unsigned char>(wanted.back()))) wanted += '0';
    for (uint32_t i = 0; i < std::size(kSemantics); ++i) if (kSemantics[i] == wanted) return i;
    throw std::runtime_error("the semantic " + wanted + " has no number in semantics.hpp");
}

}  // namespace uz
