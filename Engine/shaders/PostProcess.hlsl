
cbuffer PostConstants : register(b0)
{
    float4 Sampling;  
    float4 Grading;   
    float4 Lens;      
    float4 Options;   
    float4 ColorTint;
    float4 CloudEntry;
};

Texture2D<float4> SourceColor : register(t0);
Texture2D<float4> AuxiliaryColor : register(t1);
Texture2D<float> DepthTexture : register(t2);
Texture2D<float2> VelocityTexture : register(t3);
Texture2D<float4> OverlayAtlas : register(t4);
SamplerState LinearClampSampler : register(s0);

struct FullScreenInput
{
    float4 Position : SV_POSITION;
    float2 UV : TEXCOORD0;
};

FullScreenInput VSFullScreen(uint id : SV_VertexID)
{
    FullScreenInput output;

    output.UV = float2((id << 1) & 2, id & 2);
    output.Position = float4(output.UV * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

float3 SourceAt(float2 uv)
{
    return SourceColor.SampleLevel(LinearClampSampler, uv, 0).rgb;
}

float ViewDepth(float2 uv)
{
    uint width, height;
    DepthTexture.GetDimensions(width, height);
    int2 pixel = clamp(int2(uv * float2(width, height)), int2(0, 0), int2(width - 1, height - 1));

    float depth = DepthTexture.Load(int3(pixel, 0));
    float nearClip = max(Lens.z, 0.0001f);
    float farClip = max(Lens.w, nearClip + 0.0001f);
    if (depth >= 1.0f) return farClip;

    float clipRange = farClip - nearClip;
    float projectedDepth = saturate(depth) * clipRange;
    return nearClip * farClip / max(farClip - projectedDepth, 0.0001f);
}

bool SimilarDepth(float referenceDepth, float sampleDepth)
{

    return abs(referenceDepth - sampleDepth) <= max(referenceDepth, Lens.z) * 0.05f;
}

float4 MotionPS(FullScreenInput input) : SV_TARGET
{
    float3 center = SourceAt(input.UV);
    if (Options.y <= 0.0f || Options.w > 0.0f) return float4(center, 1);

    float2 velocity = VelocityTexture.SampleLevel(LinearClampSampler, input.UV, 0) * Options.y;
    if (dot(velocity, velocity) < 0.00000001f) return float4(center, 1);
    float centerDepth = ViewDepth(input.UV);
    float3 color = center;
    float count = 1.0f;

    [unroll] for (int i = 0; i < 7; ++i)
    {
        float distanceAlongMotion = (float(i) + 0.5f) / 7.0f - 0.5f;
        float2 uv = input.UV + velocity * distanceAlongMotion;
        if (SimilarDepth(centerDepth, ViewDepth(uv)))
        {
            color += SourceAt(uv);
            count += 1.0f;
        }
    }
    return float4(color / count, 1);
}

float4 DofPS(FullScreenInput input) : SV_TARGET
{
    float3 center = SourceAt(input.UV);
    if (Options.z <= 0.0f || Options.w > 0.0f) return float4(center, 1);
    float depth = ViewDepth(input.UV);

    float focusDistance = max(Lens.x, Lens.z);
    float focusError = abs(depth - focusDistance);
    float radius = focusError / max(depth, 0.0001f);
    radius *= Options.z / max(Lens.y, 1.0f);


    radius = clamp(radius, 0.0f, min(Options.z, 8.0f));
    if (radius < 0.25f) return float4(center, 1);
    float3 color = center;
    float count = 1.0f;
    float sigma = max(radius * 0.4f, 0.5f);

    [unroll] for (int i = -8; i <= 8; ++i)
    {
        if (i == 0) continue;
        float weight = exp(-0.5f * float(i * i) / (sigma * sigma));


        [branch] if(weight<.00001f)continue;
        float2 offset = Sampling.zw * float(i) * Sampling.xy;
        float2 uv = input.UV + offset;
        if (SimilarDepth(depth, ViewDepth(uv)))
        {
            color += SourceAt(uv) * weight;
            count += weight;
        }
    }

    return float4(color / count, 1);
}

float3 DownsampleColor(float2 uv)
{
    float2 offset = Sampling.xy * 0.5f;
    return (SourceAt(uv + float2(-offset.x, -offset.y)) +
        SourceAt(uv + float2(offset.x, -offset.y)) +
        SourceAt(uv + float2(-offset.x, offset.y)) +
        SourceAt(uv + float2(offset.x, offset.y))) * 0.25f;
}

float4 ExtractPS(FullScreenInput input) : SV_TARGET
{
    float3 color = DownsampleColor(input.UV);
    float brightness = dot(color, float3(0.2126f, 0.7152f, 0.0722f));

    float contribution = max(brightness - max(Options.x, 0.0f), 0.0f) / max(brightness, 0.0001f);
    return float4(color * contribution, 1);
}

float4 DownsamplePS(FullScreenInput input) : SV_TARGET
{
    return float4(DownsampleColor(input.UV), 1);
}

float4 BlurPS(FullScreenInput input) : SV_TARGET
{

    float2 offset = Sampling.xy * Sampling.zw;
    float3 color = SourceAt(input.UV) * 0.22702703f;
    color += (SourceAt(input.UV + offset) + SourceAt(input.UV - offset)) * 0.19459459f;
    color += (SourceAt(input.UV + offset * 2) + SourceAt(input.UV - offset * 2)) * 0.12162162f;
    color += (SourceAt(input.UV + offset * 3) + SourceAt(input.UV - offset * 3)) * 0.05405405f;
    color += (SourceAt(input.UV + offset * 4) + SourceAt(input.UV - offset * 4)) * 0.01621622f;
    return float4(color, 1);
}

float4 UpsamplePS(FullScreenInput input) : SV_TARGET
{
    float3 color = 0.0f;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            float weight = (x == 0 ? 2.0f : 1.0f) * (y == 0 ? 2.0f : 1.0f);
            color += SourceAt(input.UV + float2(x, y) * Sampling.xy) * weight;
        }
    }
    color /= 16.0f;

    return float4((color + AuxiliaryColor.SampleLevel(LinearClampSampler, input.UV, 0).rgb) * 0.5f, 1);
}

float3 ToneMapAces(float3 hdrColor)
{

    float3 color = max(hdrColor, 0.0f);
    float3 response = color * (2.51f * color + 0.03f);
    float3 compression = color * (2.43f * color + 0.59f) + 0.14f;
    return saturate(response / compression);
}

float4 CompositePS(FullScreenInput input) : SV_TARGET
{
    float3 color = SourceAt(input.UV);

    if (Options.w > 0.0f) return float4(color, 1);


    float2 pixel=Sampling.xy;
    float3 nw=SourceAt(input.UV+pixel*float2(-1,-1)), ne=SourceAt(input.UV+pixel*float2(1,-1));
    float3 sw=SourceAt(input.UV+pixel*float2(-1,1)), se=SourceAt(input.UV+pixel*float2(1,1));
    const float3 weights=float3(.2126f,.7152f,.0722f);
    float m=dot(ToneMapAces(color),weights),a=dot(ToneMapAces(nw),weights),b=dot(ToneMapAces(ne),weights);
    float c=dot(ToneMapAces(sw),weights),d=dot(ToneMapAces(se),weights);
    float minimum=min(m,min(min(a,b),min(c,d))),maximum=max(m,max(max(a,b),max(c,d)));
    if(maximum-minimum>max(.035f,maximum*.125f))
    {
        float2 direction=float2(-((a+b)-(c+d)),(a+c)-(b+d));
        float reduction=max((a+b+c+d)*.03125f,.0078125f);
        direction=clamp(direction/(min(abs(direction.x),abs(direction.y))+reduction),-8,8)*pixel;
        float3 narrow=.5f*(SourceAt(input.UV+direction*(-1.f/6))+SourceAt(input.UV+direction*(1.f/6)));
        float3 wide=narrow*.5f+.25f*(SourceAt(input.UV-direction*.5f)+SourceAt(input.UV+direction*.5f));
        float luminance=dot(ToneMapAces(wide),weights);
        color=luminance<minimum||luminance>maximum?narrow:wide;
    }
    color += AuxiliaryColor.SampleLevel(LinearClampSampler, input.UV, 0).rgb * max(Grading.y, 0.0f);
    color *= exp2(Grading.x);
    color *= max(ColorTint.rgb, 0.0f);
    float luminance = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    color = lerp(luminance.xxx, color, max(Grading.z, 0.0f));
    float edge = smoothstep(0.3f, 1.2f, length((input.UV - 0.5f) * 2.0f));
    color *= 1.0f - saturate(Grading.w) * edge;
    color = ToneMapAces(color);

    color = lerp(color,1.0f,saturate(ColorTint.w));

    float3 displayColor = pow(color, 1.0f / 2.2f) * (1.0f - saturate(Sampling.z));
    // 上昇に合わせて霧の濃淡が下へ流れる。境界では同じ霧だけが見える。
    [branch] if (CloudEntry.y > 0)
    {
        float2 p = input.UV * float2(6, 4) - float2(.24f, .8f) * CloudEntry.x;
        float folds = sin(p.x + sin(p.y)) * cos(p.y + sin(1.7f * p.x));
        float haze = saturate(.5f + .3f * folds + .2f * sin(2.3f * p.y + folds));
        float3 mist = lerp(float3(.57f,.63f,.68f), float3(.79f,.82f,.84f), haze);
        float opacity = CloudEntry.y + (haze - .5f) * CloudEntry.y * (1.f - CloudEntry.y);
        displayColor = lerp(displayColor, mist, opacity * (1.f - saturate(Sampling.z)));
    }
    if (Sampling.w > 0)
    {

        const float canvasAspect = 16.0f / 9.0f;
        float outputAspect = Sampling.y / Sampling.x;
        float2 fit = min(1.0f, float2(canvasAspect / outputAspect, outputAspect / canvasAspect));
        float2 canvas = (input.UV - 0.5f) / fit + 0.5f;
        if (all(canvas >= 0) && all(canvas <= 1))
        {

            const float4 overlay = OverlayAtlas.SampleLevel(LinearClampSampler, canvas, 0) * saturate(Sampling.w);
            displayColor = displayColor * (1.0f - overlay.a) + overlay.rgb;
        }
    }
    return float4(displayColor, 1);
}
