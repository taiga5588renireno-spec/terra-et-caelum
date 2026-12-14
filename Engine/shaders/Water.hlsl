
cbuffer WaterConstants : register(b0)
{
    float4x4 ViewProjection;
    float4x4 PreviousViewProjection;
    float4x4 InverseViewProjection;
    float4x4 ReflectionViewProjection;
    float4x4 DirectionalViewProjection[3];
    float4 CameraPositionTime;
    float4 CameraRight;
    float4 CameraUp;
    float4 LightDirectionIntensity;
    float4 LightColorEnvironmentIntensity;
    float4 CascadeFar;
    float4 Viewport;
    float4 SurfaceSettings;  
    float4 ShadowSettings;  
    float4 ResourceSettings;  
    float4 OpticalSettings;  
    float4 AbsorptionNormal;  
    float4 ScatteringFoam;  
    float4 NormalSettings;  
    float4 SecondarySettings;  
    float4 FlowObstacles[4];  
    float4 FlowSettings;  
    float4 WakeSettings;  
    float4 ReflectionViewportScale;  
};

Texture2D<float4> OpaqueColor : register(t0);
Texture2D<float> OpaqueDepth : register(t1);
Texture2D<float4> PlanarReflection : register(t2);
Texture2D<float4> EnvironmentRadiance : register(t3);
Texture2DArray<float> DirectionalShadow : register(t4);
Texture2D<float4> RiverNormal : register(t5);
SamplerState LinearClampSampler : register(s0);
SamplerState LinearWrapSampler : register(s1);
SamplerComparisonState ShadowSampler : register(s2);

static const float Pi = 3.14159265f;

struct WaterInput
{
    float3 Position : POSITION;
};

struct WaterVertex
{
    float4 Position : SV_POSITION;
    float3 WorldPosition : TEXCOORD0;
    float4 CurrentClip : TEXCOORD1;
    float4 PreviousClip : TEXCOORD2;
};

WaterVertex WaterVS(WaterInput input)
{
    WaterVertex output;
    output.WorldPosition = float3(input.Position.x, SurfaceSettings.x, input.Position.z);
    output.CurrentClip = mul(float4(output.WorldPosition, 1), ViewProjection);
    output.PreviousClip = mul(float4(output.WorldPosition, 1), PreviousViewProjection);
    output.Position = output.CurrentClip;
    return output;
}

float3 ReconstructWorld(float2 uv, float depth)
{
    float4 world = mul(float4(uv * float2(2, -2) + float2(-1, 1), depth, 1), InverseViewProjection);
    return world.xyz / max(world.w, 0.000001f);
}

float DepthAt(float2 uv)
{
    int2 pixel = clamp(int2(uv * Viewport.xy), int2(0, 0), int2(Viewport.xy) - 1);
    return OpaqueDepth.Load(int3(pixel, 0));
}

float Hash(float2 position)
{
    float3 p = frac(float3(position.xyx) * 0.1031f);
    p += dot(p, p.yzx + 33.33f);
    return frac((p.x + p.y) * p.z);
}

float Noise(float2 position)
{
    float2 cell = floor(position);
    float2 blend = frac(position);
    blend = blend * blend * (3 - 2 * blend);
    return lerp(lerp(Hash(cell), Hash(cell + float2(1, 0)), blend.x),
        lerp(Hash(cell + float2(0, 1)), Hash(cell + 1), blend.x), blend.y);
}

float2 CreekCoordinates(float2 position)
{


    float centre = 1.4f * sin(0.11f * position.y + 0.25f) + 0.5f * sin(0.27f * position.y);

    return float2(position.x - centre, position.y);
}

float2 NormalSlopes(float3 encoded)
{



    float3 normal = encoded * 2 - 1;
    return -normal.xy / max(normal.z, 0.25f);
}

struct RiverFlowState
{
    float2 coordinates;
    float4 jacobian;  
    float centreDerivative;
    float wake;
};

RiverFlowState EvaluateRiverFlow(float2 position)
{
    float2 stream = CreekCoordinates(position);
    RiverFlowState result;
    result.coordinates = stream;
    result.jacobian = float4(1, 0, 0, 1);
    result.centreDerivative = 0.154f * cos(0.11f * position.y + 0.25f) + 0.135f * cos(0.27f * position.y);
    result.wake = 0;

    [unroll] for (uint index = 0; index < 4; ++index)
    {
        if (index >= (uint)FlowSettings.w) break;
        if (((uint)SecondarySettings.w & (1u << index)) == 0) continue;
        float4 obstacle = FlowObstacles[index];
        float2 radii = max(obstacle.zw, 0.1f);
        float2 delta = stream - obstacle.xy;
        float2 inverseRadiiSquared = 1 / (radii * radii);
        float squared = dot(delta * delta, inverseRadiiSquared);
        [branch] if (squared < FlowSettings.z)
        {
            float blend = saturate((squared - FlowSettings.y) / (FlowSettings.z - FlowSettings.y));
            float weight = 1 - blend * blend * (3 - 2 * blend);
            float derivativeWeight = -6 * blend * (1 - blend) / (FlowSettings.z - FlowSettings.y);
            float inverseDenominator = 1 / (1 + squared);
            float factor = FlowSettings.x * weight * inverseDenominator;
            float derivative = FlowSettings.x * (derivativeWeight * inverseDenominator -
                weight * inverseDenominator * inverseDenominator);
            float2 gradient = derivative * 2 * delta * inverseRadiiSquared;
            result.coordinates += float2(-delta.x, delta.y) * factor;
            result.jacobian += float4(-factor - delta.x * gradient.x, -delta.x * gradient.y,
                delta.y * gradient.x, factor + delta.y * gradient.y);
        }
        float downstream = delta.y - radii.y;
        float length = WakeSettings.z * radii.y;
        [branch] if (downstream > 0 && downstream < length)
        {
            float width = radii.x * (0.7f + WakeSettings.w * downstream / radii.y);
            float ribbon = 1 - smoothstep(0.4f, 1, abs(delta.x) / width);
            float envelope = smoothstep(0, 0.5f * radii.y, downstream) *
                (1 - smoothstep(0.6f * length, length, downstream));
            result.wake = max(result.wake, ribbon * envelope);
        }
    }
    return result;
}

float3 WaterNormal(RiverFlowState flow)
{
    float2 stream = flow.coordinates;
    float travel = CameraPositionTime.w * ResourceSettings.w;
    float2 slopes;
    [branch] if (AbsorptionNormal.w > 0.5f)
    {
        float2 primaryUv = (stream - float2(0, travel)) * NormalSettings.x;
        float2 secondaryUv = (stream - float2(0, travel * SecondarySettings.z)) *
            (NormalSettings.x * NormalSettings.z) + SecondarySettings.xy;



        float2 primary = NormalSlopes(RiverNormal.Sample(LinearWrapSampler, primaryUv).rgb);
        float2 secondary = NormalSlopes(RiverNormal.Sample(LinearWrapSampler, secondaryUv).rgb);
        slopes = (primary + secondary * NormalSettings.w) * NormalSettings.y;
    }
    else
    {


        float2 carrier = stream - float2(0, travel);
        float first = dot(carrier, float2(3.1f, 6.7f));
        float second = dot(stream - float2(0, travel * SecondarySettings.z), float2(-6.2f, 11.3f));
        slopes = (cos(first) * float2(3.1f, 6.7f) * 0.004f +
            cos(second) * float2(-6.2f, 11.3f) * 0.0018f) * NormalSettings.y;
    }
    if (ReflectionViewportScale.z > 0.5f)
    {


        float2 carrier = stream - float2(0, travel);
        float crossStream = carrier.x;
        float alongStream = carrier.y * NormalSettings.x;
        float phase = 6.2831853f * alongStream;
        float crest = sin(3 * phase + 1.1f * sin(crossStream * 2.3f + phase));
        float ripple = sin(7 * phase - 2.1f * crossStream + .6f * sin(phase));
        float current = (1 - smoothstep(.65f, 1.7f, abs(stream.x)));
        float resolved = 1 - smoothstep(.08f, .27f, fwidth(alongStream));
        slopes.y += (.024f * crest + .011f * ripple) * current * resolved;
    }


    slopes = float2(dot(slopes, flow.jacobian.xz), dot(slopes, flow.jacobian.yw));
    slopes *= 1 + WakeSettings.x * flow.wake;
    return normalize(float3(-slopes.x, 1, flow.centreDerivative * slopes.x - slopes.y));
}

float FlowingFoam(RiverFlowState flow, float column)
{
    float2 stream = flow.coordinates;
    float2 carrier = stream - float2(0, CameraPositionTime.w * ResourceSettings.w);


    float2 detailUv = carrier * float2(4.5f, 0.65f) + 31.9f;
    float detail = Noise(detailUv);
    float thresholdWidth = max(fwidth(detail) * 0.65f, 0.015f);
    float shape = smoothstep(0.68f - thresholdWidth, 0.82f + thresholdWidth, detail);
    float patches = smoothstep(0.55f, 0.78f, Noise(carrier * float2(0.45f, 0.28f) - 17.3f));
    float pixelSize = max(length(ddx(detailUv)), length(ddy(detailUv)));
    float resolved = 1 - smoothstep(0.28f, 0.65f, pixelSize);
    float wet = smoothstep(0.003f, 0.018f, column);
    float shore = 1 - smoothstep(0.035f, 0.085f, column);
    float channel = smoothstep(0.04f, 0.10f, column) *
        (1 - smoothstep(0.28f, 0.45f, column)) *
        (1 - smoothstep(1.4f, 2.4f, abs(stream.x)));
    float shoreCoverage = max(shore, channel * 0.15f) * clamp(ScatteringFoam.w, 0, 0.06f);
    float wakeCoverage = flow.wake * (1 - smoothstep(0.22f, 0.40f, column)) * clamp(WakeSettings.y, 0, 0.02f);
    return shape * patches * resolved * wet * max(shoreCoverage, wakeCoverage);
}

float2 EnvironmentUv(float3 direction)
{
    return float2(atan2(direction.x, direction.z) / (2 * Pi) + 0.5f,
        clamp(acos(clamp(direction.y, -1, 1)) / Pi, 0.002f, 0.998f));
}

float3 ReflectionRadiance(float3 world, float3 normal, float3 viewDirection, float roughness)
{
    float3 direction = reflect(-viewDirection, normal);
    float3 environment = 0;
    if (ResourceSettings.x > 0.5f)
        environment = EnvironmentRadiance.SampleLevel(LinearWrapSampler, EnvironmentUv(direction),
            roughness * SurfaceSettings.y).rgb * LightColorEnvironmentIntensity.w;
    if (SurfaceSettings.z < 0.5f) return environment;


    float3 displaced = world + float3(normal.x, 0, normal.z) * OpticalSettings.w;
    float4 clip = mul(float4(displaced, 1), ReflectionViewProjection);
    if (clip.w <= 0.0001f) return environment;
    float2 uv = clip.xy / clip.w * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv <= 0) || any(uv >= 1)) return environment;
    float edge = min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y));
    float sceneWeight = smoothstep(0, 0.035f, edge);
    uv*=ReflectionViewportScale.xy;
    float2 low=ResourceSettings.yz*.5f;
    float2 high=ReflectionViewportScale.xy-low;
    float2 filterOffset = ResourceSettings.yz * roughness * 3;
    float3 scene = PlanarReflection.SampleLevel(LinearClampSampler, clamp(uv,low,high), 0).rgb * 0.5f;
    scene += PlanarReflection.SampleLevel(LinearClampSampler, clamp(uv + filterOffset,low,high), 0).rgb * 0.25f;
    scene += PlanarReflection.SampleLevel(LinearClampSampler, clamp(uv - filterOffset,low,high), 0).rgb * 0.25f;
    return lerp(environment, scene, sceneWeight);
}

float ShadowVisibility(float3 world, float3 normal)
{
    if (ShadowSettings.y < 0.5f) return 1;
    float3 cameraForward = normalize(cross(CameraRight.xyz, CameraUp.xyz));
    float distance = dot(world - CameraPositionTime.xyz, cameraForward);
    if (distance <= 0 || distance > CascadeFar.z) return 1;
    uint cascade = distance > CascadeFar.y ? 2 : (distance > CascadeFar.x ? 1 : 0);
    float4 clip = mul(float4(world, 1), DirectionalViewProjection[cascade]);
    float3 ndc = clip.xyz / clip.w;
    float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv < 0) || any(uv > 1) || ndc.z < 0 || ndc.z > 1) return 1;
    float bias = ShadowSettings.z + (1 - saturate(dot(normal, -LightDirectionIntensity.xyz))) * 0.0004f;
    float visibility = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
            visibility += DirectionalShadow.SampleCmpLevelZero(ShadowSampler,
                float3(uv + float2(x, y) * ShadowSettings.x, cascade), ndc.z - bias);
    }
    return visibility / 9;
}

// 水面を真上から見ると川底が、すれすれから見ると対岸の木が見えやすい。
float Fresnel(float cosine)
{
    // 真上では内積が1。1から引いて、横から見るほど大きくなる値にする。

    const float reflectanceAtNormalIncidence = OpticalSettings.y;
    const float grazingAngle = 1.0f - saturate(cosine);
    const float grazingReflectance = pow(grazingAngle, 5);
    return reflectanceAtNormalIncidence + (1.0f - reflectanceAtNormalIncidence) * grazingReflectance;
}

float SunSpecular(float3 normal, float3 viewDirection, float roughness)
{
    float3 lightDirection = -LightDirectionIntensity.xyz;
    float3 halfVector = viewDirection + lightDirection;
    halfVector *= rsqrt(max(dot(halfVector, halfVector), 0.000001f));
    float nDotL = saturate(dot(normal, lightDirection));
    float nDotV = max(saturate(dot(normal, viewDirection)), 0.001f);
    float nDotH = saturate(dot(normal, halfVector));
    float alpha = roughness * roughness;
    float alphaSquared = alpha * alpha;
    const float normalHalfAngleSquared = nDotH * nDotH;
    const float distributionTerm = normalHalfAngleSquared * (alphaSquared - 1.0f) + 1.0f;
    const float distributionDenominator = max(Pi * distributionTerm * distributionTerm, 0.00000001f);
    const float distribution = alphaSquared / distributionDenominator;

    float visibilityV = nDotL * sqrt(nDotV * nDotV * (1 - alphaSquared) + alphaSquared);
    float visibilityL = nDotV * sqrt(nDotL * nDotL * (1 - alphaSquared) + alphaSquared);
    float geometryVisibility = 0.5f / max(visibilityV + visibilityL, 0.00001f);
    const float viewReflectance = Fresnel(dot(halfVector, viewDirection));
    const float specular = distribution * geometryVisibility * viewReflectance;
    return specular * nDotL;
}

struct WaterOutput
{
    float4 Color : SV_TARGET0;
    float2 Velocity : SV_TARGET1;
};

WaterOutput WaterPS(WaterVertex input)
{
    WaterOutput output;
    float2 uv = input.Position.xy * Viewport.zw;
    float depth = DepthAt(uv);
    float3 opaqueWorld = ReconstructWorld(uv, depth);
    RiverFlowState flow = EvaluateRiverFlow(input.WorldPosition.xz);
    float3 normal = WaterNormal(flow);
    float3 viewDirection = normalize(CameraPositionTime.xyz - input.WorldPosition);
    float3 incident = -viewDirection;
    float3 underwaterDirection = refract(incident, normal, 1.0f / OpticalSettings.x);
    float column = depth < 1 ? max(SurfaceSettings.x - opaqueWorld.y, 0) : 0.14f;
    float2 refractedUv = uv;


    float downwardComponent = max(-underwaterDirection.y, 0.0001f);
    float opticalLength = depth < 1 ? min(column / downwardComponent, 8.0f) : 0.14f;



    if (SurfaceSettings.w > 0.5f && column > 0 && underwaterDirection.y < -0.0001f)
    {
        float rayLength = min(column / -underwaterDirection.y, 8.0f);
        float3 candidate = input.WorldPosition + underwaterDirection * rayLength;
        float4 candidateClip = mul(float4(candidate, 1), ViewProjection);
        if (candidateClip.w > 0.0001f)
        {
            float2 candidateUv = candidateClip.xy / candidateClip.w * float2(0.5f, -0.5f) + 0.5f;
            if (all(candidateUv > 0) && all(candidateUv < 1))
            {
                float candidateDepth = DepthAt(candidateUv);
                float3 candidateWorld = ReconstructWorld(candidateUv, candidateDepth);
                if (candidateDepth < 1 && candidateWorld.y <= SurfaceSettings.x + 0.01f)
                {
                    refractedUv = candidateUv;
                    opticalLength = min(length(candidateWorld - input.WorldPosition), 8.0f);
                }
            }
        }
    }

    // 水の中を長く通るほど川底の色が弱くなる。赤・緑・青で弱まり方が違う。
    float3 transmission = exp(-AbsorptionNormal.rgb * opticalLength);
    float3 bedRadiance = OpaqueColor.SampleLevel(LinearClampSampler, refractedUv, 0).rgb;
    float visibility = ShadowVisibility(input.WorldPosition, normal);

    float3 scatteringRadiance = ScatteringFoam.rgb *
        (0.28f + 0.18f * LightDirectionIntensity.w * visibility);
    float3 refraction = bedRadiance * transmission + scatteringRadiance * (1 - transmission);
    float derivativeVariance = dot(ddx(normal), ddx(normal)) + dot(ddy(normal), ddy(normal));
    float roughness = clamp(OpticalSettings.z + sqrt(derivativeVariance) * 0.35f, OpticalSettings.z, 0.28f);
    float3 reflection = ReflectionRadiance(input.WorldPosition, normal, viewDirection, roughness);
    float fresnel = Fresnel(dot(normal, viewDirection));
    float3 sun = LightColorEnvironmentIntensity.rgb * LightDirectionIntensity.w * visibility *
        SunSpecular(normal, viewDirection, roughness);

    // 反射が3割なら、残り7割を川底に使う。両方をそのまま足すと水面が明るくなりすぎる。
    float3 transmittedRadiance = refraction * (1 - fresnel);
    float3 reflectedRadiance = reflection * fresnel;
    float3 radiance = transmittedRadiance + reflectedRadiance + sun;

    float foam = FlowingFoam(flow, column);



    float3 foamIrradiance = LightColorEnvironmentIntensity.rgb * LightDirectionIntensity.w *
        visibility * saturate(dot(normal, -LightDirectionIntensity.xyz)) / Pi;
    foamIrradiance += (0.15f + 0.45f * LightColorEnvironmentIntensity.w).xxx;
    float3 foamRadiance = float3(0.83f, 0.87f, 0.84f) * foamIrradiance;
    radiance = lerp(radiance, foamRadiance, foam);
    float shorelineWeight = smoothstep(0.001f, 0.028f, column);
    radiance = lerp(OpaqueColor.SampleLevel(LinearClampSampler, uv, 0).rgb, radiance, shorelineWeight);

    uint debugView = (uint)ShadowSettings.w;
    if (debugView == 1) radiance = reflection;
    else if (debugView == 2) radiance = refraction;
    else if (debugView == 3) radiance = saturate(column / 0.35f).xxx;
    else if (debugView == 4) radiance = normal * 0.5f + 0.5f;
    output.Color = float4(max(radiance, 0), 1);
    output.Velocity = 0;
    if (input.CurrentClip.w > 0.0001f && input.PreviousClip.w > 0.0001f)
        output.Velocity = clamp((input.CurrentClip.xy / input.CurrentClip.w -
            input.PreviousClip.xy / input.PreviousClip.w) * float2(0.5f, -0.5f), -0.2f, 0.2f);
    return output;
}
