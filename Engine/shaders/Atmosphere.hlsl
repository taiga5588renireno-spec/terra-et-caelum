

cbuffer AtmosphereConstants : register(b0)
{
    float4x4 InverseViewProjection;
    float4x4 DirectionalViewProjection[3];
    float4 CameraPositionTime;
    float4 CameraForwardFar;
    float4 LightDirectionIntensity;
    float4 LightColor;
    float4 SkyZenith;
    float4 SkyHorizon;
    float4 FogColorDensity;
    float4 FogSettings;  
    float4 Wind;  
    float4 CascadeFar;
    float4 ShadowSettings;  
    float4 Viewport;  
};
Texture2D<float> SceneDepth : register(t0);
Texture2DArray<float> DirectionalShadow : register(t1);
SamplerComparisonState ShadowSampler : register(s0);

struct FullScreenInput
{
    float4 Position : SV_POSITION;
    float2 UV : TEXCOORD0;
};

FullScreenInput VSFullScreen(uint vertex : SV_VertexID)
{
    FullScreenInput output;
    output.UV = float2((vertex << 1) & 2, vertex & 2);
    output.Position = float4(output.UV * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

float3 WorldPosition(float2 uv, float depth)
{
    float4 position = mul(float4(uv * float2(2, -2) + float2(-1, 1), depth, 1), InverseViewProjection);
    return position.xyz / position.w;
}

float Hash(float3 samplePosition)
{
    samplePosition = frac(samplePosition * 0.1031f);
    samplePosition += dot(samplePosition, samplePosition.yzx + 33.33f);
    return frac((samplePosition.x + samplePosition.y) * samplePosition.z);
}

float ValueNoise(float3 position)
{
    float3 cell = floor(position);
    float3 blend = frac(position);
    blend = blend * blend * (3 - 2 * blend);
    float a = lerp(Hash(cell), Hash(cell + float3(1, 0, 0)), blend.x);
    float b = lerp(Hash(cell + float3(0, 1, 0)), Hash(cell + float3(1, 1, 0)), blend.x);
    float c = lerp(Hash(cell + float3(0, 0, 1)), Hash(cell + float3(1, 0, 1)), blend.x);
    float d = lerp(Hash(cell + float3(0, 1, 1)), Hash(cell + float3(1, 1, 1)), blend.x);
    return lerp(lerp(a, b, blend.y), lerp(c, d, blend.y), blend.z);
}

float ShadowVisibility(float3 position)
{
    if (ShadowSettings.y < 0.5f) return 1;
    float3 shadowCamera = CameraPositionTime.xyz;
    float3 shadowForward = CameraForwardFar.xyz;

    if (Wind.w > 0.5f)
    {
        shadowCamera.y = 2 * Viewport.w - shadowCamera.y;
        shadowForward.y = -shadowForward.y;
    }
    float viewDistance = dot(position - shadowCamera, shadowForward);
    if (viewDistance <= 0 || viewDistance > CascadeFar.z) return 1;
    uint cascade = viewDistance > CascadeFar.y ? 2 : (viewDistance > CascadeFar.x ? 1 : 0);
    float4 projected = mul(float4(position, 1), DirectionalViewProjection[cascade]);
    float3 ndc = projected.xyz / projected.w;
    float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv < 0) || any(uv > 1) || ndc.z < 0 || ndc.z > 1) return 1;

    return DirectionalShadow.SampleCmpLevelZero(ShadowSampler, float3(uv, cascade), ndc.z - ShadowSettings.z);
}

float Phase(float cosine)
{

    const float anisotropy = 0.45f;
    const float anisotropySquared = anisotropy * anisotropy;
    const float angleTerm = max(1 + anisotropySquared - 2 * anisotropy * cosine, 0.01f);
    return (1 - anisotropySquared) / (12.5663706f * pow(angleTerm, 1.5f));
}

float3 SkyRadiance(float3 direction)
{

    float elevation = saturate(direction.y);
    float3 sky = lerp(SkyHorizon.rgb, SkyZenith.rgb, pow(elevation, 0.4f));
    float sunCosine = dot(direction, -LightDirectionIntensity.xyz);
    float halo = pow(saturate(sunCosine), 24) * 0.22f;
    float disk = smoothstep(cos(0.012f), cos(0.007f), sunCosine) * 8.0f;
    sky += LightColor.rgb * LightDirectionIntensity.w * (halo + disk);
    if (SkyZenith.w > 0 && elevation > 0)
    {
        // 平面との交点を使うと、水平線付近でわずかな視線の変化が大きな座標の飛びになる。
        // 視線を半球上で直接サンプリングし、風とカメラの移動分だけ模様を流す。
        float3 drift = float3(.9f, 0, .25f) * CameraPositionTime.w;
        float3 dome = direction + (CameraPositionTime.xyz - drift) / 950.f;
        float3 windSpace = float3(dome.x + .42f * dome.z, dome.y, dome.z - .42f * dome.x);
        float3 base = windSpace * float3(3.4f, 5.1f, 4.2f);
        float broad = ValueNoise(base);
        float detail = ValueNoise(base * 2.7f + broad * 1.4f);
        float wisps = ValueNoise(base * 6.3f + detail);
        float coverage = smoothstep(.4f, .76f, broad * .57f + detail * .3f + wisps * .13f);
        float veil = coverage * SkyZenith.w * smoothstep(.015f, .24f, elevation) * .42f;
        sky = lerp(sky, SkyHorizon.rgb*.68f + LightColor.rgb *
            (.38f + .50f*pow(saturate(sunCosine),4)), veil);
    }

    return lerp(sky, SkyHorizon.rgb * 0.35f, saturate(-direction.y * 4));
}

float4 SkyFogPS(FullScreenInput input) : SV_TARGET
{
    int2 pixel = clamp(int2(input.Position.xy), int2(0, 0), int2(Viewport.xy) - 1);
    float depth = SceneDepth.Load(int3(pixel, 0));
    bool background = depth >= 1;
    float3 endpoint = WorldPosition(input.UV, background ? 1.0f : depth);
    float3 cameraToSurface = endpoint - CameraPositionTime.xyz;
    float fullDistance = max(length(cameraToSurface), 0.0001f);
    float3 direction = cameraToSurface / fullDistance;
    float distance = min(fullDistance, FogSettings.z);
    float3 sky = background && Viewport.z > 0.5f ? SkyRadiance(direction) : 0;
    if (ShadowSettings.w < 0.5f || FogColorDensity.w <= 0)
        return background && Viewport.z > 0.5f ? float4(sky, 1) : 0;



    float startDistance = 0;
    if (Wind.w > 0.5f)
        startDistance = direction.y > 0.00001f ?
            clamp((Viewport.w - CameraPositionTime.y) / direction.y, 0, distance) : distance;

    if (startDistance >= distance)
        return background && Viewport.z > 0.5f ? float4(sky, 1) : 0;
    uint steps = (uint)FogSettings.w;
    float stepLength = (distance - startDistance) / max((float)steps, 1);
    float transmittance = 1;
    float3 scattering = 0;
    float phase = Phase(dot(direction, -LightDirectionIntensity.xyz));
    float3 ambient = FogColorDensity.rgb * 0.42f;
    float3 sun = LightColor.rgb * LightDirectionIntensity.w * phase * 3.0f;
    float3 noiseWind = Wind.xyz * CameraPositionTime.w * 0.12f;

    float jitter = lerp(0.35f, 0.65f, Hash(float3(pixel, 17)));
    [loop] for (uint step = 0; step < steps; ++step)
    {

        float distanceAlongRay = startDistance + (float(step) + jitter) * stepLength;
        float3 position = CameraPositionTime.xyz + direction * distanceAlongRay;
        float3 noisePosition = (position - noiseWind) * 0.22f;
        float variation = lerp(0.55f, 1.25f, ValueNoise(noisePosition));
        float density = FogColorDensity.w * exp(-max(position.y, 0) * FogSettings.x) * variation;
        float stepOpacity = 1 - exp(-density * stepLength);
        float visibility = ShadowVisibility(position);

        scattering += transmittance * stepOpacity * (ambient + sun * visibility);
        transmittance *= 1 - stepOpacity;
    }
    if (background && Viewport.z > 0.5f)
        return float4(scattering + sky * transmittance, 1);

    return float4(scattering, 1 - transmittance);
}
