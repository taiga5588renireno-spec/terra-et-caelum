struct LightningSegment {float4 Start;float4 End;};
cbuffer CloudConstants : register(b0)
{
    float4x4 InverseViewProjection, ViewProjection, PreviousViewProjection;
    float4 CameraTime, PreviousCamera, SunDirectionExtinction, SunColorCoverage;
    float4 Layer, WindAndClearing, PreviousWind, Resolution;
    float4 Samples;  
    float4 Temporal;  
    float4 LightningPositionFlash, LightningSettings;
    LightningSegment LightningSegments[64];
    float4 CloudOffset;  
};
Texture2D<float> SceneDepth : register(t0);
Texture3D<float4> ShapeNoise : register(t1);
Texture3D<float4> DetailNoise : register(t2);
Texture2D<float4> RawCloud : register(t3);
Texture2D<float2> RawMetadata : register(t4);
Texture2D<float4> HistoryCloud : register(t5);
Texture2D<float2> HistoryMetadata : register(t6);
SamplerState LinearClamp : register(s0);
SamplerState NoiseWrap : register(s1);
struct Pixel {float4 Position:SV_POSITION;float2 UV:TEXCOORD0;};
Pixel VSFullScreen(uint id:SV_VertexID)
{
    Pixel p; p.UV=float2((id<<1)&2,id&2);
    p.Position=float4(p.UV*float2(2,-2)+float2(-1,1),0,1);return p;
}
float3 World(float2 uv,float depth)
{
    float4 p=mul(float4(uv*float2(2,-2)+float2(-1,1),depth,1),InverseViewProjection);
    return p.xyz/p.w;
}
float Density(float3 p,float footprint)
{

    p -= CloudOffset.xyz;
    if(p.y<=Layer.x || p.y>=Layer.y)return 0;
    float storm=Samples.z;
    float clearing=WindAndClearing.w;
    float3 advected=p-WindAndClearing.xyz*CameraTime.w;


    if(p.y>=Temporal.z && (advected.x < -215 || advected.x > 10 ||
        advected.z < 250 || advected.z > 475))return 0;



    float layerHeight=max(Temporal.z-Layer.x,1);
    float altitude=(p.y-Layer.x)/layerHeight;
    float weather=ShapeNoise.SampleLevel(NoiseWrap,float3(advected.x*.004f,.37f,advected.z*.004f),0).r;
    float top=lerp(.62f,1.0f,smoothstep(.25f,.72f,weather));
    float localStorm=0;
    if(storm>0)
    {

        float frontCenter=108.0f+.24f*(advected.x+42.0f)+.38f*(p.y-39.0f)+(weather-.5f)*21.0f;
        localStorm=storm*smoothstep(-8.0f,14.0f,advected.z-frontCenter);
        top=lerp(top,lerp(.75f,1.0f,smoothstep(.22f,.66f,weather)),localStorm);
    }
    float height=smoothstep(0,.13f,altitude)*(1-smoothstep(.30f,top,altitude));
    if(height<=0 && storm<=0 && clearing<=.5f)return 0;
    float3 shapePosition=advected+float3(.38f,0,-.18f)*(p.y-39.0f)*localStorm;
    float3 uv=shapePosition*float3(.013f,.021f,.013f);

    uv.xz += (weather-.5f)*float2(.41f,-.26f);
    float4 shape=ShapeNoise.SampleLevel(NoiseWrap,uv,0);




    shape.a=lerp(shape.a,.45f,smoothstep(1.2f,3.0f,footprint));
    shape.b=lerp(shape.b,.45f,smoothstep(2.4f,6.0f,footprint));
    float billow=shape.g*.40f+shape.r*.25f+shape.b*.25f+shape.a*.10f;
    float localCoverage=SunColorCoverage.w-(storm-localStorm)*.30f+(weather-.47f)*.27f*clearing;
    float threshold=lerp(.60f,.35f,localCoverage)+(1-weather)*.045f;
    float density=saturate((billow-(1-height)*.20f-threshold)/.35f);
    if(density<=0 && storm<=0 && clearing<=0)return 0;
    float detailFrequency=lerp(.12f,.070f,localStorm);
    float4 detailLayers=DetailNoise.SampleLevel(NoiseWrap,shapePosition*detailFrequency,0);
    float detail=lerp(detailLayers.r,.45f,smoothstep(.25f,1.2f,footprint));


    float rimErosion=(1-detail)*.16f + (detailLayers.g-.45f)*.09f*
        (1-smoothstep(.7f,2.4f,footprint));
    // 層の端で密度を急に切ると、視点が雲を抜けた瞬間に水平な境界が見える。
    float edgeFade = smoothstep(0.f, .055f, height);
    float cloud = edgeFade * saturate((density - rimErosion) * 4.4f);
    if(storm>0)
    {


        float envelope=smoothstep(0,.10f,altitude)*(1-smoothstep(.78f,1,altitude));
        float mist=(.003f+.010f*weather+.012f*billow)*envelope*Samples.w;
        mist *= lerp(.52f,1.18f,smoothstep(.32f,.62f,weather));
        float bank=smoothstep(.04f,.54f,density-(1-detail)*.13f);



        // 雨雲の山を層の上昇に合わせて育てる。形成途中の頂上が水平に切れないようにする。
        float3 towerPosition = shapePosition;
        towerPosition.y += (1.f - storm) * 14.f;
        float3 first=(towerPosition-float3(-79,48,126))/float3(24,19,28);
        float3 second=(towerPosition-float3(-18,44,153))/float3(23,14,28);
        float tower=max(1-dot(first,first),1-dot(second,second));


        float pockets=(detailLayers.g-.45f)*(1-smoothstep(1.1f,2.4f,footprint));
        float fray=(detailLayers.b-.45f)*(1-smoothstep(.55f,1.2f,footprint));
        float erosion=(billow-.45f)*.90f+pockets*.48f+fray*.20f;
        float risingBank=smoothstep(.18f,.44f,tower+erosion);


        float3 shoulder=(shapePosition-float3(-59,40.5f,180))/float3(14,8,14);
        float lowBank=smoothstep(.19f,.53f,1-dot(shoulder,shoulder)+erosion);
        float crest = .94f + .06f * smoothstep(.25f, .68f, billow);
        float cap = 1 - smoothstep(crest - .16f, crest, altitude);
        float bankDensity = max(risingBank * .44f, lowBank * .23f);


        float center=-57.0f-.46f*(advected.z-125)+(weather-.5f)*14;
        float opening=1-smoothstep(4,19,abs(advected.x-center));
        float bankWall=max(bank*.45f,bankDensity)*lerp(1,.12f,opening)*cap;
        cloud=lerp(cloud,bankWall+mist*lerp(1,.55f,opening),localStorm);
    }
    if(clearing>0)
    {

        float deckHeight=smoothstep(.13f,.27f,altitude)*(1-smoothstep(.32f,.55f,altitude));
        float deck=smoothstep(.46f,.61f,weather)*deckHeight*(.10f+.10f*shape.g);
        cloud=max(cloud,deck*clearing);
    }


    [branch] if(clearing>.66f)
    {


        float3 bankPosition=float3(advected.x+.56f*advected.z, p.y, advected.z-.38f*advected.x);
        float4 bank=ShapeNoise.SampleLevel(NoiseWrap,bankPosition*float3(.0053f,.020f,.0073f),0);
        float largeBillow=dot(bank.rg,float2(.43f,.57f));
        float wetRegion=smoothstep(.34f,.64f,weather);
        float contour=lerp(largeBillow,billow,.40f);
        float crownHeight=lerp(.49f,.97f,smoothstep(.38f,.72f,contour));
        float crown=smoothstep(.08f,.25f,altitude)*(1-smoothstep(crownHeight-.26f,crownHeight,altitude));
        float edge=(detail-.45f)*.16f+(wetRegion-.5f)*.20f;
        float bankDensity=smoothstep(.43f,.66f,contour+edge)*crown*(.24f+.31f*bank.r);
        float deckHeight=smoothstep(.08f,.22f,altitude)*(1-smoothstep(.34f,.52f,altitude));
        float deck=wetRegion*deckHeight*(.025f+.062f*shape.r);


        float rise=Temporal.w;
        float3 first=(advected-float3(-143,41,312))/float3(38,10,34);
        float3 crownOffset=advected-float3(-145,43+rise*.76f,322);
        crownOffset.y-=(shape.r-.47f)*8;
        float3 upper=crownOffset/float3(18,8+rise*.45f,21);
        float3 flank=(advected-float3(-123,42+rise*.42f,329))/float3(20,11,24);
        float3 farBank=(advected-float3(-43,43+rise*.32f,411))/float3(29,10,36);
        float ridge=max(max(1-dot(first,first),1-dot(upper,upper)),
            max(1-dot(flank,flank),(1-dot(farBank,farBank))*.73f));
        float ridgeEdge=(billow-.47f)*1.57f+(shape.r-.49f)*.41f+(detailLayers.g-.45f)*.38f*
            (1-smoothstep(1.0f,2.6f,footprint));
        float ridgeDensity=smoothstep(.04f,.48f,ridge+ridgeEdge)*.35f
            *(1-smoothstep(Layer.y-4,Layer.y,p.y))*smoothstep(0,6,rise);
        float bankMix=smoothstep(.66f,.93f,clearing);
        cloud=lerp(cloud,max(max(bankDensity,deck),ridgeDensity),bankMix);
    }
    return cloud;
}
float Phase(float cosine,float g)
{
    return (1-g*g)/(12.56637f*pow(max(1+g*g-2*g*cosine,.01f),1.5f));
}
struct VolumeOutput {float4 Color:SV_TARGET0;float2 Metadata:SV_TARGET1;};
VolumeOutput MarchPS(Pixel input)
{
    VolumeOutput result;result.Color=0;result.Metadata=0;
    int2 pixel=clamp(int2(input.UV*Resolution.zw),0,int2(Resolution.zw)-1);
    float depth=SceneDepth.Load(int3(pixel,0));
    float3 endpoint=World(input.UV,depth), ray=normalize(endpoint-CameraTime.xyz);
    float opaqueDistance=depth<1 ? length(endpoint-CameraTime.xyz) : Layer.z;
    result.Metadata.y=opaqueDistance;
    float denominator=abs(ray.y)<.00001f ? (ray.y<0 ? -.00001f : .00001f) : ray.y;
    float2 intersection=(Layer.xy+CloudOffset.y-CameraTime.y)/denominator;

    float begin = max(0, min(intersection.x, intersection.y));
    float distanceLimit = min(Layer.z, opaqueDistance);
    float end = min(distanceLimit, max(intersection.x, intersection.y));
    if(end<=begin)return result;
    uint steps=(uint)Samples.x;
    float span=end-begin;


    float recoveryBudget=smoothstep(.04f,.14f,WindAndClearing.w)*
        (1-smoothstep(.66f,.86f,WindAndClearing.w));
    float shortRay=1-smoothstep(100,220,span);
    steps=(uint)round(steps*(1-.20f*recoveryBudget*shortRay));


    // 画面全体が一斉に前後しないよう、半解像度の画素ごとに開始位置をずらす。
    // 三角波で区間内を往復すると、周期の境目でも奥行きが飛ばない。
    float2 cloudPixel = floor(input.Position.xy);
    float phaseOffset = frac(52.9829189f * frac(dot(cloudPixel, float2(.06711056f, .00583715f))));
    float jitter = abs(2.f * frac(phaseOffset + Layer.w) - 1.f);
    float transmittance=1,weightedDistance=0,totalWeight=0;
    float3 radiance=0;
    float3 sun=-SunDirectionExtinction.xyz;
    float phase=Phase(dot(ray,sun),.55f)*.8f+Phase(dot(ray,sun),-.2f)*.2f;
    float storm=Samples.z;


    float nearFocus=.76f*storm;
    float segmentStart=begin;
    [loop] for(uint i=0;i<steps && transmittance>.015f;++i)
    {
        float viewFraction=(i+1)/(float)steps;
        float stepEnd=begin+span*lerp(viewFraction,viewFraction*viewFraction,nearFocus);
        float stride=stepEnd-segmentStart;
        float distance=segmentStart+jitter*stride;
        segmentStart=stepEnd;
        float3 p=CameraTime.xyz+ray*distance;
        float density=Density(p,stride);
        if(density<.001f)continue;
        float localY=p.y-CloudOffset.y;
        float opticalDepth=0;
        float previousLightDistance=0;
        float lightExit=abs(sun.y)>.01f ?
            (sun.y>0 ? Layer.y-localY : localY-Layer.x)/abs(sun.y) : Layer.z;
        float lightLength=min(80,max(0,lightExit));
        [loop] for(uint lightStep=0;lightStep<(uint)Samples.y;++lightStep)
        {



            float fraction=(lightStep+1)/(float)Samples.y;
            float segmentEnd=lightLength*(pow(2,4*fraction)-1)/15;
            float segmentLength=segmentEnd-previousLightDistance;
            float lightDistance=previousLightDistance+segmentLength*.5f;
            float shadowDensity=Density(p+sun*lightDistance,0);



            if(lightStep==0)shadowDensity=(shadowDensity+density)*.5f;
            opticalDepth+=shadowDensity*segmentLength*SunDirectionExtinction.w;
            previousLightDistance=segmentEnd;
        }
        float sunTransmission=exp(-opticalDepth);
        float opacity=1-exp(-density*SunDirectionExtinction.w*stride);



        float altitude=saturate((localY-Layer.x)/(Temporal.z-Layer.x));
        float3 ambient=lerp(float3(.025f,.045f,.075f),float3(.10f,.15f,.22f),altitude);
        float diffuseTransmission=exp(-opticalDepth*.45f);
        float multiple=.065f*diffuseTransmission+.025f*exp(-opticalDepth*.18f);


        ambient*=lerp(.80f+.20f*diffuseTransmission,.44f+.56f*diffuseTransmission,WindAndClearing.w);
        float warmRim=WindAndClearing.w*smoothstep(.28f,.9f,diffuseTransmission)*altitude;
        ambient+=float3(.052f,.025f,.006f)*warmRim;
        if(storm>0)
        {


            float skylight=lerp(.21f,1.0f,exp(-opticalDepth*.32f));
            float3 overcast=ambient*float3(.66f,.58f,.48f)*skylight;
            ambient=lerp(ambient,overcast,storm);
            multiple*=lerp(1,.58f,storm);
        }
        float powder=1-exp(-density*3);
        float3 light=ambient+SunColorCoverage.rgb*(phase*1.8f*sunTransmission+multiple)*(.60f+.40f*powder);



        float3 lobeUv=(p-CloudOffset.xyz-WindAndClearing.xyz*CameraTime.w)*.047f;
        float nearFace=ShapeNoise.SampleLevel(NoiseWrap,lobeUv,0).g;
        float sunFace=ShapeNoise.SampleLevel(NoiseWrap,lobeUv+sun*.064f,0).g;
        float cavity=saturate((sunFace-nearFace)*3.5f);
        light *= 1-.37f*cavity*(1-smoothstep(2,8,stride));



        if(LightningPositionFlash.w>.001f)
        {
            float3 toStrike=(p-LightningPositionFlash.xyz)*float3(1,1.6f,.85f);
            float distanceSquared=dot(toStrike,toStrike);
            float core=2.7f*exp2(-distanceSquared*.0038f);
            float scatter=.82f*exp2(-distanceSquared*.00115f);
            float3 tint=lerp(float3(.75f,.86f,1.16f),float3(.94f,.31f,1.4f),LightningSettings.z);
            light+=tint*(core+scatter)*LightningPositionFlash.w;
        }
        // 手前の雲を通り抜けた光の割合が transmittance。奥の雲ほど手前に隠れて見えにくい。
        float weight = transmittance * opacity;
        radiance += weight * light;
        weightedDistance += weight * distance;
        totalWeight += weight;
        transmittance *= 1 - opacity;
    }
    // 空まで光が全部通れば透明。通らなかった割合を雲の濃さとして残す。
    result.Color=float4(radiance,1-transmittance);
    result.Metadata.x=totalWeight>.001f ? weightedDistance/totalWeight : 0;
    return result;
}
VolumeOutput TemporalPS(Pixel input)
{
    VolumeOutput result;
    int2 pixel=clamp(int2(input.Position.xy),0,int2(Resolution.xy)-1);
    result.Color=RawCloud.Load(int3(pixel,0));result.Metadata=RawMetadata.Load(int3(pixel,0));
    if(Temporal.x<.5f || result.Metadata.x<=0)return result;
    float3 ray=normalize(World(input.UV,1)-CameraTime.xyz);

    // 前の一枚に同じ雲が映っていた場所を探す。カメラだけを追うと、風で動いた雲に残像が出る。
    float3 advectedPosition = CameraTime.xyz + ray * result.Metadata.x;
    // 今の風で流れた分を引き、前の時刻までに流れた分だけ戻す。
    float3 noisePosition = advectedPosition - WindAndClearing.xyz * CameraTime.w;
    float3 p = noisePosition + PreviousWind.xyz * PreviousCamera.w;
    float4 previousClip=mul(float4(p,1),PreviousViewProjection);
    float2 previousUv=previousClip.xy/max(previousClip.w,.0001f)*float2(.5f,-.5f)+.5f;
    if(previousClip.w<=0 || any(previousUv<=0) || any(previousUv>=1))return result;
    float2 previousMeta=HistoryMetadata.SampleLevel(LinearClamp,previousUv,0);
    float expectedDistance=length(p-PreviousCamera.xyz);
    if(previousMeta.x<=0 || abs(previousMeta.x-expectedDistance)>max(4,expectedDistance*.12f) ||
        abs(previousMeta.y-result.Metadata.y)>max(3,result.Metadata.y*.08f))return result;
    float4 minimum=result.Color,maximum=result.Color;
    [unroll]for(int y=-1;y<=1;++y)[unroll]for(int x=-1;x<=1;++x)
    {
        float4 value=RawCloud.Load(int3(clamp(pixel+int2(x,y),0,int2(Resolution.xy)-1),0));
        minimum=min(minimum,value);maximum=max(maximum,value);
    }
    float4 previous=clamp(HistoryCloud.SampleLevel(LinearClamp,previousUv,0),minimum,maximum);
    result.Color=lerp(result.Color,previous,Temporal.y);
    return result;
}

float4 CompositePS(Pixel input):SV_TARGET
{
    const int2 fullPixel = clamp(int2(input.Position.xy), 0, int2(Resolution.zw) - 1);
    const float depth = SceneDepth.Load(int3(fullPixel, 0));
    const float opaqueDistance = depth < 1.0f ? length(World(input.UV, depth) - CameraTime.xyz) : Layer.z;

    const float depthTolerance = max(1.0f, opaqueDistance * .03f);
    const float2 halfPixel = input.UV * Resolution.xy - .5f;
    const int2 basePixel = int2(floor(halfPixel));
    const float2 fraction = frac(halfPixel);
    float4 weightedColor = 0;
    float weightSum = 0;
    [unroll]
    for (int y = 0; y < 2; ++y)
    {
        const float weightY = y != 0 ? fraction.y : 1.0f - fraction.y;
        [unroll]
        for (int x = 0; x < 2; ++x)
        {
            const int2 pixel = clamp(basePixel + int2(x, y), 0, int2(Resolution.xy) - 1);
            const float sampleDistance = HistoryMetadata.Load(int3(pixel, 0)).y;
            const float depthDifference = abs(sampleDistance - opaqueDistance);
            const float depthWeight = exp(-depthDifference / depthTolerance);
            const float weightX = x != 0 ? fraction.x : 1.0f - fraction.x;
            const float weight = weightX * weightY * depthWeight;
            weightedColor += HistoryCloud.Load(int3(pixel, 0)) * weight;
            weightSum += weight;
        }
    }



    if (weightSum < .00001f) return 0;
    return weightedColor / weightSum;  
}

struct LightningPixel
{
    float4 Position:SV_POSITION;
    float3 WorldPosition:TEXCOORD0;
    float Across:TEXCOORD1;
    nointerpolation float2 RadiusBrightness:TEXCOORD2;
};
LightningPixel LightningVS(uint vertex:SV_VertexID,uint segment:SV_InstanceID)
{
    LightningPixel result;

    LightningSegment channel=LightningSegments[segment];
    static const float2 corners[6]={float2(0,-1),float2(0,1),float2(1,-1),
        float2(1,-1),float2(0,1),float2(1,1)};
    float2 corner=corners[vertex];
    float3 middle=(channel.Start.xyz+channel.End.xyz)*.5f;
    float3 tangent=normalize(channel.End.xyz-channel.Start.xyz);
    float3 side=cross(tangent,normalize(CameraTime.xyz-middle));
    side=dot(side,side)>.00001f ? normalize(side) : float3(1,0,0);
    float radius=channel.Start.w;
    float outerRadius=radius*7+.035f;
    result.WorldPosition=lerp(channel.Start.xyz,channel.End.xyz,corner.x)+side*corner.y*outerRadius;
    result.Position=mul(float4(result.WorldPosition,1),ViewProjection);
    result.Across=corner.y*outerRadius;
    result.RadiusBrightness=float2(radius,channel.End.w);
    return result;
}
float4 LightningPS(LightningPixel input):SV_TARGET
{
    float3 difference=input.WorldPosition-CameraTime.xyz;
    float distance=length(difference);
    float3 ray=difference/max(distance,.0001f);
    int2 pixel=clamp(int2(input.Position.xy),0,int2(Resolution.zw)-1);
    float depth=SceneDepth.Load(int3(pixel,0));
    float2 uv=input.Position.xy/Resolution.zw;
    if(depth<1 && length(World(uv,depth)-CameraTime.xyz)<distance)discard;





    float opticalDepth=0;
    const uint steps=12;
    float stride=distance/steps;
    [loop]for(uint sample=0;sample<steps;++sample)
        opticalDepth+=Density(CameraTime.xyz+ray*((sample+.5f)*stride),0)*stride*SunDirectionExtinction.w;
    float radius=input.RadiusBrightness.x;
    float edge=max(fwidth(input.Across),.0001f);
    float core=1-smoothstep(max(0,radius-edge),radius+edge,abs(input.Across));
    float corona=exp(-pow(input.Across/(radius*3+.012f),2));
    float3 emission=float3(.78f,.88f,1.0f)*core*55*exp(-opticalDepth)
        +float3(.25f,.43f,.8f)*corona*4*exp(-opticalDepth*.28f);
    emission*=lerp(float3(1,1,1),float3(1,.53f,1.28f),LightningSettings.z);
    return float4(emission*LightningSettings.x*input.RadiusBrightness.y,0);  
}
