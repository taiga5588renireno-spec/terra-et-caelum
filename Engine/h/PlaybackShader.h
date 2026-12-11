#pragma once

#include <d3dcompiler.h>
#include <filesystem>


inline HRESULT LoadPlaybackShader(LPCWSTR source, const D3D_SHADER_MACRO* defines,
    ID3DInclude* include, LPCSTR entry, LPCSTR profile, UINT flags, UINT effectFlags,
    ID3DBlob** shader, ID3DBlob** diagnostics)
{
    const std::filesystem::path path(source);
    auto name = path.stem();
    name += std::string(".") + entry + "." + profile + ".cso";
    const auto compiled = path.parent_path() / L"ShaderCache" / name;
    std::error_code sourceError, cacheError;

    auto sourcePath = path;
    auto sourceTime = std::filesystem::last_write_time(sourcePath, sourceError);
    if (sourceError)
    {
        sourcePath = path.parent_path() / L"shaders" / path.filename();
        sourceTime = std::filesystem::last_write_time(sourcePath, sourceError);
    }
    const auto cacheTime = std::filesystem::last_write_time(compiled, cacheError);
    const bool cacheIsCurrent = !sourceError && !cacheError && cacheTime >= sourceTime;
    const bool usesDefaultVariant = !defines && effectFlags == 0;
    if (cacheIsCurrent && usesDefaultVariant && SUCCEEDED(D3DReadFileToBlob(compiled.c_str(), shader)))
        return S_OK;

    return D3DCompileFromFile(sourcePath.c_str(), defines, include, entry, profile, flags, effectFlags, shader, diagnostics);
}
