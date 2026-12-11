
cbuffer ParticleConstants : register(b0)
{
    float4x4 ViewProjection;
    float4 CameraPositionTime;
    float4 CameraRightNear;
    float4 CameraUpFar;
    float4 CameraForwardOpacity;
    float4 IcePath;  
    uint4 Counts;  
    float4 WindEmission;
    float4 Viewport;  
    float4 MotionBurst;  
    float4 IceJump;  
    float4 LightDirection;
    float4 LightRadiance;
    float4 PointPositionRange, PointColorIntensity;
    float4 SpotPositionRange, SpotDirectionOuterCone;
    float4 SpotColorIntensity, SpotInnerCone;
    float4 CameraVelocityShutter;  
    float4 RainDisplacement;  
};

struct Particle
{
    float3 Position;
    float Size;
    float3 Velocity;
    float Life;
    float4 Color;
    float4 Shape;  
};
RWStructuredBuffer<Particle> ParticleOutput : register(u0);
StructuredBuffer<Particle> Particles : register(t0);
Texture2D<float> SceneDepth : register(t1);

uint Hash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}
float Random(uint value) { return (Hash(value) & 0x00ffffffu) / 16777216.0f; }



static const float IceJumpTakeoff = 11.9f;
static const float IceJumpLanding = 12.65f;
static const float IceJumpBothBlades = 14.1f;
static const float IceJumpCarveEnd = 13.4f;
static const float IcePrepareJumpOffsets = 11.2f;
static const float IceResumeGlideEnd = 15.1f;
static const float IceGlideHalfSpacing = 0.16f;
static const float IceGlideForwardOffset = 0.18f;
static const float IceGlideEmissionStrength = 0.5f;
static const float IceStrokeOutward = 0.36f;
static const float IceStrokeRecoveryHeight = 0.1f;
static const float IceStrokePressure = 0.22f;
static const float2 IceJumpBladeOffsets[2] = {float2(-0.22f, 0.240516679f),float2(0.250258339f, 0.119483321f)};
static const uint IceStrokeCount = 9u;
static const float4 IceStrokes[9] = {
    float4(0.0f, 0.6f, 1.45f, 2.05f),
    float4(1.0f, 2.0f, 2.85f, 3.45f),
    float4(0.0f, 3.4f, 4.25f, 4.85f),
    float4(1.0f, 4.8f, 5.65f, 6.25f),
    float4(0.0f, 6.2f, 7.05f, 7.65f),
    float4(1.0f, 7.6f, 8.45f, 9.05f),
    float4(0.0f, 9.0f, 9.85f, 10.45f),
    float4(1.0f, 15.3f, 16.15f, 16.75f),
    float4(0.0f, 16.55f, 17.4f, 18.0f),
};
static const uint IceGroundSegmentCount = 8u;
static const float2 IceGroundTimes[8] = {
    float2(0.0f, 3.0f),
    float2(3.0f, 3.0f),
    float2(6.0f, 3.0f),
    float2(9.0f, 2.9f),
    float2(11.9f, 0.75f),
    float2(12.65f, 1.85f),
    float2(14.5f, 3.3f),
    float2(17.8f, 0.2f),
};
static const float2 IceGroundCoefficients[48] = {
    float2(0.0f, -8.85f),
    float2(6.6f, 0.0f),
    float2(0.0f, 2.25f),
    float2(4.1f, -9.45f),
    float2(-10.5f, 18.6f),
    float2(4.8f, -8.55f),
    float2(5.0f, -6.0f),
    float2(0.9f, 7.8f),
    float2(-2.7f, 0.0f),
    float2(-1.1f, 0.3f),
    float2(-3.0f, -4.8f),
    float2(2.4f, 2.7f),
    float2(1.5f, 0.0f),
    float2(-7.8f, 3.0f),
    float2(0.0f, -0.9f),
    float2(-4.1f, -26.7f),
    float2(9.3f, 45.0f),
    float2(-3.9f, -18.9f),
    float2(-5.0f, 1.5f),
    float2(-2.32f, 6.38f),
    float2(4.205f, 0.0f),
    float2(-15.375f, 5.12f),
    float2(25.745f, -11.16f),
    float2(-11.255f, 5.16f),
    float2(-4.0f, 7.0f),
    float2(1.725f, 0.75f),
    float2(0.0f, 0.0f),
    float2(2.22044605e-15f, 0.0f),
    float2(-3.33066907e-15f, 0.0f),
    float2(1.33226763e-15f, 0.0f),
    float2(-2.275f, 7.75f),
    float2(4.255f, 1.85f),
    float2(0.0f, 0.0f),
    float2(10.72f, -22.957875f),
    float2(-15.71f, 30.22575f),
    float2(6.21f, -11.367875f),
    float2(3.2f, 5.5f),
    float2(8.25f, -5.28f),
    float2(0.0f, -3.8115f),
    float2(-11.149f, 3.361f),
    float2(11.658f, -4.4475f),
    float2(-3.759f, 1.878f),
    float2(8.2f, -2.8f),
    float2(0.16f, -0.68f),
    float2(-0.004f, -0.006f),
    float2(-0.008f, -0.002f),
    float2(-0.002f, -0.008f),
    float2(0.004f, 0.006f),
};


bool IceBladeTouches(float time,uint blade)
{
    if(time>IceJump.x && time<IceJump.y)return false;
    if(blade==0 && time>IceJump.x-.15f && time<IceJump.z)return false;
    [unroll]for(uint i=0;i<IceStrokeCount;++i)
    {
        float4 stroke=IceStrokes[i];
        if(blade==(uint)stroke.x && time>stroke.z && time<stroke.w)return false;
    }
    return true;
}
float IceContactPressure(float time,uint blade)
{
    if(!IceBladeTouches(time,blade))return 0;
    float pressure=time>=IceJump.y ? exp(-(time-IceJump.y)/.16f) : .5f*smoothstep(IceJump.x-.35f,IceJump.x,time);
    [unroll]for(uint i=0;i<IceStrokeCount;++i)
    {
        float4 stroke=IceStrokes[i];
        if(blade==(uint)stroke.x && time>=stroke.y && time<=stroke.z)
        {
            float envelope=sin(3.14159265358979323846f*(time-stroke.y)/(stroke.z-stroke.y));
            pressure=max(pressure,IceStrokePressure*envelope*envelope);
        }
    }
    return pressure;
}

float2 IceStrokeOffset(float time,uint blade)
{


    [unroll]for(uint i=0;i<IceStrokeCount;++i)
    {
        float4 stroke=IceStrokes[i];
        if(blade!=(uint)stroke.x || time<stroke.y || time>stroke.w)continue;
        bool pushing=time<=stroke.z;
        float u=pushing ? (time-stroke.y)/(stroke.z-stroke.y) : (time-stroke.z)/(stroke.w-stroke.z);
        float weight=u*u*u*(10+u*(-15+6*u));
        float lift=pushing ? 0 : IceStrokeRecoveryHeight*64*u*u*u*(1-u)*(1-u)*(1-u);
        return float2(IceStrokeOutward*(pushing ? weight : 1-weight),lift);
    }
    return 0;
}

float IceJumpPoseWeight(float time)
{
    float weight=time<IceJump.x ? saturate((time-IcePrepareJumpOffsets)/(IceJump.x-IcePrepareJumpOffsets))
        : saturate((time-IceJump.z)/(IceResumeGlideEnd-IceJump.z));
    weight=weight*weight*weight*(10+weight*(-15+6*weight));
    return time>=IceJump.x ? 1-weight : weight;
}

float3 BladeContact(float time, uint side, out float3 forward)
{

    time=clamp(time,0,18);
    uint segment=0;
    [unroll]for(uint i=1;i<IceGroundSegmentCount;++i)if(time>=IceGroundTimes[i].x)segment=i;
    float duration=IceGroundTimes[segment].y;
    float u=(time-IceGroundTimes[segment].x)/duration;
    uint offset=segment*6;
    float2 c0=IceGroundCoefficients[offset],c1=IceGroundCoefficients[offset+1];
    float2 c2=IceGroundCoefficients[offset+2],c3=IceGroundCoefficients[offset+3];
    float2 c4=IceGroundCoefficients[offset+4],c5=IceGroundCoefficients[offset+5];
    float2 p=c0+u*(c1+u*(c2+u*(c3+u*(c4+u*c5))));
    float2 velocity=(c1+u*(2*c2+u*(3*c3+u*(4*c4+u*5*c5))))/duration;
    float3 path=float3(p.x,0,p.y);
    forward=normalize(float3(velocity.x,0,velocity.y));


    float2 strokeOffset=IceStrokeOffset(time,side);
    float3 glide=float3((side==0 ? -1.0f : 1.0f)*(IceGlideHalfSpacing+strokeOffset.x),
        MotionBurst.w+strokeOffset.y,IceGlideForwardOffset);
    float2 jumpOffset=IceJumpBladeOffsets[side];  
    float3 jumpPose=float3(jumpOffset.x,MotionBurst.w,jumpOffset.y);
    float3 local=lerp(glide,jumpPose,IceJumpPoseWeight(time));
    float flight=max(0,time-IceJump.x);
    if(time>IceJump.x && time<IceJump.y)local.y+=.5f*9.81f*flight*(IceJump.y-IceJump.x-flight);
    return path + float3(local.x * forward.z + local.z * forward.x, local.y,
        -local.x * forward.x + local.z * forward.z);
}

float3 IceFlightPosition(float3 contact,float3 initialVelocity,float drag,float time)
{

    const float3 terminalVelocity = WindEmission.xyz * .12f + float3(0, -9.81f / drag, 0);
    const float3 velocityAboveTerminal = initialVelocity - terminalVelocity;
    const float dragDecay = exp(-drag * time);
    const float3 terminalTravel = terminalVelocity * time;
    const float3 launchTravel = velocityAboveTerminal * (1.0f - dragDecay) / drag;
    return contact + terminalTravel + launchTravel;
}
float3 IceFlightVelocity(float3 initialVelocity,float drag,float time)
{
    float3 terminal=WindEmission.xyz*.12f+float3(0,-9.81f/drag,0);
    return terminal+(initialVelocity-terminal)*exp(-drag*time);
}

[numthreads(64, 1, 1)]
void ComputeIce(uint3 dispatch : SV_DispatchThreadID)
{
    uint id = dispatch.x;
    if (id >= Counts.z) return;
    bool dust = id < Counts.x;
    uint localId=dust ? id : id-Counts.x;

    uint seed=localId+(dust ? 1931u : 9197u);
    float lifetime=dust ? .65f+Random(seed)*.65f : .45f+Random(seed)*.75f;
    float phaseOffset=Random(seed+1u)*lifetime;
    float cycle=floor((CameraPositionTime.w+phaseOffset)/lifetime);
    float birthTime=cycle*lifetime-phaseOffset;
    float age=CameraPositionTime.w-birthTime;
    seed=Hash(seed+(uint)cycle*541u);
    uint blade=localId&1u;
    float3 forward;
    float3 contact=BladeContact(max(0,birthTime),blade,forward);
    float3 right=float3(forward.z,0,-forward.x);


    float cut=IceGlideEmissionStrength;
    float pressure=IceContactPressure(birthTime,blade);
    cut=max(cut,pressure);
    float birthBurst=smoothstep(15.8f,17.2f,birthTime);
    float impulse=(.7f+cut*.7f)*(1+birthBurst*.9f+pressure*1.2f);
    float outward=(blade==0 ? -1.0f : 1.0f)*(.25f+Random(seed+2u)*.95f);
    float3 initialVelocity=(-forward*(.20f+Random(seed+3u)*.65f)+right*outward)*impulse;


    float verticalImpulse=(.7f+cut*.7f)*(1+birthBurst*.65f+pressure*.4f);
    initialVelocity.y=(dust ? .20f+Random(seed+4u)*.70f : .25f+Random(seed+4u)*.90f)*verticalImpulse;
    float drag=dust ? 8+Random(seed+8u)*14 : .65f+Random(seed+8u)*1.55f;
    Particle particle;
    float sizeRandom=Random(seed+5u);



    particle.Size=dust ? .0002f+sizeRandom*sizeRandom*.0018f : .0006f+sizeRandom*sizeRandom*.0032f;
    contact.y+=particle.Size*.35f;
    particle.Position=IceFlightPosition(contact,initialVelocity,drag,age);
    particle.Velocity=IceFlightVelocity(initialVelocity,drag,age);
    float ground=.001f+particle.Size*(dust ? .08f : .15f);
    bool settled=particle.Position.y<=ground;
    float rotationTime=age;
    if(settled)
    {



        float lower=0,upper=lifetime;
        [unroll]for(uint step=0;step<10;++step)
        {
            float middle=(lower+upper)*.5f;
            if(IceFlightPosition(contact,initialVelocity,drag,middle).y>ground)lower=middle;
            else upper=middle;
        }
        float hitTime=(lower+upper)*.5f;
        float3 hitPosition=IceFlightPosition(contact,initialVelocity,drag,hitTime);
        float3 hitVelocity=IceFlightVelocity(initialVelocity,drag,hitTime);
        hitVelocity.y=0;
        float friction=dust ? 30 : 12;
        float restAge=max(0,age-hitTime);
        particle.Position=hitPosition+hitVelocity*(1-exp(-friction*restAge))/friction;
        particle.Position.y=ground;
        particle.Velocity=hitVelocity*exp(-friction*restAge);
        rotationTime=hitTime;
    }
    particle.Life=saturate(1-age/lifetime);
    float envelope=smoothstep(0,.025f,age)*smoothstep(0,.25f,particle.Life);
    float dustOpacity=.08f*4096/max((float)Counts.x,1)*(1+birthBurst*2+pressure*3);
    float chipOpacity=(.38f+Random(seed+9u)*.30f)*512/max((float)Counts.y,1);
    float opacity=(dust ? dustOpacity : chipOpacity)*envelope*cut*CameraForwardOpacity.w;
    opacity*=birthTime>=0 ? saturate(WindEmission.w) : 0;
    opacity*=IceBladeTouches(birthTime,blade)?1:0;


    particle.Color=float4(dust ? float3(.94f,.96f,.98f) : float3(.91f,.94f,.97f),opacity);


    float shapeSeed=max(Random(seed+11u),1.0f/16777216);
    particle.Shape=float4(Random(seed+6u)*6.2831853f,2+Random(seed+7u)*10,rotationTime,
        settled ? -shapeSeed : shapeSeed);
    ParticleOutput[id]=particle;
}

uint WorldCellSeed(int3 cell, uint layer)
{
    uint3 coordinates = (uint3)cell;
    return Hash(coordinates.x * 73856093u ^ coordinates.y * 19349663u ^
        coordinates.z * 83492791u ^ layer * 17943u ^ 6131u);
}

float CellBoxFade(float3 position, bool dust)
{
    float3 distanceFromCamera = abs(position - CameraPositionTime.xyz);
    float3 fade = 1 - smoothstep(dust ? float3(6, 2, 6) : float3(1.8f, 1.8f, 1.8f),
        dust ? float3(9.5f, 3.4f, 9.5f) : float3(3.4f, 3.4f, 3.4f), distanceFromCamera);
    return min(fade.x, min(fade.y, fade.z)) * smoothstep(0.25f, 0.8f, position.y);
}

[numthreads(64, 1, 1)]
void ComputeForest(uint3 dispatch : SV_DispatchThreadID)
{
    uint id = dispatch.x;
    if (id >= Counts.z) return;
    bool dust = id < Counts.x;
    uint localId = dust ? id : id - Counts.x;
    uint cellCount = dust ? 256u : 64u;
    uint slot = localId % cellCount;
    uint layer = localId / cellCount;
    int width = dust ? 8 : 4;
    int3 offset = int3((int)slot % width, ((int)slot / width) % 4,
        (int)slot / (width * 4)) - int3(width / 2, 2, width / 2);
    int3 cell = (int3)floor(CameraPositionTime.xyz / 4.0f) + offset;


    uint seed = WorldCellSeed(cell, layer);
    float time = CameraPositionTime.w;
    float phase = Random(seed) * 6.2831853f;
    float3 base = (float3)cell * 4 + float3(0.5f + 3 * Random(seed + 1u),
        0.5f + 3 * Random(seed + 2u), 0.5f + 3 * Random(seed + 3u));
    float3 drift = float3(sin(time * 0.23f + phase) * 0.32f,
        sin(time * 0.31f + phase * 1.7f) * 0.22f, cos(time * 0.19f + phase) * 0.32f);

    drift += clamp(WindEmission.xyz, -1.0f, 1.0f) * sin(time * 0.28f + phase) * 0.25f;
    Particle particle;
    particle.Position = base + drift;
    particle.Velocity = float3(cos(time * 0.23f + phase) * 0.0736f,
        cos(time * 0.31f + phase * 1.7f) * 0.0682f, -sin(time * 0.19f + phase) * 0.0608f);
    particle.Size = dust ? 0.012f + Random(seed + 4u) * 0.018f : 0.055f + Random(seed + 4u) * 0.045f;
    particle.Life = 1;
    float normalizedAlpha = dust ? 0.16f * 512.0f / max((float)Counts.x, 1.0f)
        : 0.85f * 64.0f / max((float)Counts.y, 1.0f);
    float alpha = normalizedAlpha * CellBoxFade(particle.Position, dust) *
        CameraForwardOpacity.w * saturate(WindEmission.w);
    float3 leafColor = Random(seed + 5u) > 0.78f ? float3(0.42f, 0.29f, 0.055f) : float3(0.11f, 0.30f, 0.08f);
    particle.Color = float4(dust ? float3(1.08f, 0.91f, 0.51f) : leafColor, alpha);
    particle.Shape = float4(phase, dust ? 0.25f : 0.65f + Random(seed + 6u) * 0.6f, time, 0);
    ParticleOutput[id] = particle;
}

[numthreads(64, 1, 1)]
void ComputeRain(uint3 dispatch : SV_DispatchThreadID)
{
    uint id = dispatch.x;
    if (id >= Counts.x) return;
    const uint cellCount = 512u;
    uint slot = id % cellCount;
    uint layer = id / cellCount;
    int3 offset = int3(slot & 7u, (slot >> 3u) & 7u, slot >> 6u) - 4;

    int3 origin = (int3)floor((CameraPositionTime.xyz - RainDisplacement.xyz) / 4.0f);
    int3 cell = origin + offset;
    uint seed = WorldCellSeed(cell, layer);
    float3 withinCell = float3(Random(seed + 1u), Random(seed + 2u), Random(seed + 3u));
    Particle particle;
    particle.Position = ((float3)cell + withinCell) * 4.0f + RainDisplacement.xyz;
    particle.Velocity = WindEmission.xyz;
    particle.Size = 0.0018f + Random(seed + 4u) * 0.0022f;
    particle.Life = 1;


    float3 edge = 1 - smoothstep(9.0f, 12.0f, abs(particle.Position - CameraPositionTime.xyz));
    float distanceToCamera = length(particle.Position - CameraPositionTime.xyz);
    float nearFade = smoothstep(0.4f, 1.2f, distanceToCamera);
    float fade = min(edge.x, min(edge.y, edge.z)) * nearFade * exp(-distanceToCamera * 0.035f);
    float normalizedAlpha = 0.72f * 4096.0f / max((float)Counts.x, 1.0f);
    float alpha = normalizedAlpha * fade * CameraForwardOpacity.w * saturate(WindEmission.w);
    float3 towardCamera = (CameraPositionTime.xyz - particle.Position) / max(distanceToCamera, 0.001f);
    float scattering = 0.4f + 0.6f * pow(saturate(dot(towardCamera, -LightDirection.xyz)), 6);



    float3 radiance = float3(0.20f, 0.23f, 0.27f) + LightRadiance.rgb * scattering * 0.18f;
    particle.Color = float4(radiance, alpha);
    particle.Shape = 0;
    ParticleOutput[id] = particle;
}

struct ParticlePixel
{
    float4 Position : SV_POSITION;
    float2 UV : TEXCOORD0;
    float4 Color : COLOR0;
    nointerpolation float Kind : TEXCOORD1;
    float3 World : TEXCOORD2;
    nointerpolation float3 Normal : TEXCOORD3;
};

float ParticleAttenuation(float distanceToLight,float range)
{

    float window=saturate(1-pow(distanceToLight/max(range,.001f),4));
    return window*window/max(distanceToLight*distanceToLight,1);
}
float3 PowderScatter(float3 towardLight,float3 radiance,float3 towardCamera)
{
    float forwardScatter=.35f+.65f*pow(saturate(dot(-towardCamera,towardLight)),8);
    return radiance*(.30f+forwardScatter*.70f);
}
float3 PowderLighting(float3 world,float3 towardCamera)
{
    float3 lighting=float3(.012f,.014f,.017f)+PowderScatter(-LightDirection.xyz,LightRadiance.rgb,towardCamera);
    [branch]if(PointColorIntensity.w>0)
    {
        float3 delta=PointPositionRange.xyz-world;
        float distanceToLight=length(delta);
        lighting+=PowderScatter(delta/max(distanceToLight,.0001f),PointColorIntensity.rgb*
            PointColorIntensity.w*ParticleAttenuation(distanceToLight,PointPositionRange.w),towardCamera);
    }
    [branch]if(SpotColorIntensity.w>0)
    {
        float3 delta=SpotPositionRange.xyz-world;
        float distanceToLight=length(delta);
        float3 towardLight=delta/max(distanceToLight,.0001f);
        float cone=smoothstep(SpotDirectionOuterCone.w,SpotInnerCone.x,dot(-towardLight,SpotDirectionOuterCone.xyz));
        lighting+=PowderScatter(towardLight,SpotColorIntensity.rgb*SpotColorIntensity.w*cone*
            ParticleAttenuation(distanceToLight,SpotPositionRange.w),towardCamera);
    }
    return lighting;
}

ParticlePixel DustVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] = {float2(-1,-1),float2(-1,1),float2(1,-1),
        float2(1,-1),float2(-1,1),float2(1,1)};
    Particle particle = Particles[instance];
    float angle = particle.Shape.x + particle.Shape.y * particle.Shape.z * 0.2f;
    float2 corner = corners[vertex];
    float2 rotated = float2(corner.x * cos(angle) - corner.y * sin(angle),
        corner.x * sin(angle) + corner.y * cos(angle));
    float3 offset=(CameraRightNear.xyz*rotated.x+CameraUpFar.xyz*rotated.y)*particle.Size;
    if(Counts.w==0)
    {
        float shapeSeed=abs(particle.Shape.w);
        rotated.x*=.45f+shapeSeed*.55f;
        offset=(CameraRightNear.xyz*rotated.x+CameraUpFar.xyz*rotated.y)*particle.Size;
        if(particle.Shape.w<0)offset=float3(rotated.x,0,rotated.y)*particle.Size;
    }
    float3 world=particle.Position+offset;
    ParticlePixel output;
    output.Position = mul(float4(world, 1), ViewProjection);
    output.UV = corner;
    output.Color = particle.Color;
    if(Counts.w==0)
    {
        float3 towardCamera=normalize(CameraPositionTime.xyz-world);

        output.Color.rgb*=PowderLighting(world,towardCamera);
    }
    output.Kind = 0;
    output.World=world;
    output.Normal=CameraForwardOpacity.xyz;
    return output;
}

float3 RotateFragment(float3 vertexPosition, float angle)
{
    vertexPosition.xy = float2(vertexPosition.x * cos(angle) - vertexPosition.y * sin(angle),
        vertexPosition.x * sin(angle) + vertexPosition.y * cos(angle));
    vertexPosition.yz = float2(vertexPosition.y * cos(angle * 0.7f) - vertexPosition.z * sin(angle * 0.7f),
        vertexPosition.y * sin(angle * 0.7f) + vertexPosition.z * cos(angle * 0.7f));
    return vertexPosition;
}

float3 CrystalPoint(uint index,uint seed)
{
    float thickness=.04f+Random(seed+17u)*.06f;
    static const float3 outline[6]={float3(1,0,0),float3(-1,0,.10f),float3(.12f,1,.05f),
        float3(-.13f,-1,-.08f),float3(-.08f,0,.72f),float3(.18f,0,-.81f)};
    float3 crystalPosition=outline[index];
    crystalPosition.xz*=.65f+Random(seed+index*197u)*.35f;
    crystalPosition.y*=thickness;
    return crystalPosition;
}
float3 CrystalRotate(float3 crystalPosition,float angle,float tilt)
{


    float roll=sin(angle*.73f+.4f)*.8f*tilt;
    float pitch=cos(angle*.91f)*.7f*tilt;
    crystalPosition.yz=float2(crystalPosition.y*cos(roll)-crystalPosition.z*sin(roll),
        crystalPosition.y*sin(roll)+crystalPosition.z*cos(roll));
    crystalPosition.xy=float2(crystalPosition.x*cos(pitch)-crystalPosition.y*sin(pitch),
        crystalPosition.x*sin(pitch)+crystalPosition.y*cos(pitch));
    return float3(crystalPosition.x*cos(angle)-crystalPosition.z*sin(angle),crystalPosition.y,
        crystalPosition.x*sin(angle)+crystalPosition.z*cos(angle));
}

ParticlePixel FragmentVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const uint indices[24] = {2,0,4,2,4,1,2,1,5,2,5,0,3,4,0,3,1,4,3,5,1,3,0,5};
    Particle particle = Particles[Counts.x + instance];
    bool settled=particle.Shape.w<0;
    float shapeSeed=abs(particle.Shape.w);
    uint seed=(uint)(shapeSeed*16777216);
    uint first = (vertex / 3u) * 3u;
    float3 a=CrystalPoint(indices[first],seed);
    float3 b=CrystalPoint(indices[first+1u],seed);
    float3 c=CrystalPoint(indices[first+2u],seed);
    float3 normal=normalize(cross(b-a,c-a));
    float angle = particle.Shape.x + particle.Shape.y * particle.Shape.z;
    float ground=.001f+particle.Size*.15f;
    float tilt=settled ? 0 : smoothstep(ground,ground+.035f,particle.Position.y);
    normal=CrystalRotate(normal,angle,tilt);
    float3 world=particle.Position+CrystalRotate(CrystalPoint(indices[vertex],seed),angle,tilt)*particle.Size;
    ParticlePixel output;
    output.Position = mul(float4(world, 1), ViewProjection);
    output.UV = 0;
    output.Color=particle.Color;
    output.Kind = 1;
    output.World=world;
    output.Normal=normal;
    return output;
}

ParticlePixel LeafVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] = {float2(-1,-1),float2(-1,1),float2(1,-1),
        float2(1,-1),float2(-1,1),float2(1,1)};
    Particle particle = Particles[Counts.x + instance];
    float2 uv = corners[vertex];
    float angle = particle.Shape.x + particle.Shape.y * particle.Shape.z;
    float3 local = float3(uv.x * 0.55f, uv.y, uv.x * uv.y * 0.1f);
    float3 world = particle.Position + RotateFragment(local, angle) * particle.Size;
    float3 normal = RotateFragment(float3(0, 0, 1), angle);


    float light = 0.55f + 0.75f * abs(dot(normal, normalize(float3(0.45f, 0.85f, -0.28f))));
    ParticlePixel output;
    output.Position = mul(float4(world, 1), ViewProjection);
    output.UV = uv;
    output.Color = float4(particle.Color.rgb * float3(1.15f, 1.05f, 0.82f) * light, particle.Color.a);
    output.Kind = 2;
    output.World=world;
    output.Normal=normal;
    return output;
}

ParticlePixel RainVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] = {float2(-1,-1),float2(-1,1),float2(1,-1),
        float2(1,-1),float2(-1,1),float2(1,1)};
    Particle particle = Particles[instance];
    float2 uv = corners[vertex];
    float3 cameraOffset = particle.Position - CameraPositionTime.xyz;
    float viewDistance = dot(cameraOffset, CameraForwardOpacity.xyz);
    ParticlePixel output = (ParticlePixel)0;
    if (particle.Color.a <= 0 || viewDistance <= CameraRightNear.w)
    {
        output.Position = float4(2, 2, 1, 1);
        return output;
    }
    float3 relativeVelocity = particle.Velocity - CameraVelocityShutter.xyz;
    float2 cameraPlane = float2(dot(cameraOffset, CameraRightNear.xyz), dot(cameraOffset, CameraUpFar.xyz));


    float2 screenVelocity = float2(dot(relativeVelocity, CameraRightNear.xyz), dot(relativeVelocity, CameraUpFar.xyz));
    screenVelocity -= cameraPlane * (dot(relativeVelocity, CameraForwardOpacity.xyz) / viewDistance);
    float speed = length(screenVelocity);
    float2 direction = speed > 0.001f ? screenVelocity / speed : float2(0, -1);
    float3 along = CameraRightNear.xyz * direction.x + CameraUpFar.xyz * direction.y;
    float3 across = CameraRightNear.xyz * (-direction.y) + CameraUpFar.xyz * direction.x;


    float halfWidth = max(particle.Size, viewDistance * 0.60f / Viewport.y);
    float halfLength = max(speed * CameraVelocityShutter.w * 0.5f, halfWidth);
    float3 world = particle.Position + along * (uv.y * halfLength) + across * (uv.x * halfWidth);
    output.Position = mul(float4(world, 1), ViewProjection);
    output.UV = uv;
    output.Color = particle.Color;
    output.Color.a *= particle.Size / halfWidth;
    output.Kind = 3;
    output.World = world;
    output.Normal = CameraForwardOpacity.xyz;
    return output;
}

float EyeDepth(float depth)
{
    float nearPlane = CameraRightNear.w;
    float farPlane = CameraUpFar.w;
    return nearPlane * farPlane / max(farPlane - depth * (farPlane - nearPlane), 0.00001f);
}

float4 RainPS(ParticlePixel input) : SV_TARGET
{

    int2 pixel = clamp(int2(input.Position.xy), int2(0, 0), int2(Viewport.xy) - 1);
    float sceneDepth = SceneDepth.Load(int3(pixel, 0));
    clip(sceneDepth - input.Position.z);
    float softFade = saturate((EyeDepth(sceneDepth) - EyeDepth(input.Position.z)) / 0.08f);
    float footprint = max(fwidth(input.UV.x), 0.02f);
    float width = 1 - smoothstep(0.6f - footprint, 1 + footprint, abs(input.UV.x));
    float ends = 1 - smoothstep(0.5f, 1, abs(input.UV.y));
    float alpha = input.Color.a * width * ends * softFade;
    return float4(input.Color.rgb * alpha, alpha);
}

float3 CrystalLighting(float3 N,float3 V,float3 L,float3 radiance,float3 albedo)
{
    float3 halfway=L+V;
    halfway*=rsqrt(max(dot(halfway,halfway),1e-8f));
    float NoV=max(saturate(dot(N,V)),.01f),NoL=saturate(dot(N,L));
    float NoH=saturate(dot(N,halfway)),VoH=saturate(dot(V,halfway));
    float roughness=.18f,alphaSquared=roughness*roughness*roughness*roughness;
    float denominator=NoH*NoH*(alphaSquared-1)+1;
    float distribution=alphaSquared/max(3.14159265f*denominator*denominator,.00001f);
    float k=roughness*roughness*.5f;
    float geometry=(NoV/(NoV*(1-k)+k))*(NoL/(NoL*(1-k)+k));


    float fresnel=.018f+.982f*pow(1-VoH,5);
    float specular=fresnel*distribution*geometry/max(4*NoV*NoL,.001f);
    float transmission=.065f*pow(saturate(dot(-N,L)),2);
    return radiance*(albedo*(NoL*.20f+transmission)+specular*NoL);
}

float4 ParticlePS(ParticlePixel input) : SV_TARGET
{

    int2 pixel = clamp(int2(input.Position.xy), int2(0, 0), int2(Viewport.xy) - 1);
    float sceneDepth = SceneDepth.Load(int3(pixel, 0));
    clip(sceneDepth - input.Position.z);
    float intersectionDistance=input.Kind<.5f ? Viewport.z : (Counts.w==0 ? .004f : .035f);
    float softFade=saturate((EyeDepth(sceneDepth)-EyeDepth(input.Position.z))/intersectionDistance);
    float alpha = input.Color.a * softFade;
    if (input.Kind < 0.5f)
        alpha *= exp(-dot(input.UV, input.UV) * 3.0f) * saturate(1 - dot(input.UV, input.UV));
    else if (input.Kind > 1.5f)
    {

        float leafWidth = 1 - abs(input.UV.y);
        alpha *= 1 - smoothstep(leafWidth * 0.82f, max(leafWidth, 0.001f), abs(input.UV.x));
        input.Color.rgb *= 1 - exp(-abs(input.UV.x) * 60) * 0.2f;
    }
    else
    {
        float3 V=normalize(CameraPositionTime.xyz-input.World);
        float3 N=normalize(input.Normal);
        if(dot(N,V)<0)N=-N;  
        float3 albedo=input.Color.rgb;
        input.Color.rgb=albedo*float3(.012f,.014f,.018f)+
            CrystalLighting(N,V,-LightDirection.xyz,LightRadiance.rgb,albedo);
        [branch]if(PointColorIntensity.w>0)
        {
            float3 delta=PointPositionRange.xyz-input.World;
            float distanceToLight=length(delta);
            input.Color.rgb+=CrystalLighting(N,V,delta/max(distanceToLight,.0001f),
                PointColorIntensity.rgb*PointColorIntensity.w*ParticleAttenuation(distanceToLight,PointPositionRange.w),albedo);
        }
        [branch]if(SpotColorIntensity.w>0)
        {
            float3 delta=SpotPositionRange.xyz-input.World;
            float distanceToLight=length(delta);
            float3 towardLight=delta/max(distanceToLight,.0001f);
            float cone=smoothstep(SpotDirectionOuterCone.w,SpotInnerCone.x,dot(-towardLight,SpotDirectionOuterCone.xyz));
            input.Color.rgb+=CrystalLighting(N,V,towardLight,SpotColorIntensity.rgb*SpotColorIntensity.w*cone*
                ParticleAttenuation(distanceToLight,SpotPositionRange.w),albedo);
        }
    }

    return float4(input.Color.rgb * alpha, alpha);
}
