// Compiles one entry of an HLSL file to SPIR-V and writes it as a header, with the arguments that dxc takes for Direct3D 12:
//   shader_header [-WX] -D NAME -T PROFILE -E ENTRY -Vn NAME -Fh OUT.h FILE.hlsl
// What the stages hand on gets the number of its name (semantics.hpp).
#include "semantics.hpp"

#include <dxc/dxcapi.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

namespace {

using Words = std::vector<std::uint32_t>;

template <class T> struct Held {
    T* p = nullptr;
    ~Held() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
};

Words compile(const std::filesystem::path& file, const std::string& entry, const std::string& profile, const std::vector<std::string>& more) {
    Held<IDxcUtils> utils;
    Held<IDxcCompiler3> compiler;
    Held<IDxcIncludeHandler> includes;
    Held<IDxcBlobEncoding> source;
    Held<IDxcResult> result;
    if (FAILED(DxcCreateInstance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) || FAILED(DxcCreateInstance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(&compiler))) ||
        FAILED(utils->CreateDefaultIncludeHandler(&includes)))
        throw std::runtime_error("the shader compiler does not start");
    if (FAILED(utils->LoadFile(file.wstring().c_str(), nullptr, &source))) throw std::runtime_error("cannot read " + file.string());
    // The blocks of constants are at the bindings 1 to 4 of set 0 and the samplers from 8 on; everything else lies in the one array of set 1.
    std::vector<std::wstring> with{file.wstring(), L"-E", std::filesystem::path(entry).wstring(), L"-T", std::filesystem::path(profile).wstring(), L"-I", file.parent_path().wstring(), L"-spirv", L"-fspv-target-env=vulkan1.3",
                                   L"-O3", L"-HV", L"2018", L"-fvk-use-dx-layout", L"-fspv-use-unknown-image-format", L"-fspv-reflect", L"-fvk-s-shift", L"8", L"0", L"-fvk-bind-resource-heap", L"0", L"1", L"-fspv-entrypoint-name=main"};
    if (profile[0] == 'p') with.push_back(L"-fvk-use-dx-position-w");
    for (const auto& m : more) with.push_back(std::filesystem::path(m).wstring());
    std::vector<const wchar_t*> words;
    for (const auto& w : with) words.push_back(w.c_str());
    const DxcBuffer text{source->GetBufferPointer(), source->GetBufferSize(), DXC_CP_ACP};
    if (FAILED(compiler->Compile(&text, words.data(), static_cast<UINT32>(words.size()), includes.p, __uuidof(IDxcResult), reinterpret_cast<void**>(&result)))) throw std::runtime_error("the shader compiler failed");
    Held<IDxcBlobUtf8> said;
    Held<IDxcBlob> code;
    result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(&said), nullptr);
    if (said.p && said->GetStringLength()) std::fprintf(stderr, "%s\n", said->GetStringPointer());
    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (FAILED(status)) throw std::runtime_error(file.string() + ": " + entry);
    result->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void**>(&code), nullptr);
    Words out(code->GetBufferSize() / 4);
    std::memcpy(out.data(), code->GetBufferPointer(), out.size() * 4);
    return out;
}

Words numbered(const Words& code) {   // and without the names, that no driver has to know
    constexpr std::uint32_t kExtension = 10, kDecorate = 71, kDecorateString = 5632, kMemberDecorateString = 5633;   // instructions
    constexpr std::uint32_t kLocation = 30, kUserSemantic = 5635, kUserType = 5636;                                  // decorations
    const auto each = [&](auto what) {
        for (std::size_t at = 5; at < code.size(); at += code[at] >> 16) {
            if (!(code[at] >> 16) || at + (code[at] >> 16) > code.size()) throw std::runtime_error("the compiler made a damaged shader");
            what(code[at] & 0xffff, code.data() + at, code[at] >> 16);
        }
    };
    std::map<std::uint32_t, std::string> names;
    each([&](std::uint32_t op, const std::uint32_t* w, std::uint32_t) { if (op == kDecorateString && w[2] == kUserSemantic) names[w[1]] = reinterpret_cast<const char*>(w + 3); });
    Words out(code.begin(), code.begin() + 5);
    each([&](std::uint32_t op, const std::uint32_t* w, std::uint32_t count) {
        if ((op == kDecorateString || op == kMemberDecorateString) && (w[op == kDecorateString ? 2 : 3] == kUserSemantic || w[op == kDecorateString ? 2 : 3] == kUserType)) return;
        if (op == kExtension && std::strstr(reinterpret_cast<const char*>(w + 1), "GOOGLE")) return;
        out.insert(out.end(), w, w + count);
        if (op != kDecorate || w[2] != kLocation) return;
        const auto name = names.find(w[1]);
        if (name == names.end()) throw std::runtime_error("something is handed on without a name");
        if (name->second.compare(0, 3, "SV_") != 0) out.back() = uz::LocationOf(name->second);   // else: a target of a pixel shader has its number already
    });
    return out;
}

}  // namespace

int main(int count, char** words) {
    try {
        std::string profile, entry, name;
        std::filesystem::path out, file;
        std::vector<std::string> more;
        for (int i = 1; i < count; ++i) {
            const std::string word = words[i];
            const auto next = [&]() -> std::string { if (++i >= count) throw std::runtime_error(word + " needs something behind it"); return words[i]; };
            if (word == "-T") profile = next();
            else if (word == "-E") entry = next();
            else if (word == "-Vn") name = next();
            else if (word == "-Fh") out = next();
            else if (word == "-D") more.insert(more.end(), {word, next()});
            else if (word == "-WX") more.push_back(word);
            else file = word;
        }
        if (profile.empty() || entry.empty() || name.empty() || out.empty() || file.empty()) throw std::runtime_error("[-WX] -D NAME -T PROFILE -E ENTRY -Vn NAME -Fh OUT.h FILE.hlsl");
        const auto code = numbered(compile(file, entry, profile, more));
        std::ofstream to(out);
        to << "// " << file.filename().string() << ": " << entry << "\nalignas(4) inline constexpr unsigned char " << name << "[] = {";
        const auto* bytes = reinterpret_cast<const unsigned char*>(code.data());
        for (std::size_t i = 0; i < code.size() * 4; ++i) to << (i % 32 ? "" : "\n") << static_cast<unsigned>(bytes[i]) << ',';
        to << "\n};\n";
        if (!to.flush()) throw std::runtime_error("cannot write " + out.string());
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "shader_header: %s\n", e.what());
        return 1;
    }
}
