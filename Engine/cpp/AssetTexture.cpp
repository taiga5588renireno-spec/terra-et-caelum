#include "AssetTexture.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
namespace
{
struct ComApartment
{
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComApartment()
    {

        if (FAILED(status) && status != RPC_E_CHANGED_MODE)
            throw std::runtime_error("COM initialization failed.");
    }
    ~ComApartment()
    {

        if (SUCCEEDED(status))
            CoUninitialize();
    }
};
void Check(HRESULT hr)
{

    if (FAILED(hr))
        throw std::runtime_error("WIC production texture decode failed.");
}
float DecodeSrgbChannel(float encoded)
{

    if (encoded <= .04045f) return encoded / 12.92f;
    const float adjustedChannel = (encoded + .055f) / 1.055f;
    return std::pow(adjustedChannel, 2.4f);
}
float EncodeSrgbChannel(float linear)
{

    if (linear <= .0031308f) return linear * 12.92f;
    const float gammaCorrected = std::pow(linear, 1.0f / 2.4f);
    return 1.055f * gammaCorrected - .055f;
}
std::uint8_t ToUnorm8(float value)
{

    const float roundedByte = value * 255.0f + .5f;
    return static_cast<std::uint8_t>(std::clamp(roundedByte, 0.0f, 255.0f));
}
float AlphaCoverage(const TextureMip& mip, float cutoff, float scale = 1)
{

    size_t covered = 0;
    for (size_t alphaOffset = 3; alphaOffset < mip.pixels.size(); alphaOffset += 4)
    {
        const float scaledAlpha = mip.pixels[alphaOffset] / 255.0f * scale;
        if (scaledAlpha >= cutoff) ++covered;
    }
    const size_t pixelCount = mip.pixels.size() / 4;
    return static_cast<float>(covered) / static_cast<float>(pixelCount);
}
}  
AssetTexture LoadAssetTexture(const std::filesystem::path &path, TextureRole role, float cutoff)
{
    AssetTexture result;
    if (role == TextureRole::Albedo)
        result.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;

    TextureMip first{1, 1, {255, 255, 255, 255}};
    if (role == TextureRole::Normal)
        first.pixels = {128, 128, 255, 255};
    if (!path.empty())
    {
        ComApartment apartment;
        ComPtr<IWICImagingFactory> factory;
        Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
        ComPtr<IWICBitmapDecoder> decoder;
        Check(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
                                                 &decoder));
        ComPtr<IWICBitmapFrameDecode> frame;
        Check(decoder->GetFrame(0, &frame));
        Check(frame->GetSize(&first.width, &first.height));
        if (!first.width || !first.height || first.width > 8192 || first.height > 8192)
            throw std::runtime_error("Production texture dimensions exceed limits.");
        ComPtr<IWICFormatConverter> converter;
        Check(factory->CreateFormatConverter(&converter));
        Check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                    WICBitmapPaletteTypeCustom));

        const UINT rowBytes = first.width * 4;
        first.pixels.resize(static_cast<size_t>(rowBytes) * first.height);
        Check(converter->CopyPixels(nullptr, rowBytes, static_cast<UINT>(first.pixels.size()),
                                    first.pixels.data()));
    }
    if (role == TextureRole::Ui)
    {

        for (std::size_t index = 0; index < first.pixels.size(); index += 4)
        {
            const auto alpha = first.pixels[index + 3];
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                auto& color = first.pixels[index + channel];
                color = static_cast<std::uint8_t>((color * alpha + 127) / 255);
            }
        }
        result.mips.push_back(std::move(first));
        return result;
    }
    result.mips.push_back(std::move(first));
    const float coverage = cutoff > 0 ? AlphaCoverage(result.mips.front(), cutoff) : 0;
    while (result.mips.back().width > 1 || result.mips.back().height > 1)
    {
        const auto &source = result.mips.back();
        TextureMip next{std::max(1u, source.width / 2), std::max(1u, source.height / 2), {}};
        next.pixels.resize(static_cast<size_t>(next.width) * next.height * 4);
        for (UINT y = 0; y < next.height; ++y)
            for (UINT x = 0; x < next.width; ++x)
            {

                std::array<float, 4> average{};
                for (UINT dy = 0; dy < 2; ++dy)
                    for (UINT dx = 0; dx < 2; ++dx)
                    {
                        const UINT sourceY = std::min(y * 2 + dy, source.height - 1);
                        const UINT sourceX = std::min(x * 2 + dx, source.width - 1);
                        const size_t sourcePixel = static_cast<size_t>(sourceY) * source.width + sourceX;
                        const size_t sourceByteOffset = sourcePixel * 4;
                        for (size_t c = 0; c < 4; ++c)
                        {
                            float value = source.pixels[sourceByteOffset + c] / 255.f;
                            if (c < 3 && role == TextureRole::Albedo)
                                value = DecodeSrgbChannel(value);
                            if (c < 3 && role == TextureRole::Normal)
                                value = value * 2 - 1;
                            average[c] += value * .25f;
                        }
                    }
                if (role == TextureRole::Normal)
                {

                    const float lengthSquared = average[0] * average[0] + average[1] * average[1] + average[2] * average[2];
                    const float length = std::sqrt(lengthSquared);
                    for (size_t c = 0; c < 3; ++c)
                    {
                        const float fallbackComponent = c == 2 ? 1.0f : 0.0f;
                        const float unitNormalComponent = length > 1e-5f ? average[c] / length : fallbackComponent;
                        average[c] = unitNormalComponent * .5f + .5f;
                    }
                }
                for (size_t c = 0; c < 4; ++c)
                {
                    if (c < 3 && role == TextureRole::Albedo)
                        average[c] = EncodeSrgbChannel(average[c]);
                    const size_t pixelIndex = static_cast<size_t>(y) * next.width + x;
                    next.pixels[pixelIndex * 4 + c] = ToUnorm8(average[c]);
                }
            }
        if (cutoff > 0 && coverage > 0 && coverage < 1)
        {

            float low = 0;
            float high = 4;
            for (int iteration = 0; iteration < 12; ++iteration)
            {
                const float middle = (low + high) * .5f;
                if (AlphaCoverage(next, cutoff, middle) < coverage)
                    low = middle;
                else
                    high = middle;
            }
            for (size_t i = 3; i < next.pixels.size(); i += 4)
                next.pixels[i] = ToUnorm8(next.pixels[i] / 255.f * high);
        }
        result.mips.push_back(std::move(next));
    }
    return result;
}
