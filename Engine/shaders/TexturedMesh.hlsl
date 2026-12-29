cbuffer FrameConstants : register(b0)
{
    float4 TextureTint;
    float4 LightDirection;
    float4 LightColorIntensity;
    float4 CameraPosition;
    float4x4 InverseViewProjection;
    float4 BackgroundDebug;
    float4 PointPositionRange;
    float4 PointColorIntensity;
    float4 SpotPositionRange;
    float4 SpotDirectionOuterCone;
    float4 SpotColorIntensity;
    float4 SpotInnerCone;
    float4x4 DirectionalViewProjection[3];
    float4x4 SpotViewProjection;
    float4 CameraForward;
    float4 CascadeFar;
    float4 ShadowSettings;  
    float4 PointNearFar;
    float4x4 ReflectionViewProjection;
    float4 ReflectionSettings;  
    float4 SceneTimeWind;  
    float4 EnvironmentSh[9];
    float4 EnvironmentSettings;  
    float4 ReflectionPlane;  
    float4 RiverTerrain;  
};

cbuffer DrawConstants : register(b1)
{
    float4x4 DrawWorld;
    float4x4 DrawWorldViewProjection;
    float4x4 DrawPreviousWorldViewProjection;
    float4x4 DrawWorldNormal;
    float4 DrawBaseColor;
    float4 DrawMaterial;
    float4 DrawSurface;  
    float4 ImpostorCenterRadius;
    float4 ImpostorView;  
    float4 ImpostorUvBounds;
    float4 ImpostorAtlas;
    float4 ImpostorRight;
    float4 ImpostorUp;
};

Texture2D BaseColorTexture : register(t0);
SamplerState LinearWrapSampler : register(s0);
Texture2D GBase : register(t1);
Texture2D GNormal : register(t2);
Texture2D GMaterial : register(t3);
Texture2D GDepth : register(t5);
Texture2DArray<float> DirectionalShadow : register(t6);
Texture2D<float> SpotShadow : register(t7);
TextureCube<float> PointShadow : register(t8);
Texture2D PlanarReflection : register(t9);
Texture2D MaterialNormal : register(t11);
Texture2D MaterialOrm : register(t12);
Texture2D EnvironmentRadiance : register(t13);
Texture2D EnvironmentBrdf : register(t14);
Texture2D RiverbedAlbedo : register(t15);
Texture2D RiverbedNormal : register(t16);
Texture2D RiverbedOrm : register(t17);
SamplerComparisonState ShadowSampler : register(s1);
SamplerState ReflectionSampler : register(s2);

struct VertexInput
{
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float2 UV : TEXCOORD0;
    float4 Material : MATERIAL0;
    float4 BaseColor : COLOR0;
};



struct PackedTreeInput
{
    float3 Position : POSITION;
    float3 Normal : NORMAL;
    float2 UV : TEXCOORD0;
    float4 BaseColor : COLOR0;
};

VertexInput UnpackPackedTreeInput(PackedTreeInput input)
{
    VertexInput output;
    output.Position = input.Position;
    output.Normal = input.Normal;
    output.UV = input.UV;
    output.Material = float4(1, 0, 1, 0);
    output.BaseColor = input.BaseColor;
    return output;
}

struct PixelInput
{
    float4 Position : SV_POSITION;
    float ReflectionClip : SV_ClipDistance0;
    float3 WorldPosition : POSITION0;
    float3 Normal : NORMAL0;
    float2 UV : TEXCOORD0;
    float4 Material : TEXCOORD1;
    float4 CurrentClip : TEXCOORD2;
    float4 PreviousClip : TEXCOORD3;
    float4 BaseColor : TEXCOORD4;
};

float3 BreezePosition(VertexInput input, float time)
{
    if ((DrawSurface.x < 4.5f || DrawSurface.x > 5.5f) && (DrawSurface.x < 7.5f || DrawSurface.x>8.5f)) return input.Position;

    float3 worldPosition=mul(float4(input.Position,1),DrawWorld).xyz;
    float phase = time * 0.85f + worldPosition.x * 0.27f + worldPosition.z * 0.19f;
    float amplitude=DrawSurface.x>7.5f?0.035f:0.14f;
    float sway = sin(phase) * amplitude * input.BaseColor.a;
    return input.Position + float3(sway * SceneTimeWind.z, cos(phase * 1.7f) * 0.016f * input.BaseColor.a,
        sway * SceneTimeWind.w);
}


PixelInput TransformVertex(VertexInput input, bool movesInWind)
{
    PixelInput output;
    const float3 position = movesInWind ? BreezePosition(input, SceneTimeWind.x) : input.Position;
    float4 worldPosition = mul(float4(position, 1.0f), DrawWorld);
    output.Position = mul(float4(position, 1.0f), DrawWorldViewProjection);


    output.ReflectionClip = ReflectionSettings.y > 0.5f ? dot(worldPosition, ReflectionPlane) - 0.001f : 1.0f;
    output.WorldPosition = worldPosition.xyz;
    output.Normal = normalize(mul(float4(input.Normal, 0.0f), DrawWorldNormal).xyz);

    output.UV = input.UV * ((DrawSurface.x>3.5f&&DrawSurface.x<4.5f)?float2(1,1):DrawSurface.yz);
    output.Material = input.Material;
    output.CurrentClip = output.Position;
    output.PreviousClip = output.Position;

    [branch]
    if (ReflectionSettings.y < 0.5f)
    {
        const float3 previousPosition = movesInWind ? BreezePosition(input, SceneTimeWind.y) : position;
        output.PreviousClip = mul(float4(previousPosition, 1.0f), DrawPreviousWorldViewProjection);
    }
    output.BaseColor = input.BaseColor * DrawBaseColor;
    return output;
}

PixelInput VSMain(VertexInput input)
{
    return TransformVertex(input, true);
}

PixelInput VSStaticTree(VertexInput input)
{


    return TransformVertex(input, false);
}

PixelInput VSPackedTree(PackedTreeInput input)
{
    return VSMain(UnpackPackedTreeInput(input));
}

PixelInput VSStaticPackedTree(PackedTreeInput input)
{
    return VSStaticTree(UnpackPackedTreeInput(input));
}

struct ShadowInput { float4 Position : SV_POSITION; float2 UV : TEXCOORD0; };


float4 OpaqueTreeShadowVS(float3 position : POSITION) : SV_POSITION
{
    return mul(float4(position, 1), DrawWorldViewProjection);
}
ShadowInput ShadowVS(VertexInput input)
{

    ShadowInput output;
    output.Position=mul(float4(BreezePosition(input, SceneTimeWind.x), 1), DrawWorldViewProjection);
    output.UV=input.UV*DrawSurface.yz;
    return output;
}

ShadowInput PackedTreeShadowVS(PackedTreeInput input)
{
    return ShadowVS(UnpackPackedTreeInput(input));
}
void ShadowPS(ShadowInput input)
{
    if(DrawSurface.x>7.5f&&DrawSurface.x<8.5f) clip(BaseColorTexture.Sample(LinearWrapSampler,input.UV).a-DrawBaseColor.a);
}

float DirectionalCascadeVisibility(float3 worldPosition, uint cascade)
{
    float4 projected = mul(float4(worldPosition, 1), DirectionalViewProjection[cascade]);
    float3 ndc = projected.xyz / projected.w;
    float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv < 0) || any(uv > 1) || ndc.z < 0 || ndc.z > 1) return 1;
    float visibility = 0;

    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            visibility += DirectionalShadow.SampleCmpLevelZero(ShadowSampler,
                float3(uv + float2(x, y) * ShadowSettings.x, cascade), ndc.z - ShadowSettings.w);
    return visibility / 9.0f;
}

float DirectionalVisibility(float3 worldPosition)
{
    [branch] if (ShadowSettings.z < 0.5f) return 1;
    float3 shadowCamera = CameraPosition.xyz;
    float3 shadowForward = CameraForward.xyz;

    if (ReflectionSettings.y > 0.5f)
    {
        shadowCamera -= 2 * dot(float4(shadowCamera, 1), ReflectionPlane) * ReflectionPlane.xyz;
        shadowForward = reflect(shadowForward, ReflectionPlane.xyz);
    }
    float viewDepth = dot(worldPosition - shadowCamera, shadowForward);
    if (viewDepth <= 0 || viewDepth > CascadeFar.z) return 1;
    uint cascade = viewDepth > CascadeFar.y ? 2 : (viewDepth > CascadeFar.x ? 1 : 0);
    float visibility = DirectionalCascadeVisibility(worldPosition, cascade);
    if (cascade < 2)
    {
        float blendStart = CascadeFar[cascade] * 0.9f;
        [branch] if (viewDepth > blendStart)
        {

            float overlapDepth = CascadeFar[cascade] - blendStart;
            float blend = saturate((viewDepth - blendStart) / overlapDepth);
            float nextVisibility = DirectionalCascadeVisibility(worldPosition, cascade + 1);
            visibility = lerp(visibility, nextVisibility, blend);
        }
    }
    return visibility;
}

float SpotVisibility(float3 worldPosition)
{
    [branch] if (ShadowSettings.z < 0.5f) return 1;
    float4 projected = mul(float4(worldPosition, 1), SpotViewProjection);
    if (projected.w <= 0) return 1;
    float3 ndc = projected.xyz / projected.w;
    float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv < 0) || any(uv > 1) || ndc.z < 0 || ndc.z > 1) return 1;
    float visibility = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
            visibility += SpotShadow.SampleCmpLevelZero(ShadowSampler,
                uv + float2(x, y) * ShadowSettings.x, ndc.z - ShadowSettings.w);
    return visibility / 9.0f;
}

float PointVisibility(float3 worldPosition)
{
    [branch] if (ShadowSettings.z < 0.5f) return 1;
    float3 lightToReceiver = worldPosition - PointPositionRange.xyz;

    float faceDepth = max(abs(lightToReceiver.x), max(abs(lightToReceiver.y), abs(lightToReceiver.z)));
    float nearPlane = PointNearFar.x;
    float farPlane = PointNearFar.y;
    if (faceDepth <= nearPlane || faceDepth >= farPlane) return 1;
    float comparisonDepth = farPlane / (farPlane - nearPlane) -
        farPlane * nearPlane / ((farPlane - nearPlane) * faceDepth);
    return PointShadow.SampleCmpLevelZero(ShadowSampler, lightToReceiver, comparisonDepth - ShadowSettings.w);
}

float DistributionGGX(float nDotH, float roughness)
{
    float alpha = roughness * roughness;
    float alphaSquared = alpha * alpha;
    float denominatorTerm = nDotH * nDotH * (alphaSquared - 1.0f) + 1.0f;
    return alphaSquared / max(3.14159265f * denominatorTerm * denominatorTerm, 0.0001f);
}

float GeometrySchlickGGX(float nDotV, float roughness)
{
    float k = (roughness + 1.0f) * (roughness + 1.0f) / 8.0f;
    return nDotV / max(nDotV * (1.0f - k) + k, 0.0001f);
}

float3 FresnelSchlick(float cosTheta, float3 f0)
{
    return f0 + (1.0f - f0) * pow(1.0f - saturate(cosTheta), 5.0f);
}

float IceInternalCosine(float3 direction)
{


    float mu = saturate(abs(direction.y));
    return sqrt(1-(1-mu*mu)/(1.31f*1.31f));
}

float3 IceBodyTransmission(float3 viewDirection, float3 lightDirection, float powder)
{




    float distance = .038f * (rcp(IceInternalCosine(viewDirection)) + rcp(IceInternalCosine(lightDirection)));
    float3 transmission = exp(-float3(1.6f,.45f,.18f)*distance);

    return lerp(transmission,1,powder);
}



float3 EvaluatePbrLight(float3 baseColor, float roughness, float metallic, float3 normal,
    float3 viewDirection, float3 lightDirection, float3 radiance, float dielectricF0,
    bool ice, float powder, out float3 surfaceLight)
{

    float3 halfVector = viewDirection + lightDirection;
    halfVector *= rsqrt(max(dot(halfVector, halfVector), 0.000001f));
    float nDotL = saturate(dot(normal, lightDirection));
    float nDotV = max(saturate(dot(normal, viewDirection)), 0.001f);
    float nDotH = saturate(dot(normal, halfVector));
    float hDotV = saturate(dot(halfVector, viewDirection));
    float3 f0 = lerp(dielectricF0.xxx, baseColor, metallic);
    float3 fresnel = FresnelSchlick(hDotV, f0);
    float distribution = DistributionGGX(nDotH, roughness);
    float geometry = GeometrySchlickGGX(nDotV, roughness) * GeometrySchlickGGX(nDotL, roughness);
    float3 specular = distribution * geometry * fresnel / max(4.0f * nDotV * nDotL, 0.001f);
    float3 diffuse = (1.0f - fresnel) * (1.0f - metallic) * baseColor / 3.14159265f;
    surfaceLight = specular * radiance * nDotL;
    float3 bodyLight = diffuse * radiance * nDotL;
    if(ice) bodyLight *= IceBodyTransmission(viewDirection,lightDirection,powder);
    return bodyLight;
}

float DistanceAttenuation(float distanceToLight, float range)
{

    float normalizedDistance = distanceToLight / max(range, 0.001f);
    float window = saturate(1.0f - pow(normalizedDistance, 4.0f));
    return window * window / max(distanceToLight * distanceToLight, 1.0f);
}

struct GBufferOutput
{
    float4 BaseEmissive : SV_TARGET0;
    float4 Normal : SV_TARGET1;
    float4 Material : SV_TARGET2;
    float2 Velocity : SV_TARGET3;
};

void ImpostorBasis(out float3 right, out float3 up, out float3 toward)
{
    toward=ImpostorView.xyz;
    right=ImpostorRight.xyz;
    up=ImpostorUp.xyz;
}

struct ImpostorPixelInput
{


    noperspective centroid float4 Position:SV_POSITION;
    float2 UV:TEXCOORD0;
};
ImpostorPixelInput VSImpostor(VertexInput input)
{
    input.UV=lerp(ImpostorUvBounds.xy,ImpostorUvBounds.zw,input.UV);
    float3 right,up,toward;
    ImpostorBasis(right,up,toward);


    float scale=ImpostorView.w>0?max(.01f,1-ImpostorCenterRadius.w/ImpostorView.w):1;
    float3 p=ImpostorCenterRadius.xyz+ImpostorCenterRadius.w*
        ((right*(input.UV.x*2-1)+up*(1-input.UV.y*2))*scale+toward);
    ImpostorPixelInput output;
    output.Position=mul(float4(p,1),DrawWorldViewProjection);
    output.UV=input.UV;
    return output;
}

struct ImpostorSample { float3 color; float alpha; float3 normal; float depth; float ao; float roughness; float leaf; };
ImpostorSample ReadImpostor(float2 uv,bool depthOnly, uint viewCount)
{



    float a0=ImpostorAtlas.x,e0=ImpostorAtlas.y,fa=ImpostorAtlas.z,fe=ImpostorAtlas.w;
    ImpostorSample result=(ImpostorSample)0;
    float2 coordinates[3];
    float weights[3];


    [unroll]for(uint vertex=0;vertex<viewCount;++vertex)
    {
        float2 offset;
        float weight;
        if(fa+fe<=1) {
            offset=vertex==0?float2(0,0):vertex==1?float2(1,0):float2(0,1);
            weight=vertex==0?1-fa-fe:vertex==1?fa:fe;
        }else {
            offset=vertex==0?float2(1,1):vertex==1?float2(0,1):float2(1,0);
            weight=vertex==0?fa+fe-1:vertex==1?1-fa:1-fe;
        }
        float2 tile=float2(fmod(a0+offset.x,8),e0+offset.y);

        float2 coordinate=(clamp(uv,.00098f,.99902f)+tile)/float2(8,5);
        if(depthOnly) {



            float4 data=MaterialOrm.Sample(LinearWrapSampler,coordinate);
            result.depth+=(data.a>1e-6f?dot(data.rg,float2(65280.f,255.f))/65535.f:.5f)*weight;
            continue;
        }
        float4 color=BaseColorTexture.Sample(LinearWrapSampler,coordinate);
        result.alpha+=color.a*weight;
        coordinates[vertex] = coordinate;
        weights[vertex] = weight * color.a;
        result.color += color.rgb * weights[vertex];
    }
    if (depthOnly) return result;

    // 葉の隙間はここで確定する。残った画素だけ法線や材質を読み込む。
    clip(result.alpha - DrawBaseColor.a);
    [unroll] for (uint view = 0; view < viewCount; ++view)
    {
        float2 coordinate = coordinates[view];
        float weight = weights[view];
        float4 packedNormal=MaterialNormal.Sample(LinearWrapSampler,coordinate);
        float3 normal=packedNormal.xyz*2-1;
        float4 data=MaterialOrm.Sample(LinearWrapSampler,coordinate);

        result.normal+=normal*weight;
        result.depth+=dot(data.rg,float2(65280.f,255.f))/65535.f*weight;
        result.ao+=data.b*weight;
        result.roughness+=data.a*weight;
        result.leaf+=packedNormal.a*weight;
    }

    float inverseAlpha=rcp(max(result.alpha,1e-6f));
    result.color*=inverseAlpha;
    result.normal=normalize(result.normal+float3(0,1e-8f,0));
    result.depth=result.alpha>1e-6f?result.depth*inverseAlpha:.5f;
    result.ao*=inverseAlpha;
    result.roughness*=inverseAlpha;
    result.leaf*=inverseAlpha;
    return result;
}

float3 ImpostorPosition(float2 uv,float depth)
{
    float3 right,up,toward;
    ImpostorBasis(right,up,toward);
    return ImpostorCenterRadius.xyz+ImpostorCenterRadius.w*
        (right*(uv.x*2-1)+up*(1-uv.y*2)+toward*(depth*2-1));
}

struct ImpostorOutput
{
    float4 BaseEmissive:SV_TARGET0;
    float4 Normal:SV_TARGET1;
    float4 Material:SV_TARGET2;
    float2 Velocity:SV_TARGET3;
    float Depth:SV_DepthGreaterEqual;
};
ImpostorOutput ShadeImpostor(ImpostorPixelInput input, uint viewCount)
{
    ImpostorSample sample=ReadImpostor(input.UV,true,viewCount);


    float2 sourceUv=input.UV;
    [unroll]for(uint step=0;step<1;++step)
    {
        float scale=1-(sample.depth*2-1)*ImpostorCenterRadius.w/max(ImpostorView.w,1e-3f);
        sourceUv=.5f+(input.UV-.5f)*scale;
        sample=ReadImpostor(sourceUv,false,viewCount);
    }

    float3 local=ImpostorPosition(sourceUv,sample.depth);
    float4 world=mul(float4(local,1),DrawWorld);
    if(ReflectionSettings.y>.5f)clip(dot(world,ReflectionPlane)-.001f);
    float4 current=mul(float4(local,1),DrawWorldViewProjection);
    ImpostorOutput output;
    output.BaseEmissive=float4(sample.color*TextureTint.rgb,0);
    output.Normal=float4(normalize(mul(float4(sample.normal,0),DrawWorldNormal).xyz),0);
    output.Material=float4(sample.roughness,0,sample.ao,(sample.leaf>.5f?8.f:7.f)/255.f);
    output.Velocity = 0;
    [branch]
    if (ReflectionSettings.y < 0.5f)
    {
        const float4 previous = mul(float4(local, 1), DrawPreviousWorldViewProjection);
        if (previous.w > 1e-4f)
        {
            const float2 clipDifference = current.xy / current.w - previous.xy / previous.w;
            const float2 uvDifference = clipDifference * float2(.5f, -.5f);
            output.Velocity = clamp(uvDifference, -.2f, .2f);
        }
    }


    output.Depth=max(input.Position.z,saturate(current.z/current.w));
    return output;
}

ImpostorOutput ImpostorGBuffer(ImpostorPixelInput input)
{
    return ShadeImpostor(input, 3);
}

// 仰角の補間率が0なら、3枚目は必ず重み0。水平の2枚だけで同じ色と深度を得る。
ImpostorOutput LevelImpostorGBuffer(ImpostorPixelInput input)
{
    return ShadeImpostor(input, 2);
}

float ImpostorShadow(ImpostorPixelInput input):SV_DepthGreaterEqual
{


    float az=fmod(round(ImpostorAtlas.x+ImpostorAtlas.z),8);
    float el=round(ImpostorAtlas.y+ImpostorAtlas.w);
    float2 coordinate=(clamp(input.UV,.00098f,.99902f)+float2(az,el))/float2(8,5);
    clip(BaseColorTexture.Sample(LinearWrapSampler,coordinate).a-DrawBaseColor.a);
    float depth=dot(MaterialOrm.Sample(LinearWrapSampler,coordinate).rg,float2(65280.f,255.f))/65535.f;
    float4 clipPosition=mul(float4(ImpostorPosition(input.UV,depth),1),DrawWorldViewProjection);
    return max(input.Position.z,saturate(clipPosition.z/clipPosition.w+.00015f));
}

float IceScratch(float2 metres)
{

    const float cellsPerMetre = 0.65f;
    float2 cell = floor(metres * cellsPerMetre);
    float scratch = 0;
    [unroll] for (int y = -1; y <= 1; ++y) [unroll] for (int x = -1; x <= 1; ++x)
    {
        float2 neighbour = cell + float2(x,y);
        float3 random = frac(sin(float3(dot(neighbour,float2(127.1f,311.7f)),
            dot(neighbour,float2(269.5f,183.3f)),dot(neighbour,float2(419.2f,371.9f))))*43758.5453f);
        float2 centre = (neighbour + 0.2f + random.xy*0.6f) / cellsPerMetre;
        float angle = random.z*2.8f - 1.4f;
        float2 axis = float2(cos(angle),sin(angle));
        float2 delta = metres-centre;
        float sideDistance = abs(dot(delta,float2(-axis.y,axis.x)));
        float length = 0.14f+random.x*0.45f;
        float width = 0.0008f+random.y*0.002f;
        float aa = max(fwidth(sideDistance),0.0003f);
        float stroke = (1-smoothstep(width,width+aa,sideDistance)) *
            (1-smoothstep(length*0.75f,length,abs(dot(delta,axis))));
        scratch = max(scratch,stroke*(0.35f+random.z*0.5f));
    }
    return scratch;
}

float ForestGroundNoise(float2 position)
{
    float2 cell=floor(position), blend=frac(position);
    blend=blend*blend*(3-2*blend);
    float4 values=frac(sin(float4(dot(cell,float2(127.1f,311.7f)),
        dot(cell+float2(1,0),float2(127.1f,311.7f)),dot(cell+float2(0,1),float2(127.1f,311.7f)),
        dot(cell+1,float2(127.1f,311.7f))))*43758.5453f);
    return lerp(lerp(values.x,values.y,blend.x),lerp(values.z,values.w,blend.x),blend.y);
}

float FilteredTrailNoise(float2 position)
{


    float footprint=max(fwidth(position.x),fwidth(position.y));
    return lerp(ForestGroundNoise(position),.5f,smoothstep(.35f,1.25f,footprint));
}

GBufferOutput ShadeSurface(PixelInput input, bool allowClip, float4 surface)
{

    if (allowClip && ReflectionSettings.y > 0.5f) clip(dot(float4(input.WorldPosition,1),ReflectionPlane)-0.001f);
    GBufferOutput output;
    float4 material = surface.w > 0.5f ? float4(input.Material.xyz, input.Material.w + DrawMaterial.w) : DrawMaterial;
    float3 baseColor = input.BaseColor.rgb * TextureTint.rgb;
    float3 normal = normalize(input.Normal);
    bool trail=surface.x>3.5f&&surface.x<4.5f;
    bool scannedIce=surface.x>8.5f&&surface.x<9.5f;
    bool riverTerrain=surface.x>9.5f&&surface.x<10.5f;
    bool scannedTrail=trail&&surface.y>.5f;
    float icePowder = 0;
    if(trail&&!scannedTrail)
    {

        baseColor*=float3(.68f,.82f,.90f);
        material.x=.10f;
    }
    float2 materialUv=scannedTrail?(input.WorldPosition.xz+float2(12,21))/4:input.UV;
    if((surface.x>6.5f&&surface.x<8.5f)||scannedIce||scannedTrail||riverTerrain)
    {
        if(scannedTrail)material.xyz=float3(1,0,1);
        float4 albedo=BaseColorTexture.Sample(LinearWrapSampler,materialUv);
        if(allowClip && surface.x>7.5f&&surface.x<8.5f) clip(albedo.a-DrawBaseColor.a);
        float3 orm=MaterialOrm.Sample(LinearWrapSampler,materialUv).gbr;
        float3 mapped=MaterialNormal.Sample(LinearWrapSampler,materialUv).xyz*2-1;
        if(riverTerrain)
        {


            float height=input.WorldPosition.y-RiverTerrain.x;
            float variation=(ForestGroundNoise(input.WorldPosition.xz*1.3f)-.5f)*.055f;
            float gravel=1-smoothstep(RiverTerrain.y,RiverTerrain.z,height+variation);
            float wet=1-smoothstep(.015f,RiverTerrain.w,height);
            albedo.rgb=lerp(albedo.rgb*lerp(1,.64f,wet),
                RiverbedAlbedo.Sample(LinearWrapSampler,materialUv).rgb*float3(.57f,.62f,.60f),gravel);
            orm=lerp(orm*float3(lerp(1,.72f,wet),1,1),
                RiverbedOrm.Sample(LinearWrapSampler,materialUv).gbr*float3(.65f,1,1),gravel);
            mapped=normalize(lerp(mapped,RiverbedNormal.Sample(LinearWrapSampler,materialUv).xyz*2-1,gravel));
        }
        baseColor*=albedo.rgb;  
        material.xyz*=orm;
        float3 dp1=ddx(input.WorldPosition),dp2=ddy(input.WorldPosition);
        float2 duv1=ddx(materialUv),duv2=ddy(materialUv);
        float determinant=duv1.x*duv2.y-duv1.y*duv2.x;
        if(abs(determinant)>1e-8f)
        {
            float3 tangent=(dp1*duv2.y-dp2*duv1.y)/determinant;
            float3 bitangent=(-dp1*duv2.x+dp2*duv1.x)/determinant;
            tangent=normalize(tangent-normal*dot(tangent,normal));
            bitangent=normalize(bitangent-normal*dot(bitangent,normal));
            normal=normalize(tangent*mapped.x+bitangent*mapped.y+normal*mapped.z);
        }
    }
    if (surface.x > 0.5f && surface.x < 1.5f)
        baseColor *= pow(BaseColorTexture.Sample(LinearWrapSampler, input.UV).rgb, 2.2f);
    if ((surface.x > 1.5f && surface.x < 2.5f)||scannedIce||trail)
    {


        baseColor *= .52f;
        float2 iceUv = input.WorldPosition.xz;
        float scratch = IceScratch(iceUv);
        material.x = lerp(material.x, 0.36f, scratch * 0.7f);
        baseColor *= 0.90f + scratch * 0.10f;


        if(!scannedIce&&!scannedTrail)normal=normalize(normal+float3(sin(iceUv.x*38),0,cos(iceUv.y*31))*.012f);
    }
    if(trail)
    {
        float pressure=saturate(input.Material.w);
        material.w=0;  
        float section=input.UV.x*2-1;
        float footprint=max(fwidth(section),.01f);
        float left=section-footprint*.5f,right=section+footprint*.5f;



        float worldPhase=dot(input.WorldPosition.xz,float2(.37f,.61f));
        float cutNoise=FilteredTrailNoise(float2(input.UV.y*.75f,worldPhase*.3f+7));
        float leftNoise=FilteredTrailNoise(float2(input.UV.y*1.4f,worldPhase+19));
        float rightNoise=FilteredTrailNoise(float2(input.UV.y*1.1f+11,worldPhase+43));
        float cutWidth=.10f*lerp(.8f,1.2f,cutNoise);


        float edgeFade=1-smoothstep(.65f,1,abs(section));


        float positiveCut=max(0,min(right,cutWidth)-max(left,0))/footprint*edgeFade;
        float negativeCut=max(0,min(right,0)-max(left,-cutWidth))/footprint*edgeFade;
        float groove=positiveCut+negativeCut;
        float leftCenter=lerp(.25f,.31f,leftNoise),rightCenter=lerp(.25f,.31f,rightNoise);
        float bankWidth=sqrt(.11f*.11f+footprint*footprint/6);
        float leftBank=exp(-pow((section+leftCenter)/bankWidth,2))*.11f/bankWidth;
        float rightBank=exp(-pow((section-rightCenter)/bankWidth,2))*.11f/bankWidth;
        leftBank*=smoothstep(.28f,.80f,leftNoise)*edgeFade;
        rightBank*=smoothstep(.28f,.80f,rightNoise)*edgeFade;
        float freshness=saturate(input.BaseColor.a);


        float clumps=FilteredTrailNoise(float2(input.UV.y*45,section*5));
        float powder=saturate((leftBank+rightBank)*(.26f+.40f*freshness+.45f*pressure)*
            smoothstep(.25f,.75f,clumps));
        icePowder=powder;
        baseColor=lerp(baseColor,float3(.70f,.73f,.75f),powder*.45f);


        material.x=lerp(lerp(material.x,.065f,groove),.68f,powder);
        material.y=0;


        float3 dp1=ddx(input.WorldPosition),dp2=ddy(input.WorldPosition);
        float2 duv1=ddx(input.UV),duv2=ddy(input.UV);
        float determinant=duv1.x*duv2.y-duv1.y*duv2.x;
        if(abs(determinant)>1e-8f)
        {
            float3 across=normalize((dp1*duv2.y-dp2*duv1.y)/determinant);
            float cutSlope=(positiveCut-negativeCut)*(.09f+.03f*freshness+.13f*pressure)*
                lerp(.8f,1.2f,cutNoise);
            float bankSlope=(leftBank*(section+leftCenter)+rightBank*(section-rightCenter))*.13f;
            normal=normalize(normal-across*(cutSlope+bankSlope));
        }
    }
    float surfaceId = scannedIce?2:surface.x;
    if (surface.x > 4.5f && surface.x < 5.5f)
    {
        bool leaf = input.BaseColor.a > 0.5f;
        surfaceId = leaf ? 5 : 6;
        if (!leaf)
        {
            float3 p = input.WorldPosition;
            float barkPhase = p.x*71+p.z*53+sin(p.y*4)*2;
            float grain = sin(barkPhase) * sin(p.y*13+p.x*7) * (1-smoothstep(0.5f,3.0f,fwidth(barkPhase)));
            float groundGrain = (ForestGroundNoise(p.xz*1.8f)-0.5f)*2;
            groundGrain += (ForestGroundNoise(p.xz*8)-0.5f)*(1-saturate(length(fwidth(p.xz))*8))*0.3f;
            baseColor *= 0.88f + (abs(normal.y) > 0.7f ? groundGrain : grain)*0.18f;
            material.x = saturate(material.x+grain*0.05f);
        }
        else
        {
            float vein = exp(-abs(input.UV.x-0.5f)*45);
            baseColor *= 1-vein*0.16f;
        }
    }
    output.BaseEmissive = float4(baseColor, material.w);


    output.Normal = float4(normal, icePowder);

    output.Material = float4(material.xyz, surfaceId / 255.0f);

    output.Velocity = 0.0f;
    if (ReflectionSettings.y < 0.5f && input.CurrentClip.w > 0.0001f && input.PreviousClip.w > 0.0001f)
        output.Velocity = clamp((input.CurrentClip.xy / input.CurrentClip.w -
            input.PreviousClip.xy / input.PreviousClip.w) * float2(0.5f, -0.5f), -0.2f, 0.2f);
    return output;
}

GBufferOutput GBufferMain(PixelInput input)
{
    return ShadeSurface(input, true, DrawSurface);
}

// 手前の地面や幹で隠れた画素は、質感を計算する前に除く。
// 葉の透過判定と反射面の切り抜きには通常の GBufferMain を使う。
[earlydepthstencil]
GBufferOutput OpaqueForestPS(PixelInput input)
{
    return ShadeSurface(input, false, DrawSurface);
}

// 葉の描画に使う種別は固定なので、氷や地面の処理はコンパイル時に除外できる。
GBufferOutput FoliagePS(PixelInput input)
{
    return ShadeSurface(input, true, float4(8, 1, 1, 0));
}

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

float2 EnvironmentUv(float3 direction)
{
    return float2(atan2(direction.x,direction.z)/(2*3.14159265f)+0.5f,
        clamp(acos(clamp(direction.y,-1,1))/3.14159265f,0.002f,0.998f));
}
float3 EnvironmentDiffuse(float3 n)
{

    return max(0,EnvironmentSh[0].rgb*0.282095f+EnvironmentSh[1].rgb*(0.488603f*n.y)+
        EnvironmentSh[2].rgb*(0.488603f*n.z)+EnvironmentSh[3].rgb*(0.488603f*n.x)+
        EnvironmentSh[4].rgb*(1.092548f*n.x*n.y)+EnvironmentSh[5].rgb*(1.092548f*n.y*n.z)+
        EnvironmentSh[6].rgb*(0.315392f*(3*n.z*n.z-1))+EnvironmentSh[7].rgb*(1.092548f*n.x*n.z)+
        EnvironmentSh[8].rgb*(0.546274f*(n.x*n.x-n.y*n.y)));
}
float ContactAmbientOcclusion(float2 uv,float3 position,float3 normal,uint width,uint height)
{
    float distance=dot(position-CameraPosition.xyz,CameraForward.xyz);
    float radius=clamp(height*.45f/max(distance,.2f),2,48);
    float occlusion=0;


    [unroll]for(uint sampleIndex=0;sampleIndex<12;++sampleIndex)
    {
        float angle=sampleIndex*2.39996323f;
        float scale=sqrt((sampleIndex+.5f)/12);
        float2 offset=float2(cos(angle),sin(angle))*radius*scale/float2(width,height);
        float2 sampleUv=uv+offset;
        if(any(sampleUv<=0)||any(sampleUv>=1))continue;
        float depth=GDepth.Load(int3(uint2(sampleUv*float2(width,height)),0)).r;
        if(depth>=1)continue;
        float4 projected=mul(float4(sampleUv*float2(2,-2)+float2(-1,1),depth,1),InverseViewProjection);
        float3 delta=projected.xyz/projected.w-position;
        float lengthSquared=dot(delta,delta);
        float heightAbove=dot(normal,delta);
        occlusion+=saturate((heightAbove-.025f)/max(sqrt(lengthSquared),.01f))*
            (1-smoothstep(.25f,1.4f,lengthSquared));
    }
    return saturate(1-occlusion*.16f);
}
float4 LightingPS(FullScreenInput input) : SV_TARGET
{
    uint width, height;
    GDepth.GetDimensions(width, height);
    if(ReflectionSettings.y>.5f) {width=(uint)round(rcp(ReflectionSettings.z));height=(uint)round(rcp(ReflectionSettings.w));}
    int2 pixel = int2(input.UV * float2(width, height));
    float depth = GDepth.Load(int3(pixel, 0)).r;
    if (depth >= 1.0f) return float4(BackgroundDebug.rgb, 1);
    float4 base = GBase.Load(int3(pixel, 0));
    float3 baseColor = base.rgb;
    float4 packedMaterial = GMaterial.Load(int3(pixel, 0));
    float3 material = packedMaterial.xyz;
    uint surface = (uint)round(packedMaterial.w * 255.0f);
    float roughness = clamp(material.x, 0.045f, 1.0f);
    float metallic = saturate(material.y);
    float ambientOcclusion = saturate(material.z);
    float emissive = max(base.a, 0.0f);

    float2 clipXY = input.UV * float2(2, -2) + float2(-1, 1);
    float4 position = mul(float4(clipXY, depth, 1), InverseViewProjection);
    float3 worldPosition = position.xyz / position.w;

    float4 packedNormal = GNormal.Load(int3(pixel, 0));
    float3 normal = normalize(packedNormal.xyz);
    float3 viewDirection = normalize(CameraPosition.xyz - worldPosition);
    float3 lightDirection = normalize(-LightDirection.xyz);

    bool ice=surface==2||surface==4;
    float powder=ice?saturate(packedNormal.w):0;
    float dielectricF0=ice?lerp(.018f,.04f,powder):.04f;
    float directionalVisibility = DirectionalVisibility(worldPosition);
    float3 surfaceLight;
    float3 directLight = EvaluatePbrLight(baseColor, roughness, metallic, normal, viewDirection,
        lightDirection, LightColorIntensity.rgb * LightColorIntensity.w * directionalVisibility,dielectricF0,
        ice,powder,surfaceLight);


    [branch] if (PointColorIntensity.w > 0)
    {
        float3 pointVector = PointPositionRange.xyz - worldPosition;
        float pointDistance = length(pointVector);
        float3 pointSurface;
        directLight += EvaluatePbrLight(baseColor, roughness, metallic, normal, viewDirection,
            pointVector / max(pointDistance, 0.0001f), PointColorIntensity.rgb * PointColorIntensity.w *
            DistanceAttenuation(pointDistance, PointPositionRange.w) * PointVisibility(worldPosition),dielectricF0,
            ice,powder,pointSurface);
        surfaceLight+=pointSurface;
    }
    [branch] if (SpotColorIntensity.w > 0)
    {
        float3 spotVector = SpotPositionRange.xyz - worldPosition;
        float spotDistance = length(spotVector);
        float3 spotToLight = spotVector / max(spotDistance, 0.0001f);
        float cone = smoothstep(SpotDirectionOuterCone.w, SpotInnerCone.x,
            dot(-spotToLight, SpotDirectionOuterCone.xyz));
        float3 spotSurface;
        directLight += EvaluatePbrLight(baseColor, roughness, metallic, normal, viewDirection,
            spotToLight, SpotColorIntensity.rgb * SpotColorIntensity.w * cone *
            DistanceAttenuation(spotDistance, SpotPositionRange.w) * SpotVisibility(worldPosition),dielectricF0,
            ice,powder,spotSurface);
        surfaceLight+=spotSurface;
    }
    float3 ambient = baseColor * 0.18f * ambientOcclusion;
    if(ice) ambient=baseColor*lerp(.055f,.18f,powder)*ambientOcclusion*
        IceBodyTransmission(viewDirection,float3(0,1,0),powder);
    if(EnvironmentSettings.x>0.5f)
    {
        float nDotV=saturate(dot(normal,viewDirection));
        float3 f0=lerp(dielectricF0,baseColor,metallic);
        float3 fresnel=FresnelSchlick(nDotV,f0);
        float2 brdf=EnvironmentBrdf.SampleLevel(ReflectionSampler,float2(nDotV,roughness),0).rg;
        float3 radiance=EnvironmentRadiance.SampleLevel(LinearWrapSampler,EnvironmentUv(reflect(-viewDirection,normal)),roughness*EnvironmentSettings.y).rgb;
        float3 environmentBody=(1-fresnel)*(1-metallic)*baseColor*EnvironmentDiffuse(normal)/3.14159265f;
        float3 environmentSurface=radiance*(f0*brdf.x+brdf.y);
        if(ice)
        {
            ambient=environmentBody*IceBodyTransmission(viewDirection,float3(0,1,0),powder)*
                ambientOcclusion*EnvironmentSettings.z;
            surfaceLight+=environmentSurface*ambientOcclusion*EnvironmentSettings.z;
        }
        else ambient=(environmentBody+environmentSurface)*ambientOcclusion*EnvironmentSettings.z;
    }
    if(EnvironmentSettings.w>0.5f) ambient*=ContactAmbientOcclusion(input.UV,worldPosition,normal,width,height);
    float3 linearColor = directLight + ambient + surfaceLight + baseColor * emissive;
    float iceFresnel=dielectricF0+(1-dielectricF0)*pow(1-saturate(dot(normal,viewDirection)),5);
    if(ice)
    {



        linearColor=(directLight+ambient)*(1-iceFresnel)+surfaceLight+baseColor*emissive;
    }
    if (surface == 5 || surface == 8)
    {

        float transmission = pow(saturate(dot(-normal,lightDirection)),2)*0.12f;
        linearColor += baseColor * LightColorIntensity.rgb * LightColorIntensity.w * transmission * directionalVisibility;
    }
    if (ReflectionSettings.x > 0.5f && (surface == 2 || surface == 4))
    {
        float4 reflectionClip = mul(float4(worldPosition, 1), ReflectionViewProjection);
        float2 reflectionUv = reflectionClip.xy / max(reflectionClip.w, 0.0001f) * float2(0.5f,-0.5f) + 0.5f;
        reflectionUv += normal.xz * 0.008f;


        if (reflectionClip.w > 0 && all(reflectionUv >= 0) && all(reflectionUv <= 1))
        {


            float2 radius = ReflectionSettings.zw * (0.5f + roughness*roughness*12.0f);
            float3 reflected = PlanarReflection.SampleLevel(ReflectionSampler,reflectionUv,0).rgb * 0.4f;
            reflected += PlanarReflection.SampleLevel(ReflectionSampler,reflectionUv+float2(radius.x,0),0).rgb * 0.15f;
            reflected += PlanarReflection.SampleLevel(ReflectionSampler,reflectionUv-float2(radius.x,0),0).rgb * 0.15f;
            reflected += PlanarReflection.SampleLevel(ReflectionSampler,reflectionUv+float2(0,radius.y),0).rgb * 0.15f;
            reflected += PlanarReflection.SampleLevel(ReflectionSampler,reflectionUv-float2(0,radius.y),0).rgb * 0.15f;
            float edge = saturate(min(min(reflectionUv.x,1-reflectionUv.x),min(reflectionUv.y,1-reflectionUv.y))*30.0f);
            float reflectionWeight = iceFresnel*(1-roughness*0.7f)*edge*(1-powder)*(1-powder);
            linearColor += reflected*reflectionWeight;
        }
    }

    if (BackgroundDebug.w > 0.5f)
    {
        if (input.UV.x < 0.5f) return float4(pow(baseColor, 1.0f / 2.2f), 1);
        if (input.UV.y < 0.5f) return float4(normal * 0.5f + 0.5f, 1);
        return float4(material, 1);
    }
    return float4(linearColor, 1);
}
