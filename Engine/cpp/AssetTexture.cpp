// ============================================================
// ファイル: AssetTexture.cpp
// 画像を読み、役割に合わせてミップまで作る。GPUへ上げる前段で、色の扱いをここで決める。
// パスが空でも白（法線なら真上向き）の1枚を返す。素材が欠けても描画を止めないため。
// ============================================================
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
// WICを使う間だけCOMを初期化する。所有はこのスタック上のオブジェクトで、
// factory等より先に作って後に消える順に置く。既に別モードで初期化済みならそちらに任せ、
// 自分で初期化できた時だけデストラクタで閉じる。初期化に失敗したら例外。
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
// WICの失敗は例外で読み込み全体を止める。半端なテクスチャを返さないため。
void Check(HRESULT hr)
{

    if (FAILED(hr))
        throw std::runtime_error("WIC production texture decode failed.");
}
// sRGBの1チャンネルを線形へ戻す。アルベドの平均は線形で取らないと暗く寄る。
// 引数・戻り値とも0〜1の範囲を想定する。
float DecodeSrgbChannel(float encoded)
{

    if (encoded <= .04045f) return encoded / 12.92f;
    const float adjustedChannel = (encoded + .055f) / 1.055f;
    return std::pow(adjustedChannel, 2.4f);
}
// 線形の1チャンネルをsRGBへ戻す。DecodeSrgbChannelの逆。
float EncodeSrgbChannel(float linear)
{

    if (linear <= .0031308f) return linear * 12.92f;
    const float gammaCorrected = std::pow(linear, 1.0f / 2.4f);
    return 1.055f * gammaCorrected - .055f;
}
// 0〜1の値を四捨五入して1バイトへ。範囲外は端に寄せる。
std::uint8_t ToUnorm8(float value)
{

    const float roundedByte = value * 255.0f + .5f;
    return static_cast<std::uint8_t>(std::clamp(roundedByte, 0.0f, 255.0f));
}
// cutoff以上のalphaを持つ画素の割合を返す（0〜1）。葉の透け具合をミップでも保つ材料。
// scaleは判定前にalphaへ掛ける倍率で、ミップ側の補正量を探す時に使う。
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
// ---- 読み込みとミップ生成 ----
// 画像を読み、ミップ列まで作ってCPU側の画素で返す。GPU資源はここでは作らない。
// pathが空なら白（法線なら真上向き）の1x1を返す。roleで形式と平均の取り方を変える。
// cutoffが正なら、切り抜きの被覆率がミップでも保たれるようalphaを補正する。
// 所有は戻り値のAssetTexture。WICのComPtrは関数内だけで、画素はコピー済みなので戻る時に解放してよい。
// 失敗時（WICの失敗・寸法の上限超え）は例外。部分的な結果は返さない。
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
    // 入力は8ビットなので、同じ変換式を256通りだけ計算して全ミップで共有する。
    static const auto linearColor = [] {
        std::array<float, 256> table{};
        for (size_t i = 0; i < table.size(); ++i)
            table[i] = DecodeSrgbChannel(static_cast<float>(i) / 255.f);
        return table;
    }();
    // 葉の画像には透明なすき間がある。縮小しても葉が消えないよう、元の見える面積の割合を覚える。
    const float coverage = cutoff > 0 ? AlphaCoverage(result.mips.front(), cutoff) : 0;
    // ここからミップ生成。sourceはresult.mips末尾への参照なので、nextを作り終えるまで
    // push_backしない。再確保で参照が無効になるため。
    while (result.mips.back().width > 1 || result.mips.back().height > 1)
    {
        const auto &source = result.mips.back();
        // 遠くの木には小さい画像を使う。細長い画像で片方が先に1になっても、0にはしない。
        const UINT halfWidth = std::max(1u, source.width / 2);
        const UINT halfHeight = std::max(1u, source.height / 2);
        TextureMip next{halfWidth, halfHeight, {}};
        next.pixels.resize(static_cast<size_t>(next.width) * next.height * 4);
        for (UINT y = 0; y < next.height; ++y)
            for (UINT x = 0; x < next.width; ++x)
            {

                // 隣り合う縦2×横2の点を一つにまとめる。幅か高さが1なら、同じ端の点をもう一度読む。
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
                            // 色は光の強さに、表面の向きは正負のある値に戻してから平均する。透明度はそのまま使う。
                            float value = source.pixels[sourceByteOffset + c] / 255.f;
                            if (c < 3 && role == TextureRole::Albedo)
                                value = linearColor[source.pixels[sourceByteOffset + c]];
                            if (c < 3 && role == TextureRole::Normal)
                                value = value * 2 - 1;
                            average[c] += value * .25f;
                        }
                    }
                if (role == TextureRole::Normal)
                {

                    // 法線は平均すると長さが縮むので、単位ベクトルへ戻してから格納する。
                    // ほぼ真上を向いていたら真上向きに倒す。
                    // 向きの違う矢印を平均すると短くなる。光の計算に使う前に、長さを1に戻す。
                    const float normalX = average[0];
                    const float normalY = average[1];
                    const float normalZ = average[2];
                    const float lengthSquared = normalX * normalX + normalY * normalY + normalZ * normalZ;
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

            // 葉が少なく見えたら透明度の値を増やす。候補の範囲を毎回半分にして倍率を探す。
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
