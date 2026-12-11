// ============================================================
// ファイル: CinematicScene.cpp
// 地と空のシーン側。何を置くかと、カメラをどう動かすかだけを決める。描画そのものはエンジン側。
// 川辺の静けさから雲海の広がり、嵐の緊張感へつなぐ画の流れを作る。値は見た目で決めたものが多いので、直すときは前後のシーンと並べて見る。
// ============================================================

#include "CinematicScene.h"
#include "ForestCameraData.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

using namespace DirectX;
// 地と空のシーン側。何を置くかと、カメラをどう動かすかだけを決める。
// 描画そのものはエンジン側。ここでは川辺の静けさから雲海の広がり、嵐の緊張感へつなぐ画の流れを作る。
// 値は見た目で決めたものが多いので、直すときは前後のシーンと並べて見る。

// ---- 部品の組み立て ----
// 仕様: ここで作る形状は呼び側のProceduralGeometryへ足していく。所有権は呼び側に残る。
namespace
{
	constexpr XMFLOAT4 White{1, 1, 1, 1};
	constexpr XMFLOAT4 DefaultPbr{0.7f, 0, 1, 0};

	// 一番小さい部品。箱も氷の跡も、結局は四角の集まりで作れる。
	// 法線と素材を頂点に持たせて、描画側で特別扱いしなくて済むようにした。
	void AddQuad(ProceduralGeometry& geometry, XMFLOAT3 a, XMFLOAT3 b, XMFLOAT3 c, XMFLOAT3 d,
		XMFLOAT3 normal, XMFLOAT4 material = DefaultPbr)
	{

		const auto first = static_cast<std::uint32_t>(geometry.vertices.size());
		geometry.vertices.insert(geometry.vertices.end(), {
			{a, normal, {0,0}, material, White}, {b, normal, {1,0}, material, White},
			{c, normal, {0,1}, material, White}, {d, normal, {1,1}, material, White}});
		geometry.indices.insert(geometry.indices.end(), {first, first+1, first+2, first+2, first+1, first+3});
	}

	// 球とカプセルは輪郭を回して作る。専用モデルを持ち込まない分、形は単純でいい。
	// 継ぎ目でUVが切れないよう、最後の列は最初の列と重ねて置く。
	void AddRoundMesh(ProceduralGeometry& geometry, bool capsule)
	{
		constexpr std::uint32_t Sectors = 20;

		std::vector<XMFLOAT3> profile;
		if (capsule)
		{
			for (std::uint32_t ring = 0; ring <= 8; ++ring)
			{
				const float angle = XM_PIDIV2 * static_cast<float>(ring) / 8;
				profile.push_back({std::sin(angle), 0.75f + std::cos(angle), std::cos(angle)});
			}
			profile.push_back({1, -0.75f, 0});
			for (std::uint32_t ring = 1; ring <= 8; ++ring)
			{
				const float angle = XM_PIDIV2 + XM_PIDIV2 * static_cast<float>(ring) / 8;
				profile.push_back({std::sin(angle), -0.75f + std::cos(angle), std::cos(angle)});
			}
		}
		else for (std::uint32_t ring = 0; ring <= 14; ++ring)
		{
			const float angle = XM_PI * static_cast<float>(ring) / 14;
			profile.push_back({std::sin(angle), std::cos(angle), std::cos(angle)});
		}
		const auto first = static_cast<std::uint32_t>(geometry.vertices.size());
		for (std::uint32_t ring = 0; ring < profile.size(); ++ring)
		{
			for (std::uint32_t sector = 0; sector <= Sectors; ++sector)
			{
				const float angle = XM_2PI * static_cast<float>(sector) / Sectors;
				const auto p = profile[ring];
				const float radialNormal = std::sqrt(std::max(0.0f, 1.0f - p.z * p.z));
				geometry.vertices.push_back({{p.x * std::cos(angle), p.y, p.x * std::sin(angle)},
					{radialNormal * std::cos(angle), p.z, radialNormal * std::sin(angle)},
					{static_cast<float>(sector)/Sectors, static_cast<float>(ring)/static_cast<float>(profile.size()-1)},
					DefaultPbr, White});
			}
		}
		for (std::uint32_t ring = 0; ring + 1 < profile.size(); ++ring) for (std::uint32_t sector = 0; sector < Sectors; ++sector)
		{
			const auto a = first + ring * (Sectors+1) + sector;
			const auto b = a + Sectors + 1;
			geometry.indices.insert(geometry.indices.end(), {a, a+1, b, b, a+1, b+1});
		}
	}

	// 素材と配置の書き方を短くするための入口。
	// シーン定義が数字の羅列になると、後から画を直すときに読み返せなくなる。
	SceneMaterial Material(XMFLOAT3 color, float roughness, float metallic = 0, float emissive = 0,
		SurfaceKind kind = SurfaceKind::Solid)
	{

		return {{color.x, color.y, color.z, 1}, {roughness, metallic, 1, emissive}, kind};
	}

	// 物を1つ置く。idは編集や配置の上書きで同じ物を指すための安定した番号。
	// 仕様: sceneへ足すだけ。影と反射に入れるかどうかもここで決める。
	void Object(SceneSnapshot& scene, std::uint32_t id, PrimitiveMesh mesh, FXMMATRIX world,
		SceneMaterial material, bool shadow = true, bool reflection = true)
	{

		SceneObject object{id, mesh, {}, material, shadow, reflection};
		XMStoreFloat4x4(&object.world, world);
		scene.objects.push_back(object);
	}

	// 中心と半分の大きさで箱を置く。大きさの書き方をそろえて、配置を読み返しやすくする。
	void Box(SceneSnapshot& scene, std::uint32_t id, XMFLOAT3 center, XMFLOAT3 halfExtent,
		SceneMaterial material, bool shadow = true)
	{

		const auto scale = XMMatrixScaling(halfExtent.x, halfExtent.y, halfExtent.z);
		const auto translation = XMMatrixTranslation(center.x, center.y, center.z);
		Object(scene, id, PrimitiveMesh::Box, scale * translation, material, shadow);
	}

	// 影を落とす物だけから範囲を取る。影の解像度を、必要な場所に寄せるため。
	// 平面みたいに厚みのない物まで同じ扱いにすると、範囲が無駄に広がる。
	void ComputeBounds(SceneSnapshot& scene)
	{

		XMFLOAT3 minimum{FLT_MAX, FLT_MAX, FLT_MAX};
		XMFLOAT3 maximum{-FLT_MAX, -FLT_MAX, -FLT_MAX};
		bool hasCaster = false;
		for (const auto& object : scene.objects)
		{
			if (!object.castsShadow) continue;
			hasCaster = true;
			const float yExtent = object.mesh == PrimitiveMesh::Capsule ? 1.75f :
				(object.mesh == PrimitiveMesh::Plane ? 0.0f : 1.0f);
			const auto world = XMLoadFloat4x4(&object.world);
			for (float z : {-1.0f,1.0f}) for (float y : {-yExtent,yExtent}) for (float x : {-1.0f,1.0f})
			{
				XMFLOAT3 corner{};
				XMStoreFloat3(&corner, XMVector3TransformCoord(XMVectorSet(x,y,z,1), world));
				minimum.x = std::min(minimum.x, corner.x); maximum.x = std::max(maximum.x, corner.x);
				minimum.y = std::min(minimum.y, corner.y); maximum.y = std::max(maximum.y, corner.y);
				minimum.z = std::min(minimum.z, corner.z); maximum.z = std::max(maximum.z, corner.z);
			}
		}

		if (hasCaster) scene.casterBounds = {minimum, maximum};
	}

	// 森の配置は毎回同じでないと困る。乱数ではなく、種から決まる値でばらす。
	// 同じ種なら同じ木が立つので、画を見ながら直した結果が次の起動でも残る。
	std::uint32_t ForestHash(std::uint32_t value)
	{

		value ^= value >> 16; value *= 0x7feb352du;
		value ^= value >> 15; value *= 0x846ca68bu;
		return value ^ (value >> 16);
	}
	float ForestRandom(std::uint32_t seed)
	{

		const auto value = ForestHash(seed) & 0x00ffffffu;
		return value / 16777216.0f;
	}
	// 地面のうねりは大きく緩く、小さく重ねる。川辺が平らな板に見えない程度で止める。
	// 木も草もこの高さに合わせるので、浮いたり埋まったりしにくい。
	float ForestHeight(float x, float z)
	{

		const float broadSlope = 0.25f * std::sin(x * 0.13f) * std::cos(z * 0.12f);
		const float smallSlope = 0.18f * std::sin(z * 0.19f + x * 0.08f);
		return broadSlope + smallSlope;
	}

	// 幹と枝は、始点から終点へ細くなる筒で作る。先まで同じ太さだと作り物っぽい。
	// 樹皮は色を少しばらすだけ。模様を描き込むより、光の当たり方で読ませたい。
	void ForestTube(ProceduralGeometry& geometry, XMFLOAT3 start, XMFLOAT3 end,
		float bottomRadius, float topRadius, XMFLOAT3 color, std::uint32_t seed)
	{
		constexpr std::uint32_t Sectors = 9;
		const XMVECTOR from = XMLoadFloat3(&start);
		const XMVECTOR difference = XMLoadFloat3(&end)-from;
		const float length = XMVectorGetX(XMVector3Length(difference));
		if (length < 0.0001f) return;
		const XMVECTOR axis = difference/length;
		const XMVECTOR reference = std::abs(XMVectorGetY(axis))>0.95f ? XMVectorSet(0,0,1,0) : XMVectorSet(0,1,0,0);
		const XMVECTOR right = XMVector3Normalize(XMVector3Cross(reference,axis));
		const XMVECTOR forward = XMVector3Cross(axis,right);
		const auto first = static_cast<std::uint32_t>(geometry.vertices.size());
		for (std::uint32_t ring=0; ring<2; ++ring) for (std::uint32_t sector=0; sector<=Sectors; ++sector)
		{
			const float angle = XM_2PI*sector/Sectors;
			const XMVECTOR radial = right*std::cos(angle)+forward*std::sin(angle);
			const float radius = ring == 0 ? bottomRadius : topRadius;
			const float bark = 0.75f+0.45f*ForestRandom(seed+(sector%Sectors)*31);
			XMFLOAT3 position{},normal{};
			XMStoreFloat3(&position,from+difference*static_cast<float>(ring)+radial*radius);

			const float taperSlope = (bottomRadius - topRadius) / length;
			XMStoreFloat3(&normal, XMVector3Normalize(radial + axis * taperSlope));
			geometry.vertices.push_back({position,normal,{static_cast<float>(sector)/Sectors,static_cast<float>(ring)},
				{0.88f,0,1,0},{color.x*bark,color.y*bark,color.z*bark,0}});
		}
		for (std::uint32_t sector=0; sector<Sectors; ++sector)
		{
			const auto a=first+sector; const auto b=a+Sectors+1;
			geometry.indices.insert(geometry.indices.end(),{a,a+1,b,b,a+1,b+1});
		}
	}

	// 葉は塊のまま置くと近くで嘘が目立つので、樹冠は葉のカードで散らす。
	// 大きい樹冠ほど枚数を増やし、小さい塊や岩は少ない面で済ませる。見えない所で重くしないため。
	// 木が重かったときはLODの見直しで20.17msから16.66msまで落とした。削る前に、効く場所を分ける。
	void ForestVolume(ProceduralGeometry& geometry, XMFLOAT3 centre, XMFLOAT3 scale,
		XMFLOAT3 color, std::uint32_t seed, float windMask, bool conifer = false, float roughness = 0.83f)
	{
		if (windMask > 0)
		{

			const std::uint32_t leafCount = scale.x > 1.0f ? 420 : 110;
			for (std::uint32_t leaf=0; leaf<leafCount; ++leaf)
			{
				const auto leafSeed = seed*977+leaf*137;
				const float theta=ForestRandom(leafSeed)*XM_2PI;
				const float y=ForestRandom(leafSeed+1)*2-1;
				const float radial=std::sqrt(std::max(0.0f,1-y*y));
				const float radius=std::pow(ForestRandom(leafSeed+2),0.333333f);
				const float taper=conifer ? 0.68f-y*0.32f : 1;
				const XMVECTOR location=XMVectorSet(centre.x+std::cos(theta)*radial*radius*scale.x*taper,
					centre.y+y*radius*scale.y,centre.z+std::sin(theta)*radial*radius*scale.z*taper,1);
				const float azimuth=ForestRandom(leafSeed+3)*XM_2PI,tilt=(ForestRandom(leafSeed+4)-0.5f)*1.9f;
				const XMMATRIX rotation=XMMatrixRotationX(tilt)*XMMatrixRotationY(azimuth);
				const float width=conifer ? 0.08f : 0.11f+ForestRandom(leafSeed+5)*0.10f;
				const float length=0.20f+ForestRandom(leafSeed+6)*0.20f;
				const std::array<XMFLOAT3,6> points{{{0,0,-length},{-width,0,-length*.18f},
					{-width*.7f,0,length*.4f},{0,0,length},{width*.7f,0,length*.4f},{width,0,-length*.18f}}};
				const float tone=.65f+ForestRandom(leafSeed+7)*.65f;
				const XMFLOAT4 leafColor{color.x*tone,color.y*tone,color.z*tone,windMask};
				const auto first=static_cast<std::uint32_t>(geometry.vertices.size());
				XMFLOAT3 ridge{}; XMStoreFloat3(&ridge,location+XMVector3TransformNormal(XMVectorSet(0,.025f,0,0),rotation));
				XMFLOAT3 normal{}; XMStoreFloat3(&normal,XMVector3TransformNormal(XMVectorSet(0,1,0,0),rotation));
				geometry.vertices.push_back({ridge,normal,{.5f,.5f},{roughness,0,.82f,0},leafColor});
				for (const auto& p : points)
				{
					XMFLOAT3 position{}; XMStoreFloat3(&position,location+XMVector3TransformNormal(XMLoadFloat3(&p),rotation));
					geometry.vertices.push_back({position,normal,{p.x/width*.5f+.5f,p.z/length*.5f+.5f},{roughness,0,.82f,0},leafColor});
				}
				for (std::uint32_t edge=0;edge<6;++edge)
					geometry.indices.insert(geometry.indices.end(),{first,first+1+edge,first+1+(edge+1)%6});
			}
			return;
		}
		constexpr std::uint32_t Rings=7, Sectors=12;
		const auto first = static_cast<std::uint32_t>(geometry.vertices.size());
		const float phase = ForestRandom(seed)*XM_2PI;
		for (std::uint32_t ring=0; ring<=Rings; ++ring) for (std::uint32_t sector=0; sector<=Sectors; ++sector)
		{
			const float phi=XM_PI*ring/Rings, theta=XM_2PI*sector/Sectors;
			const float vertical=std::cos(phi), radial=std::sin(phi);
			const float lobes=1+0.13f*std::sin(theta*3+phase)+0.07f*std::sin(theta*7-phi*2+phase);
			const float taper=conifer ? (0.68f-vertical*0.32f) : 1;
			XMFLOAT3 position{centre.x+std::cos(theta)*radial*scale.x*lobes*taper,
				centre.y+vertical*scale.y,centre.z+std::sin(theta)*radial*scale.z*lobes*taper};
			XMFLOAT3 normal{};
			XMStoreFloat3(&normal,XMVector3Normalize(XMVectorSet(std::cos(theta)*radial/scale.x,
				vertical/scale.y,std::sin(theta)*radial/scale.z,0)));

			const float variation=(0.78f+0.36f*ForestRandom(seed+ring*43+(sector%Sectors)*17))*(0.86f+0.14f*(vertical+1)*0.5f);
			geometry.vertices.push_back({position,normal,{static_cast<float>(sector)/Sectors,static_cast<float>(ring)/Rings},
				{roughness,0,1,0},{color.x*variation,color.y*variation,color.z*variation,windMask}});
		}
		for (std::uint32_t ring=0; ring<Rings; ++ring) for (std::uint32_t sector=0; sector<Sectors; ++sector)
		{
			const auto a=first+ring*(Sectors+1)+sector,b=a+Sectors+1;
			geometry.indices.insert(geometry.indices.end(),{a,a+1,b,b,a+1,b+1});
		}
	}

	// 草は細い三角を数枚散らす。近くで見ても地面がむき出しにならない程度で止める。
	// 仕様: x/zの地面の高さに合わせる。種が同じなら同じ向き・高さになる。
	void ForestGrass(ProceduralGeometry& geometry, float x, float z, std::uint32_t seed)
	{

		const float base = ForestHeight(x, z) + 0.015f;
		for (std::uint32_t blade=0; blade<5; ++blade)
		{
			const float angle=XM_2PI*ForestRandom(seed+blade*11);
			const float width=0.035f+0.025f*ForestRandom(seed+blade*11+1);
			const float height=0.16f+0.32f*ForestRandom(seed+blade*11+2);
			const float dx=std::cos(angle)*width,dz=std::sin(angle)*width;
			const auto first=static_cast<std::uint32_t>(geometry.vertices.size());
			const XMFLOAT3 normal{-std::sin(angle),0.35f,std::cos(angle)};
			const XMFLOAT4 color{0.075f,0.15f,0.028f,1};
			geometry.vertices.insert(geometry.vertices.end(),{
				{{x-dx,base,z-dz},normal,{0,1},{0.90f,0,1,0},color},
				{{x+dx,base,z+dz},normal,{1,1},{0.90f,0,1,0},color},
				{{x+dx*1.8f,base+height,z+dz*1.8f},normal,{0.5f,0},{0.90f,0,1,0},color}});
			geometry.indices.insert(geometry.indices.end(),{first,first+1,first+2});
		}
	}
}

// ---- 森林 ----
// 仕様: 戻り値は組み立て済みの形状一式。呼び側が保持し、描画側へ渡す。
// 森はモデルを置くのではなく、ここで全部組み立てる。
// 配置をコードで持つと、川の通り道を空けるとか、木の密度を寄せるとか、画の都合で直しやすい。
// 森林全体の範囲。影や切り捨ての前提になるので、配置を広げたらここも合わせる。
SceneBounds ForestSceneBounds() { return {{-42,-1,-26},{42,24,80}}; }

// 仕様: 引数なし。同じ配置が毎回返る。重い組み立てなので、呼び側で保持して使い回す前提。
ProceduralGeometry BuildForestGeometry()
{
	ProceduralGeometry forest;
	forest.vertices.reserve(100000);
	forest.indices.reserve(400000);
	constexpr std::uint32_t CellsX=64, CellsZ=96;

	// 地面は頂点ごとに色を変える。中央の通り道だけ少し明るくして、視線を奥へ引く。
	// 法線は高さの式から出す。見た目と影の向きをずらさないため。
	for (std::uint32_t z=0; z<=CellsZ; ++z) for (std::uint32_t x=0; x<=CellsX; ++x)
	{
		const float px=-42+84*static_cast<float>(x)/CellsX,pz=-26+106*static_cast<float>(z)/CellsZ;
		const float py=ForestHeight(px,pz);

		const float longWaveX = px * 0.13f;
		const float longWaveZ = pz * 0.12f;
		const float shortWave = pz * 0.19f + px * 0.08f;
		const float slopeX = 0.25f * 0.13f * std::cos(longWaveX) * std::cos(longWaveZ) +
			0.18f * 0.08f * std::cos(shortWave);
		const float slopeZ = -0.25f * 0.12f * std::sin(longWaveX) * std::sin(longWaveZ) +
			0.18f * 0.19f * std::cos(shortWave);
		XMFLOAT3 normal{};
		XMStoreFloat3(&normal, XMVector3Normalize(XMVectorSet(-slopeX, 1, -slopeZ, 0)));
		const float path=std::exp(-px*px*0.12f);
		const float patch=0.85f+0.20f*std::sin(px*0.71f+pz*0.29f)*std::cos(pz*0.41f);
		forest.vertices.push_back({{px,py,pz},normal,{px,pz},{0.96f,0,1,0},
			{(0.045f+0.055f*path)*patch,(0.083f-0.018f*path)*patch,(0.025f+0.01f*path)*patch,0}});
	}
	for (std::uint32_t z=0; z<CellsZ; ++z) for (std::uint32_t x=0; x<CellsX; ++x)
	{
		const auto a=z*(CellsX+1)+x,b=a+CellsX+1;
		forest.indices.insert(forest.indices.end(),{a,a+1,b,b,a+1,b+1});
	}
	// 木は列で置いてから少しずらす。完全にランダムだと、川の真ん中に立ったり密度が偏ったりする。
	// 中央は空ける。川辺の静けさは、開けた水面と両側の木で作る。
	const std::array<float,12> columns{-36,-30,-24,-18,-12,-7,7,12,18,24,30,36};
	std::uint32_t tree=0;
	for (std::uint32_t row=0; row<12; ++row) for (float column : columns)
	{
		const std::uint32_t seed=9011+tree++*197;
		float x=column+(ForestRandom(seed)-0.5f)*4.5f;
		if (std::abs(x)<6.5f) x=std::copysign(6.5f,x);
		const float z=-18+row*8+(ForestRandom(seed+1)-0.5f)*7.0f;
		const float ground=ForestHeight(x,z);
		const float height=8.0f+ForestRandom(seed+2)*6.0f;
		const float radius=0.18f+ForestRandom(seed+3)*0.22f;
		const float leanX=(ForestRandom(seed+4)-0.5f)*0.7f,leanZ=(ForestRandom(seed+5)-0.5f)*0.7f;
		const XMFLOAT3 bark{0.105f+0.045f*ForestRandom(seed+6),0.045f+0.023f*ForestRandom(seed+7),0.021f};
		const XMFLOAT3 a{x,ground,z},b{x+leanX*0.3f,ground+height*0.40f,z+leanZ*0.3f},
			c{x+leanX,ground+height*0.78f,z+leanZ};
		ForestTube(forest,a,b,radius,radius*0.72f,bark,seed+10);
		ForestTube(forest,b,c,radius*0.75f,radius*0.30f,bark,seed+11);
		for (std::uint32_t root=0; root<4; ++root)
		{
			const float angle=XM_PIDIV2*root+ForestRandom(seed+20)*0.8f;
			const float rx=x+std::cos(angle)*(0.7f+radius),rz=z+std::sin(angle)*(0.7f+radius);
			ForestTube(forest,{x,ground+0.22f,z},{rx,ForestHeight(rx,rz)+0.03f,rz},radius*0.55f,0.04f,bark,seed+root+21);
		}
		// 針葉樹は層を重ね、広葉樹は枝先に樹冠を分ける。全部同じ形だと森が壁に見える。
		const bool conifer=(tree%5)==0;
		const XMFLOAT3 leaf{0.045f+ForestRandom(seed+30)*0.035f,0.11f+ForestRandom(seed+31)*0.09f,
			0.025f+ForestRandom(seed+32)*0.018f};
		if (conifer)
		{
			for (std::uint32_t layer=0; layer<3; ++layer)
			{
				const float width=2.2f-layer*0.48f;
				ForestVolume(forest,{c.x,ground+height*(0.56f+layer*0.16f),c.z},
					{width,2.0f,width},leaf,seed+40+layer,1,true);
			}
		}
		else
		{
			ForestVolume(forest,{c.x,ground+height-0.6f,c.z},{2.3f,2.0f,2.6f},leaf,seed+40,1);
			for (std::uint32_t branch=0; branch<3; ++branch)
			{
				const float angle=XM_2PI*branch/3+ForestRandom(seed+41)*XM_PI;
				float bx=c.x+std::cos(angle)*(1.2f+ForestRandom(seed+branch+42)),
					bz=c.z+std::sin(angle)*(1.3f+ForestRandom(seed+branch+46));
				if (std::abs(column)<8) bx=std::copysign(std::max(5.7f,std::abs(bx)),column);
				const float by=ground+height*(0.72f+branch*0.055f);
				ForestTube(forest,{b.x,ground+height*(0.47f+branch*0.09f),b.z},{bx,by,bz},
					radius*0.38f,0.045f,bark,seed+branch+50);
				ForestVolume(forest,{bx,by+0.35f,bz},{1.75f,1.55f,1.95f},leaf,seed+branch+60,1);
			}
		}
	}
	// 下草と岩と草で足元を埋める。幹だけ並ぶと、地面との境目がどうしても目立つ。
	// ただし川の中央は避ける。水面の開け具合を残したい。
	for (std::uint32_t shrub=0; shrub<86; ++shrub)
	{
		const std::uint32_t seed=21031+shrub*113;
		float x=(ForestRandom(seed)*2-1)*38,z=-19+ForestRandom(seed+1)*92;
		if (std::abs(x)<3.8f) x=std::copysign(3.8f,x);
		const float ground=ForestHeight(x,z);
		if ((shrub%4)==0)
			ForestVolume(forest,{x,ground+0.18f,z},{0.5f+ForestRandom(seed+2)*0.7f,0.25f,0.48f},
				{0.12f,0.13f,0.11f},seed,0,false,0.94f);
		else ForestVolume(forest,{x,ground+0.42f,z},{0.65f,0.55f+ForestRandom(seed+2)*0.45f,0.72f},
			{0.055f,0.145f,0.026f},seed,1);
	}
	for (std::uint32_t patch=0; patch<420; ++patch)
	{
		const auto seed=31013+patch*53;
		const float x=(ForestRandom(seed)*2-1)*39,z=-22+ForestRandom(seed+1)*98;
		if (std::abs(x)>2.0f) ForestGrass(forest,x,z,seed);
	}
	forest.meshes[static_cast<std::size_t>(PrimitiveMesh::ForestBatch)] = {0,static_cast<std::uint32_t>(forest.indices.size())};
	return forest;
}

// ---- 素体と氷 ----
// 箱・平面・球・カプセルの素体。技術デモと氷のリンクの部品はここから使い回す。
// 面ごとに素材を変えた箱は、光の当たり方を確認するための物でもある。
// 仕様: 引数なし。素体一式を値で返す。呼び側が保持する。
ProceduralGeometry BuildProceduralGeometry()
{

	ProceduralGeometry geometry;
	auto begin = [&](PrimitiveMesh mesh) { geometry.meshes[static_cast<std::size_t>(mesh)].firstIndex = static_cast<std::uint32_t>(geometry.indices.size()); };
	auto finish = [&](PrimitiveMesh mesh)
	{
		auto& range = geometry.meshes[static_cast<std::size_t>(mesh)];
		range.indexCount = static_cast<std::uint32_t>(geometry.indices.size()) - range.firstIndex;
	};
	begin(PrimitiveMesh::Box);
	AddQuad(geometry, {-1,1,-1}, {1,1,-1}, {-1,-1,-1}, {1,-1,-1}, {0,0,-1}, {0.82f,0,1,0});
	AddQuad(geometry, {1,1,1}, {-1,1,1}, {1,-1,1}, {-1,-1,1}, {0,0,1}, {0.22f,0.82f,1,0});
	AddQuad(geometry, {-1,1,1}, {1,1,1}, {-1,1,-1}, {1,1,-1}, {0,1,0}, {0.42f,0.15f,1,0});
	AddQuad(geometry, {-1,-1,-1}, {1,-1,-1}, {-1,-1,1}, {1,-1,1}, {0,-1,0}, {0.92f,0,1,0.02f});
	AddQuad(geometry, {-1,1,1}, {-1,1,-1}, {-1,-1,1}, {-1,-1,-1}, {-1,0,0}, {0.14f,0.92f,1,0});
	AddQuad(geometry, {1,1,-1}, {1,1,1}, {1,-1,-1}, {1,-1,1}, {1,0,0}, {0.58f,0.05f,0.75f,0.08f});
	finish(PrimitiveMesh::Box);
	begin(PrimitiveMesh::Plane);
	AddQuad(geometry, {-1,0,-1}, {1,0,-1}, {-1,0,1}, {1,0,1}, {0,1,0});
	finish(PrimitiveMesh::Plane);
	begin(PrimitiveMesh::Sphere); AddRoundMesh(geometry, false); finish(PrimitiveMesh::Sphere);
	begin(PrimitiveMesh::Capsule); AddRoundMesh(geometry, true); finish(PrimitiveMesh::Capsule);
	return geometry;
}

// 刃が氷に触れている時間だけ跡を残す。跳んでいる間に線が引かれると一気に嘘になる。
// 離陸の直前も片刃を浮かせて、跳ぶ前の体重移動を見せる。
bool IceBladeTouches(float localTime, std::size_t blade)
{
	if (localTime>IceJumpTakeoff && localTime<IceJumpLanding) return false;

	if (blade==0 && localTime>IceJumpTakeoff-.15f && localTime<IceJumpBothBlades) return false;
	for (const auto& stroke:IceStrokes)
		if (stroke.blade==blade && localTime>stroke.pushEnd && localTime<stroke.recoverEnd) return false;
	return true;
}

// 跡の濃さは圧で決める。蹴った所は強く、滑っている所は薄く。
// 着氷直後は一番強くして、そこからすっと引く。衝撃が残る感じにしたい。
float IceContactPressure(float localTime, std::size_t blade)
{
	if (!IceBladeTouches(localTime,blade)) return 0;

	float strokePressure = 0;
	for (const auto& stroke:IceStrokes)
	{
		if (stroke.blade!=blade || localTime<stroke.start || localTime>stroke.pushEnd) continue;
		const float u=(localTime-stroke.start)/(stroke.pushEnd-stroke.start);
		const float weight=std::sin(XM_PI*u);
		strokePressure=std::max(strokePressure,IceStrokePressure*weight*weight);
	}
	if (localTime>=IceJumpLanding)
		return std::max(strokePressure,std::exp(-(localTime-IceJumpLanding)/.16f));
	const float t=std::clamp((localTime-(IceJumpTakeoff-.35f))/.35f,0.0f,1.0f);
	return std::max(strokePressure,.5f*t*t*(3-2*t));
}

// スケートの軌道は時刻から位置と向きを出す。再生を止めても、同じ時刻なら同じ姿勢になる。
// 左右の刃は別々に動かす。蹴る足は外へ開き、戻す足は少し浮かせる。
// 跳躍の高さは滞空時間から出す。別に山なりを付けると、離陸と着氷の時刻とずれる。
// 仕様: localTimeは氷の場面内の時刻。位置・向き・両刃の接地点を値で返す。状態は持たない。
IceContactPose EvaluateIceContacts(float localTime)
{
	localTime = std::isfinite(localTime) ? std::clamp(localTime,0.0f,IceTrailLifetime) : 0.0f;
	unsigned segment=0;
	while(segment+1<IceGroundSegmentCount && localTime>=IceGroundTimes[segment+1][0])++segment;
	const float duration=IceGroundTimes[segment][1];
	const float u=(localTime-IceGroundTimes[segment][0])/duration;
	const auto& c=IceGroundCoefficients[segment];
	IceContactPose pose{};

	float position[2]{},speed[2]{};
	for(unsigned axis=0;axis<2;++axis)
	{
		const float highestPositionTerms = c[4][axis] + u * c[5][axis];
		const float cubicPositionAndHigher = c[3][axis] + u * highestPositionTerms;
		const float quadraticPositionAndHigher = c[2][axis] + u * cubicPositionAndHigher;
		position[axis] = c[0][axis] + u * (c[1][axis] + u * quadraticPositionAndHigher);


		const float highestDerivativeTerms = 4 * c[4][axis] + u * 5 * c[5][axis];
		const float quadraticDerivativeAndHigher = 3 * c[3][axis] + u * highestDerivativeTerms;
		const float linearDerivativeAndHigher = 2 * c[2][axis] + u * quadraticDerivativeAndHigher;
		speed[axis] = (c[1][axis] + u * linearDerivativeAndHigher) / duration;
	}
	pose.position={position[0],0,position[1]};
	pose.velocity={speed[0],0,speed[1]};
	const XMVECTOR velocity=XMLoadFloat3(&pose.velocity);
	XMVECTOR forward = XMVector3Normalize(velocity);
	XMStoreFloat3(&pose.forward, forward);
	const float yaw = std::atan2(pose.forward.x, pose.forward.z);
	auto smoothest=[](float v){v=std::clamp(v,0.0f,1.0f);return v*v*v*(10+v*(-15+6*v));};
	const float jumpWeight=localTime<IceJumpTakeoff
		? smoothest((localTime-IcePrepareJumpOffsets)/(IceJumpTakeoff-IcePrepareJumpOffsets))
		: 1-smoothest((localTime-IceJumpBothBlades)/(IceResumeGlideEnd-IceJumpBothBlades));
	const XMMATRIX world = XMMatrixRotationY(yaw) * XMMatrixTranslation(pose.position.x, 0, pose.position.z);
	for(std::size_t blade=0;blade<2;++blade)
	{

		const float sideSign=blade==0?-1.0f:1.0f;
		float outward=0,recoveryHeight=0;
		for (const auto& stroke:IceStrokes)
		{
			if (stroke.blade!=blade || localTime<stroke.start || localTime>stroke.recoverEnd) continue;
			if (localTime<=stroke.pushEnd)
				outward=IceStrokeOutward*smoothest((localTime-stroke.start)/(stroke.pushEnd-stroke.start));
			else
			{
				const float recovery=(localTime-stroke.pushEnd)/(stroke.recoverEnd-stroke.pushEnd);
				outward=IceStrokeOutward*(1-smoothest(recovery));
				const float arch=recovery*(1-recovery);
				recoveryHeight=IceStrokeRecoveryHeight*64*arch*arch*arch;
			}
		}
		const XMVECTOR glide=XMVectorSet(sideSign*(IceGlideHalfSpacing+outward),
			IceContactHeight+recoveryHeight,IceGlideForwardOffset,1);
		const XMVECTOR jump=XMVectorSet(IceJumpBladeOffsets[blade][0],IceContactHeight,IceJumpBladeOffsets[blade][1],1);
		XMStoreFloat3(&pose.bladeContacts[blade],XMVector3TransformCoord(
			XMVectorLerp(glide,jump,jumpWeight),world));
	}
	if (localTime>IceJumpTakeoff && localTime<IceJumpLanding)
	{
		const float flight=localTime-IceJumpTakeoff;

		const float flightTimeRemaining = IceJumpLanding - IceJumpTakeoff - flight;
		const float height = .5f * 9.81f * flight * flightTimeRemaining;
		for (auto& blade:pose.bladeContacts) blade.y+=height;
	}
	return pose;
}

// 氷の跡は過去の刃の位置をつないで作る。線ではなく、幅のある溝として置く。
// 接地が切り替わる時刻で区切らないと、跳躍の前後で跡がつながって見える。
// 新しい跡ほど明るく、古い跡は氷になじませる。時間の流れを跡の濃さで見せる。
// 仕様: localTimeまでの跡を値で返す。時刻を戻せば跡もその時刻の形に戻る。
ProceduralGeometry BuildIceTrail(float localTime)
{
	ProceduralGeometry trail;
	if (!std::isfinite(localTime) || localTime <= 0.0f) return trail;
	localTime = std::min(localTime, IceTrailLifetime);
	const auto lastSample = static_cast<std::uint32_t>(std::ceil(localTime * IceTrailSamplesPerSecond));
	trail.vertices.reserve(MaxIceTrailVertices);
	trail.indices.reserve(MaxIceTrailIndices);
	std::array<float,2> travelled{};

	for (std::uint32_t sample = 0; sample < lastSample; ++sample)
	{
		const float start = static_cast<float>(sample) / IceTrailSamplesPerSecond;
		const float end = std::min(localTime, static_cast<float>(sample + 1) / IceTrailSamplesPerSecond);
		if (end <= start) continue;
		for (std::size_t blade = 0; blade < 2; ++blade)
		{

			std::array<float,2*std::size(IceStrokes)+6> boundaries{};
			std::size_t boundaryCount=2;
			boundaries[0]=start;boundaries[1]=end;
			const auto boundary=[&](float time)
			{
				if(time>start && time<end)boundaries[boundaryCount++]=time;
			};
			boundary(IceJumpTakeoff);boundary(IceJumpLanding);
			if(blade==0){boundary(IceJumpTakeoff-.15f);boundary(IceJumpBothBlades);}
			for(const auto& stroke:IceStrokes)
				if(stroke.blade==blade){boundary(stroke.pushEnd);boundary(stroke.recoverEnd);}
			std::sort(boundaries.begin(),boundaries.begin()+boundaryCount);
			boundaryCount=static_cast<std::size_t>(std::unique(boundaries.begin(),boundaries.begin()+boundaryCount)-boundaries.begin());
			for(std::size_t piece=1;piece<boundaryCount;++piece)
			{
				const float contactStart=boundaries[piece-1],contactEnd=boundaries[piece];
				const float sampleTime=(contactStart+contactEnd)*.5f;
				if (!IceBladeTouches(sampleTime,blade)) continue;
				const auto a=EvaluateIceContacts(contactStart),b=EvaluateIceContacts(contactEnd);
				const float pressure=IceContactPressure(sampleTime,blade);
				const XMVECTOR from = XMLoadFloat3(&a.bladeContacts[blade]);
				const XMVECTOR to = XMLoadFloat3(&b.bladeContacts[blade]);
				const XMVECTOR difference = to - from;
				const float length = XMVectorGetX(XMVector3Length(difference));
				if (length < 0.000001f) continue;
				const XMVECTOR direction = difference / length;
				const float grooveHalfWidth = IceTrailHalfWidth * (1 + pressure * .8f);
				const XMVECTOR acrossGroove = XMVector3Cross(XMVectorSet(0, 1, 0, 0), direction);
				const XMVECTOR width = acrossGroove * grooveHalfWidth;
				XMFLOAT3 p[4]{};
				XMStoreFloat3(&p[0], from-width); XMStoreFloat3(&p[1], from+width);
				XMStoreFloat3(&p[2], to-width); XMStoreFloat3(&p[3], to+width);

				const float freshness=std::exp(-(localTime-contactEnd)/4.0f);

				AddQuad(trail, p[0],p[1],p[2],p[3], {0,1,0}, {0.20f+0.35f*freshness,0,1,pressure});

				const auto first = trail.vertices.size()-4;
				for (std::size_t corner = 0; corner < 4; ++corner)
				{
					trail.vertices[first+corner].uv.y = travelled[blade] + (corner >= 2 ? length : 0.0f);
					trail.vertices[first+corner].baseColor = {1,1,1,freshness};
				}
				travelled[blade] += length;
			}
		}
	}
	trail.meshes[static_cast<std::size_t>(PrimitiveMesh::IceTrail)] = {0,static_cast<std::uint32_t>(trail.indices.size())};
	return trail;
}

// ---- シーンの切り替え ----
// 仕様: stageとlocalTime（その場面の中の時刻）から、置く物と光を値で返す。
// 所有権: 戻り値は呼び側の物。ここでは状態を持たないので、同じ時刻なら同じ画になる。
// 前提: technicalDemoは光と影の確認用。通常の再生では立てない。
// シーンごとに置く物を切り替える入口。雲と嵐は空そのものが主役なので、物は置かない。
// ローカルの光も消す。嵐では雷が雲の内側を照らす光を主役にしたいから、余計な光を足さない。
SceneSnapshot EvaluateScene(CinematicStage stage, float localTime, bool technicalDemo)
{

	SceneSnapshot scene;
	scene.objects.reserve(48);
	if (!technicalDemo && (stage == CinematicStage::Cloud || stage == CinematicStage::Storm ||
		stage == CinematicStage::AfterStorm || stage == CinematicStage::End))
	{
		scene.overrideLocalLights=true;
		scene.pointLight.intensity=scene.spotLight.intensity=0;
		return scene;
	}
	// 森は組み立てた一式をそのまま置く。反射には入れない。水面に映す物は選びたいし、重さも増える。
	if (!technicalDemo && stage == CinematicStage::Forest)
	{
		SceneMaterial forest = Material({1,1,1},0.85f,0,0,SurfaceKind::ForestLeaf);
		forest.useVertexMaterial = true;
		Object(scene,400,PrimitiveMesh::ForestBatch,XMMatrixIdentity(),forest,true,false);
		scene.casterBounds = ForestSceneBounds();
		scene.overrideLocalLights = true;
		scene.pointLight.intensity = 0;
		scene.spotLight.intensity = 0;
		return scene;
	}
	// 技術デモは市松の箱と床だけ。画ではなく、光と影が合っているかを見るための画面。
	if (technicalDemo || (stage != CinematicStage::Ice && stage != CinematicStage::Title))
	{
		SceneMaterial checker = Material({1,1,1}, 0.7f, 0, 0, SurfaceKind::Checker);
		checker.useVertexMaterial = true;
		Object(scene, 1, PrimitiveMesh::Box, XMMatrixRotationY(localTime*0.55f)*XMMatrixRotationX(0.28f), checker);
		checker.useVertexMaterial = false;
		checker.pbr = {0.85f,0,1,0}; checker.uvScale = {8,8};
		Object(scene, 2, PrimitiveMesh::Plane, XMMatrixScaling(8,1,8)*XMMatrixTranslation(0,-1.5f,0), checker);
		ComputeBounds(scene);
		return scene;
	}
	// 氷のリンクは暗い周りの中に置く。明るい氷と跡だけが浮かぶと、静けさが出る。
	// 照明器具は見える物として置く。光だけあると、どこから照らされているか分からなくなる。
	// 壁の継ぎ目みたいな細部は、近くで見たときの実在感のため。大きな面だけだと作り物の箱に見える。
	scene.iceScene = true;
	scene.overrideLocalLights = true;
	SceneMaterial trail = Material({1,1,1},0.45f,0,0,SurfaceKind::IceTrail);
	trail.useVertexMaterial = true;
	Object(scene,300,PrimitiveMesh::IceTrail,XMMatrixIdentity(),trail,false,false);
	const SceneMaterial ice = Material({0.68f,0.82f,0.90f}, 0.10f, 0, 0, SurfaceKind::Ice);
	Object(scene, 100, PrimitiveMesh::Plane, XMMatrixScaling(12,1,21), ice, false, false);
	const SceneMaterial dark = Material({0.012f,0.017f,0.025f}, 0.92f);
	Object(scene, 101, PrimitiveMesh::Plane, XMMatrixScaling(20,1,30)*XMMatrixTranslation(0,-0.05f,0), dark, false);
	const SceneMaterial boards = Material({0.16f,0.20f,0.24f}, 0.6f, 0.1f);
	const SceneMaterial rail = Material({0.04f,0.10f,0.17f}, 0.24f, 0.6f);
	Box(scene, 110, {-12.15f,0.45f,0}, {0.15f,0.45f,21.3f}, boards);
	Box(scene, 111, {12.15f,0.45f,0}, {0.15f,0.45f,21.3f}, boards);
	Box(scene, 112, {0,0.45f,-21.15f}, {12.3f,0.45f,0.15f}, boards);
	Box(scene, 113, {0,0.45f,21.15f}, {12.3f,0.45f,0.15f}, boards);
	Box(scene, 114, {-12.15f,0.93f,0}, {0.19f,0.035f,21.3f}, rail);
	Box(scene, 115, {12.15f,0.93f,0}, {0.19f,0.035f,21.3f}, rail);
	Box(scene, 116, {0,0.93f,-21.15f}, {12.3f,0.035f,0.19f}, rail);
	Box(scene, 117, {0,0.93f,21.15f}, {12.3f,0.035f,0.19f}, rail);

	const auto fixtureMetal = Material({0.075f,0.088f,0.105f},0.31f,0.72f);
	const auto emitter = Material({0.97f,0.99f,1.0f},0.36f,0,2.3f,SurfaceKind::Emissive);
	for (std::uint32_t side=0; side<2; ++side) for (std::uint32_t lamp=0; lamp<3; ++lamp)
	{
		const float x = side == 0 ? -14.0f : 14.0f;
		const float z = -15.0f + static_cast<float>(lamp)*15.0f;
		const float fixtureX = x+(side==0?.55f:-.55f);
		const std::uint32_t fixtureId = 1100+side*24+lamp*8;
		Box(scene, 130+side*10+lamp*2, {x,2.4f,z}, {0.075f,2.4f,0.075f}, fixtureMetal);
		Box(scene, fixtureId, {x,0.04f,z}, {0.28f,0.04f,0.28f}, fixtureMetal);
		Box(scene, fixtureId+1, {(x+fixtureX)*.5f,4.62f,z}, {.33f,.045f,.065f}, fixtureMetal);
		Box(scene, fixtureId+2, {fixtureX,4.75f,z}, {.055f,.14f,.065f}, fixtureMetal);
		Box(scene, fixtureId+3, {fixtureX,4.9f,z}, {.65f,.12f,.225f}, fixtureMetal);
		Box(scene, 131+side*10+lamp*2, {fixtureX,4.765f,z}, {.53f,.007f,.145f}, emitter, false);
	}


	Box(scene,1160,{0,8.6f,-2},{.85f,.08f,.30f},fixtureMetal,false);
	Box(scene,1161,{0,8.507f,-2},{.69f,.007f,.22f},emitter,false);
	Box(scene,1162,{0,8.92f,-2},{1.18f,.045f,.42f},fixtureMetal,false);
	for (std::uint32_t side=0;side<2;++side)
	{
		const float x=side==0?-1.02f:1.02f;
		Box(scene,1163+side*3,{x,8.76f,-2},{.025f,.16f,.025f},fixtureMetal,false);
		Box(scene,1164+side*3,{x,9.65f,-2.35f},{.018f,.73f,.018f},fixtureMetal,false);
		Box(scene,1165+side*3,{x,9.65f,-1.65f},{.018f,.73f,.018f},fixtureMetal,false);
	}
	const auto pose = EvaluateIceContacts(localTime);


	const auto seam = Material({0.055f,0.068f,0.081f},0.64f,0.25f);
	const auto kick = Material({0.22f,0.25f,0.28f},0.40f,0.15f);
	std::uint32_t detailId = 1000;
	for (const float side : {-1.0f,1.0f})
	{
		Box(scene, detailId++, {side*12.01f,0.11f,0}, {0.035f,0.10f,20.98f}, kick);
		Box(scene, detailId++, {side*12.03f,0.76f,0}, {0.026f,0.022f,20.98f}, rail);
		for (unsigned panel=0; panel<=12; ++panel)
			Box(scene, detailId++, {side*12.005f,0.47f,-20.95f+panel*3.49f},
				{0.02f,0.34f,0.009f}, seam, false);
		Box(scene, detailId++, {0,0.11f,side*21.01f}, {11.98f,0.10f,0.035f}, kick);
		Box(scene, detailId++, {0,0.76f,side*21.03f}, {11.98f,0.022f,0.026f}, rail);
		for (unsigned panel=0; panel<=8; ++panel)
			Box(scene, detailId++, {-11.96f+panel*2.99f,0.47f,side*21.005f},
				{0.009f,0.34f,0.02f}, seam, false);
	}


	// スポットは刃の位置を追う。主役はリンク全体ではなく、滑っている足元。
	// 点光源は弱く添えるだけ。影が真っ黒に潰れない程度で止める。
	scene.pointLight = {{-5.0f,4.0f,-8.0f},{0.90f,0.96f,1.0f},90.0f,21.0f};
	scene.spotLight = {{0,8.5f,-2},{pose.position.x,-8.5f,pose.position.z+2},
		{0.97f,0.99f,1.0f},750.0f,38.0f,32.0f,56.0f};
	ComputeBounds(scene);
	return scene;
}


// ---- カメラ ----
// 仕様: 各カメラは場面内の時刻から位置と向きを値で返す。状態は持たない。
// 前提: 時刻が範囲外でも端の画に寄せる。シークで飛んでも画が壊れないため。
// カメラは刃を追いながら少しずつ回り込む。寄る所と引く所は、ショットのキーで時刻ごとに決めておく。
// 跳ぶ前だけ右刃に寄る。離陸の瞬間を見せたいので、両刃の中心から視線を移して、着氷したら戻す。
// 仕様: localTimeは氷の場面内の時刻。カメラ状態を値で返す。
CameraState EvaluateIceCamera(float localTime)
{
	localTime = std::isfinite(localTime) ? std::clamp(localTime,0.0f,IceTrailLifetime) : 0.0f;
	const auto pose = EvaluateIceContacts(localTime);
	const XMVECTOR position = XMLoadFloat3(&pose.position);
	const XMVECTOR forward = XMLoadFloat3(&pose.forward);
	const auto smoothest = [](float value)
	{
		value=std::clamp(value,0.0f,1.0f);
		return value*value*value*(value*(value*6-15)+10);
	};

	struct ShotKey { float time, azimuth, radius, height, fov; };
	constexpr std::array<ShotKey,8> keys{{
		{0.0f,-165.0f,1.10f,.42f,37.0f},
		{4.0f,-152.0f,1.15f,.50f,37.0f},
		{9.5f,-142.0f,1.25f,.62f,38.0f},
		{11.1f,-140.0f,1.15f,.60f,37.0f},
		{12.45f,-135.0f,.62f,.42f,33.0f},
		{13.4f,-130.0f,.66f,.42f,33.5f},
		{15.2f,-122.0f,1.15f,.50f,37.0f},
		{18.0f,-115.0f,1.10f,.62f,36.0f}
	}};
	std::size_t segment=0;
	while(segment+2<keys.size() && localTime>=keys[segment+1].time)++segment;
	const auto& a=keys[segment];
	const auto& b=keys[segment+1];
	const float amount=smoothest((localTime-a.time)/(b.time-a.time));
	const auto blend=[&](float from,float to){return from+(to-from)*amount;};


	const float azimuth=XMConvertToRadians(blend(a.azimuth,b.azimuth));
	const float radius=blend(a.radius,b.radius);
	const float height=blend(a.height,b.height);

	const float approachRightBlade = smoothest((localTime - 11.3f) / .6f);
	const float returnToBothBlades = smoothest((localTime - IceJumpBothBlades) / .8f);
	const float rightBladeFocus = approachRightBlade * (1 - returnToBothBlades);
	const XMVECTOR sharedTarget=position+forward*(IceGlideForwardOffset-.08f)+XMVectorSet(0,IceContactHeight,0,0);
	XMVECTOR bladeTarget=XMLoadFloat3(&pose.bladeContacts[1]);

	bladeTarget=XMVectorSetY(bladeTarget,IceContactHeight)-forward*.06f;
	const XMVECTOR target = XMVectorLerp(sharedTarget, bladeTarget, rightBladeFocus);
	const XMVECTOR cameraOffset = XMVectorSet(std::sin(azimuth) * radius,
		height - IceContactHeight, std::cos(azimuth) * radius, 0);
	const XMVECTOR eye = target + cameraOffset;
	const XMMATRIX view = XMMatrixLookAtLH(eye,target,XMVectorSet(0,1,0,0));
	XMFLOAT3 cameraPosition{}; XMFLOAT4 rotation{};
	XMStoreFloat3(&cameraPosition,eye);
	XMStoreFloat4(&rotation,XMQuaternionRotationMatrix(XMMatrixInverse(nullptr,view)));
	const float focus = XMVectorGetX(XMVector3Length(target-eye));
	return {{cameraPosition.x,cameraPosition.y,cameraPosition.z},{rotation.x,rotation.y,rotation.z,rotation.w},
		blend(a.fov,b.fov),focus,8.0f};
}

// 森のカメラは決めた軌道をなぞる。川辺を進む感じを、毎回同じ速度で再現したい。
// 始点と終点は係数の丸めでずらさない。シーンのつなぎ目で画が跳ぶのを防ぐ。
// 仕様: localTimeは森林の場面内の時刻。範囲外は端に寄せる。タイトルの森林とは別の軌道。
CameraState EvaluateForestCamera(float localTime)
{

	localTime = std::isfinite(localTime) ? std::clamp(localTime, 0.0f, ForestCameraDuration) : 0.0f;
	unsigned segment = 0;
	while (segment + 1 < ForestCameraSegmentCount && localTime >= ForestCameraTimes[segment + 1][0])
		++segment;
	const float u = (localTime - ForestCameraTimes[segment][0]) / ForestCameraTimes[segment][1];
	auto sample = [&](const auto& coefficients, const float* start, const float* end)
	{

		if (localTime == 0.0f) return XMVectorSet(start[0], start[1], start[2], 0);
		if (localTime == ForestCameraDuration) return XMVectorSet(end[0], end[1], end[2], 0);
		const auto& c = coefficients[segment];
		float position[3]{};
		for (unsigned axis = 0; axis < 3; ++axis)
			position[axis] = c[0][axis] + u * (c[1][axis] + u * (c[2][axis] + u *
				(c[3][axis] + u * (c[4][axis] + u * c[5][axis]))));
		return XMVectorSet(position[0], position[1], position[2], 0);
	};
	const XMVECTOR eye = sample(ForestCameraEyeCoefficients, ForestCameraStartEye, ForestCameraEndEye);
	const XMVECTOR target = sample(ForestCameraTargetCoefficients, ForestCameraStartTarget, ForestCameraEndTarget);
	const XMMATRIX view = XMMatrixLookAtLH(eye,target,XMVectorSet(0,1,0,0));
	XMFLOAT3 position{}; XMFLOAT4 rotation{};
	XMStoreFloat3(&position,eye);
	XMStoreFloat4(&rotation,XMQuaternionRotationMatrix(XMMatrixInverse(nullptr,view)));
	return {{position.x,position.y,position.z},{rotation.x,rotation.y,rotation.z,rotation.w},
		ForestCameraFovDegrees,XMVectorGetX(XMVector3Length(target-eye)),ForestCameraAperture};
}


// タイトルは川沿いを進みながら、最後に岸と葉へ寄る。
// 最初から寄ると何の場所か分からない。まず開けた川辺を見せてから近づく。
// 葉に寄るときは画角も狭める。近づくだけでは、寄った感じが出にくい。
// 仕様: progressはタイトルの森林区間の進み具合。0〜1の外は端に寄せる前提で使う。
CameraState EvaluateTitleForestCamera(float progress)
{

	constexpr std::array<XMFLOAT3, 9> eyes{{
		{1.46f, .75f, 9.5f}, {1.14f, .82f, 14.5f}, {.96f, 1.00f, 19.5f},
		{.78f, .89f, 24.5f}, {.49f, 1.00f, 29.5f}, {-.88f, .92f, 34.5f},
		{-1.85f, .83f, 39.5f}, {-1.46f, .88f, 44.5f}, {-.52f, 1.00f, 49.5f}
	}};
	const float time = std::clamp(progress, 0.0f, 1.0f);
	const auto smooth = [](float x) { x=std::clamp(x,0.0f,1.0f); return x*x*(3.0f-2.0f*x); };
	const float bankReveal = smooth((time-.52f)/.24f);
	const float leafCloseup = smooth((time-.70f)/.28f);
	const float track = time * .77f * static_cast<float>(eyes.size() - 1);
	const auto segment = std::min(static_cast<std::size_t>(track), eyes.size() - 2);
	const auto a = XMLoadFloat3(&eyes[segment]);
	const auto b = XMLoadFloat3(&eyes[segment + 1]);
	const auto previous = segment > 0 ? XMLoadFloat3(&eyes[segment - 1]) : a + a - b;
	const auto next = segment + 2 < eyes.size() ? XMLoadFloat3(&eyes[segment + 2]) : b + b - a;
	const float t = track - static_cast<float>(segment);
	const XMVECTOR riverEye = XMVectorCatmullRom(previous, a, b, next, t);
	const XMVECTOR ahead = XMVectorCatmullRom(previous, a, b, next, t + .01f);
	const XMVECTOR upstream = XMVectorSet(0, 0, 1, 0);
	const XMVECTOR tangent = XMVector3Normalize(XMVectorSetY(ahead - riverEye, 0.0f));
	const XMVECTOR heading = XMVector3Normalize(XMVectorLerp(upstream, tangent, .5f));
	const XMVECTOR bank = XMVector3Cross(XMVectorSet(0,1,0,0),heading);
	const XMVECTOR eye = riverEye + bank*(1.7f*leafCloseup) + XMVectorSet(0,.5f*leafCloseup,0,0);

	const XMVECTOR wideTarget = riverEye + heading * 8.0f + bank*(2.8f*bankReveal)
		+ XMVectorSet(0, -1.05f+2.1f*bankReveal, 0, 0);
	const XMVECTOR leafTarget = eye + heading*2.25f + bank*1.55f - XMVectorSet(0,.83f,0,0);
	const XMVECTOR target = XMVectorLerp(wideTarget,leafTarget,leafCloseup);
	const XMMATRIX view = XMMatrixLookAtLH(eye, target, XMVectorSet(0, 1, 0, 0));
	XMFLOAT3 position{};
	XMFLOAT4 rotation{};
	XMStoreFloat3(&position, eye);
	XMStoreFloat4(&rotation, XMQuaternionRotationMatrix(XMMatrixInverse(nullptr, view)));
	return {{position.x, position.y, position.z}, {rotation.x, rotation.y, rotation.z, rotation.w},
		46.0f-17.0f*leafCloseup, XMVectorGetX(XMVector3Length(target - eye)), ForestCameraAperture};
}

namespace
{


	// 雲海から嵐、その先まで、カメラの位置は一本の流れでつなぐ。
	// シーンが変わっても進む向きを変えない。広がりから緊張感へ、気持ちだけを変える。
	// 嵐の先では少し上がって引く。荒れた空を抜けた感じを、距離で見せる。
	constexpr std::array<XMFLOAT3,4> CloudPositions{{{0,23,36},{2,31,54},{3,39,78},{1,43,106}}};

	constexpr std::array<XMFLOAT3,4> CloudTargets{{{2,26,52},{3,30,82},{2,32,108},{1,40,136}}};
	constexpr std::array<XMFLOAT3,4> StormPositions{{CloudPositions.back(),{1,42,134},{2,40,162},{1,42,190}}};
	constexpr std::array<XMFLOAT3,4> StormTargets{{CloudTargets.back(),{1,37,164},{2,35,192},{1,38,220}}};
	constexpr std::array<XMFLOAT3,4> AfterStormPositions{{StormPositions.back(),{1,46,218},{0,52,246},{0,57,274}}};

	constexpr std::array<XMFLOAT3,4> AfterStormTargets{{StormTargets.back(),{8,52,248},{5,54,276},{0,59,304}}};

// 空のシーン共通のカメラ。キー同士を滑らかにつないで、止まらない動きにする。
// 最初の区間も前のショットからつなぐ。いきなり速度が変わると、つなぎ目が目立つ。
// 森から雲海へ出るときは画角とピントをゆっくり開く。川辺の近さから空の広さへ、レンズでも感じさせたい。
CameraState EvaluateAtmosphericCamera(const std::array<XMFLOAT3,4>& positions,
	const std::array<XMFLOAT3,4>& targets, XMFLOAT3 previousEye, XMFLOAT3 previousTarget,
	float localTime, bool transitionForestLens)
{
	const float track=std::clamp(localTime/6.0f,0.0f,3.0f);
	const auto segment=std::min<std::size_t>(2,static_cast<std::size_t>(track));
	const float t=track-static_cast<float>(segment);
	auto sample=[&](const auto& keys, XMFLOAT3 previousShotKey)
	{


		const XMVECTOR previous = segment ? XMLoadFloat3(&keys[segment-1]) :
			XMLoadFloat3(&keys[1])-(XMLoadFloat3(&keys[0])-XMLoadFloat3(&previousShotKey));
		return XMVectorCatmullRom(previous,XMLoadFloat3(&keys[segment]),
			XMLoadFloat3(&keys[segment+1]),XMLoadFloat3(&keys[std::min<std::size_t>(3,segment+2)]),t);
	};
	const XMVECTOR eye=sample(positions,previousEye),target=sample(targets,previousTarget);
	const XMMATRIX view=XMMatrixLookAtLH(eye,target,XMVectorSet(0,1,0,0));
	XMFLOAT3 position{};XMFLOAT4 rotation{};
	XMStoreFloat3(&position,eye);XMStoreFloat4(&rotation,XMQuaternionRotationMatrix(XMMatrixInverse(nullptr,view)));
	if (!transitionForestLens)
		return {{position.x,position.y,position.z},{rotation.x,rotation.y,rotation.z,rotation.w},
			55.0f,200.0f,6.3f-4.9f};

	const float lensTime=std::clamp(localTime/6.0f,0.0f,1.0f);
	const float lensBlend=lensTime*lensTime*(3.0f-2.0f*lensTime);
	const float targetDistance=XMVectorGetX(XMVector3Length(target-eye));
	return {{position.x,position.y,position.z},{rotation.x,rotation.y,rotation.z,rotation.w},
		50.0f+5.0f*lensBlend,targetDistance+(200.0f-targetDistance)*lensBlend,6.3f-4.9f*lensBlend};
}
}

// 雲海は森の終わりから受けるので、レンズの移行が要るのはここだけ。
// 嵐とその後は同じ流れのまま入って抜ける。切り替えた感じを出さず、空の荒れ方で緊張感を上げる。
CameraState EvaluateCloudCamera(float localTime)
{

	return EvaluateAtmosphericCamera(CloudPositions,CloudTargets,{-1,6.5f,18},{1,12.5f,29},localTime,true);
}

// 嵐のカメラ。雲海の終わりから同じ流れで入る。切り替えた感じを出さず、空の荒れ方で緊張感を上げる。
CameraState EvaluateStormCamera(float localTime)
{

	return EvaluateAtmosphericCamera(StormPositions,StormTargets,CloudPositions[2],CloudTargets[2],localTime,false);
}

// 嵐の後のカメラ。少し上がって引く。荒れた空を抜けた感じを距離で見せる。
CameraState EvaluateAfterStormCamera(float localTime)
{

	return EvaluateAtmosphericCamera(AfterStormPositions,AfterStormTargets,StormPositions[2],StormTargets[2],localTime,false);
}
