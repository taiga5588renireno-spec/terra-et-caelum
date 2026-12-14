// ============================================================
// ファイル: SceneSelfTests.cpp
// 場面とカメラと時間軸の自己テスト。画が合っているかではなく、決めた約束が壊れていないかを見る。
// 川辺の静けさや嵐の緊張感は目で見る。ここでは時刻・位置・履歴の約束を機械で確かめる。
// ============================================================

#include "SceneSelfTests.h"
#include "AppShared.h"
#include "FreeCamera.h"

#include "AudioTrack.h"
#include "DiagnosticReport.h"
#include "ForestCameraData.h"
#include "LightningEvents.h"
#include "Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// ---- 氷の約束 ----
namespace
{
	struct IceContactFraming
	{
		unsigned activeContacts = 0;
		unsigned invalidProjections = 0;
		float maxAbsNdcX = 0;
		float maxAbsNdcY = 0;
		float minPatchWidthPixels = 0;
	};

	// 刃の接地点が画面のどこに、どれくらいの大きさで映るかを測る。
	// 仕様: timeは氷の場面内の時刻、stateはその時刻のカメラ。映らない点は数えて返す。
	// 意図: 足元が主役なので、刃が画面の端へ逃げたり小さくなり過ぎたりしたら気付けるようにする。
	IceContactFraming MeasureIceContactFraming(float time, const CameraState& state)
	{

		using namespace DirectX;
		IceContactFraming result;
		Camera camera;
		camera.SetState(state);
		const XMMATRIX view = camera.ViewMatrix();
		const XMMATRIX viewProjection = view * camera.ProjectionMatrix(16.0f / 9.0f);
		const XMMATRIX cameraWorld = XMMatrixInverse(nullptr, view);
		const XMVECTOR worldRight = XMVectorSet(XMVectorGetX(cameraWorld.r[0]), 0,
			XMVectorGetZ(cameraWorld.r[0]), 0);
		const float horizontalLength = XMVectorGetX(XMVector3Length(worldRight));
		const bool validRight = std::isfinite(horizontalLength) && horizontalLength > .0001f;
		const XMVECTOR halfPatch = validRight ? worldRight * (.25f / horizontalLength) : XMVectorZero();
		const auto project = [&](FXMVECTOR point, XMFLOAT2& ndc)
		{
			const XMVECTOR clip = XMVector4Transform(XMVectorSetW(point, 1), viewProjection);
			const float w = XMVectorGetW(clip);


			if (!std::isfinite(w) || w <= .0001f) return false;
			ndc = { XMVectorGetX(clip) / w, XMVectorGetY(clip) / w };
			return std::isfinite(ndc.x) && std::isfinite(ndc.y);
		};
		const auto pose = EvaluateIceContacts(time);
		for (std::size_t blade = 0; blade < pose.bladeContacts.size(); ++blade)
		{
			if (!IceBladeTouches(time, blade)) continue;
			++result.activeContacts;
			const XMVECTOR contact = XMLoadFloat3(&pose.bladeContacts[blade]);
			XMFLOAT2 center{}, left{}, right{};
			if (!project(contact, center))
			{
				++result.invalidProjections;
				continue;
			}
			result.maxAbsNdcX = std::max(result.maxAbsNdcX, std::abs(center.x));
			result.maxAbsNdcY = std::max(result.maxAbsNdcY, std::abs(center.y));
			if (!validRight || !project(contact - halfPatch, left) || !project(contact + halfPatch, right))
			{
				++result.invalidProjections;
				continue;
			}
			const float widthPixels = (right.x - left.x) * 640.0f;
			const float heightPixels = (right.y - left.y) * 360.0f;
			const float width = std::hypot(widthPixels, heightPixels);
			if (!std::isfinite(width))
			{
				++result.invalidProjections;
				continue;
			}
			result.minPatchWidthPixels = result.activeContacts == 1 ? width :
				std::min(result.minPatchWidthPixels, width);
		}
		if (result.invalidProjections > 0) result.minPatchWidthPixels = 0;
		return result;
	}

	// 氷の軌道・跡・跳躍・カメラの約束をまとめて確かめる。1つでも違えばfalse。
	// 前提: 基準値は決めた画そのもの。画を意図して変えたら基準も一緒に見直す。
	bool IceSceneContract()
	{



		for(const auto& reference:IceContactReferences)
		{
			const auto pose=EvaluateIceContacts(reference.time);
			const std::array<DirectX::XMFLOAT3,4> actual{pose.position,pose.forward,pose.bladeContacts[0],pose.bladeContacts[1]};
			for(std::size_t part=0;part<actual.size();++part)
			{
				const auto value=actual[part];
				if(std::abs(value.x-reference.values[part*3])>.0002f ||
					std::abs(value.y-reference.values[part*3+1])>.0002f ||
					std::abs(value.z-reference.values[part*3+2])>.0002f)return false;
			}
			for(std::size_t blade=0;blade<pose.bladeContacts.size();++blade)
				if(IceBladeTouches(reference.time,blade)!=reference.touches[blade] ||
					std::abs(IceContactPressure(reference.time,blade)-reference.pressure[blade])>.0002f)return false;
		}


		const auto localContact=[](float time,std::size_t blade)
		{
			const auto pose=EvaluateIceContacts(time);
			const auto contact=pose.bladeContacts[blade];
			const float x=contact.x-pose.position.x,z=contact.z-pose.position.z;
			return DirectX::XMFLOAT3{x*pose.forward.z-z*pose.forward.x,contact.y,
				x*pose.forward.x+z*pose.forward.z};
		};
		for(const auto& stroke:IceStrokes)
		{
			const float sign=stroke.blade==0?-1.0f:1.0f;
			const float pushMid=(stroke.start+stroke.pushEnd)*.5f;
			const float recoveryMid=(stroke.pushEnd+stroke.recoverEnd)*.5f;
			const auto start=localContact(stroke.start,stroke.blade);
			const auto pushing=localContact(pushMid,stroke.blade);
			const auto open=localContact(stroke.pushEnd,stroke.blade);
			const auto recovering=localContact(recoveryMid,stroke.blade);
			const auto returned=localContact(stroke.recoverEnd,stroke.blade);
			if(std::abs(start.x-sign*IceGlideHalfSpacing)>.0002f ||
				std::abs(pushing.x-sign*(IceGlideHalfSpacing+IceStrokeOutward*.5f))>.0002f ||
				std::abs(open.x-sign*(IceGlideHalfSpacing+IceStrokeOutward))>.0002f ||
				std::abs(recovering.x-pushing.x)>.0002f ||
				std::abs(returned.x-start.x)>.0002f ||
				std::abs(recovering.y-IceContactHeight-IceStrokeRecoveryHeight)>.0002f ||
				!IceBladeTouches(stroke.start,stroke.blade) || !IceBladeTouches(stroke.pushEnd,stroke.blade) ||
				IceBladeTouches(recoveryMid,stroke.blade) || !IceBladeTouches(recoveryMid,1-stroke.blade) ||
				!IceBladeTouches(stroke.recoverEnd,stroke.blade) ||
				IceContactPressure(pushMid,stroke.blade)<IceStrokePressure-.0002f ||
				IceContactPressure(recoveryMid,stroke.blade)!=0)return false;
			for(const auto contact:{start,pushing,open,recovering,returned})
				if(std::abs(contact.z-IceGlideForwardOffset)>.0002f)return false;
		}
		for (const float time : {0.0f,3.0f,8.0f,17.2f})
		{
			const auto scene=EvaluateScene(CinematicStage::Ice,time);
			if (!scene.iceScene || std::any_of(scene.objects.begin(),scene.objects.end(),
				[](const auto& object) {return object.stableId>=200 && object.stableId<=225;})) return false;
		}
		const auto early=BuildIceTrail(3.0f),later=BuildIceTrail(17.2f);
		if (early.vertices.empty() || later.vertices.size()<=early.vertices.size() ||
			later.indices.size()<=early.indices.size()) return false;
		const auto completeTrail=BuildIceTrail(IceTrailLifetime);
		if(completeTrail.vertices.size()>MaxIceTrailVertices || completeTrail.indices.size()>MaxIceTrailIndices)return false;
		for(const auto& vertex:completeTrail.vertices)
			if(std::abs(vertex.position.y-IceContactHeight)>.00001f)return false;


		for (size_t index=0;index<early.vertices.size();++index)
		{
			const auto a=early.vertices[index].position,b=later.vertices[index].position;
			if (a.x!=b.x || a.y!=b.y || a.z!=b.z || early.vertices[index].uv.y!=later.vertices[index].uv.y) return false;
		}
		const auto takeoff=BuildIceTrail(IceJumpTakeoff),airborne=BuildIceTrail(IceJumpLanding-.05f);
		if (takeoff.vertices.size()!=airborne.vertices.size() || takeoff.indices!=airborne.indices) return false;
		for(size_t index=0;index<takeoff.vertices.size();++index)
		{
			const auto a=takeoff.vertices[index].position,b=airborne.vertices[index].position;
			if(a.x!=b.x || a.y!=b.y || a.z!=b.z)return false;
		}
		const auto apex=EvaluateIceContacts((IceJumpTakeoff+IceJumpLanding)*.5f);
		const auto launch=EvaluateIceContacts(IceJumpTakeoff);
		const float halfFlight=(IceJumpLanding-IceJumpTakeoff)*.5f;
		if(std::abs(apex.position.x-launch.position.x-launch.velocity.x*halfFlight)>.00001f ||
			std::abs(apex.position.z-launch.position.z-launch.velocity.z*halfFlight)>.00001f)return false;
		if (apex.bladeContacts[0].y<.65f || apex.bladeContacts[1].y<.65f ||
			IceBladeTouches(12.2f,0) || IceBladeTouches(12.2f,1) ||
			IceBladeTouches(IceJumpLanding,0) || !IceBladeTouches(IceJumpLanding,1) ||
			IceContactPressure(IceJumpLanding,1)<.99f ||
			IceBladeTouches(14.0f,0) || !IceBladeTouches(14.0f,1) || !IceBladeTouches(14.1f,0) ||
			BuildIceTrail(IceJumpLanding+.1f).vertices.size()<=airborne.vertices.size())return false;





		constexpr unsigned framingSamplesPerSecond=240;
		constexpr unsigned lastFramingSample=4272;  
		constexpr float maximumContactNdc=.85f;
		constexpr float minimumContactPatchPixels=160.0f;
		constexpr float maximumContactFocusDistance=1.8f;
		constexpr float minimumIceCameraHeight=.25f;
		for(unsigned sample=0;sample<=lastFramingSample;++sample)
		{
			const float time=static_cast<float>(sample)/framingSamplesPerSecond;
			const auto state=EvaluateIceCamera(time);
			const auto framing=MeasureIceContactFraming(time,state);
			if(framing.activeContacts==0)continue;
			if(framing.invalidProjections>0 || framing.maxAbsNdcX>maximumContactNdc ||
				framing.maxAbsNdcY>maximumContactNdc || framing.minPatchWidthPixels<minimumContactPatchPixels ||
				!std::isfinite(state.focusDistance) || state.focusDistance<=0 ||
				state.focusDistance>maximumContactFocusDistance || !std::isfinite(state.position[1]) ||
				state.position[1]<minimumIceCameraHeight)return false;
		}



		for(unsigned sample=1;sample<18*framingSamplesPerSecond;++sample)
		{
			const float time=static_cast<float>(sample)/framingSamplesPerSecond;
			if(time>=IcePrepareJumpOffsets && time<=IceResumeGlideEnd)continue;
			constexpr float step=1.0f/framingSamplesPerSecond;
			const auto pose=EvaluateIceContacts(time);
			const auto before=EvaluateIceContacts(time-step),after=EvaluateIceContacts(time+step);
			const float centerSpeed=std::hypot(pose.velocity.x,pose.velocity.z);
			for(std::size_t blade=0;blade<pose.bladeContacts.size();++blade)
			{
				if(!IceBladeTouches(time,blade))continue;
				const auto a=before.bladeContacts[blade],b=after.bladeContacts[blade];
				const float progress=((b.x-a.x)*pose.forward.x+(b.z-a.z)*pose.forward.z)/(2*step);
				if(!std::isfinite(progress) || progress<centerSpeed*.6f)return false;
			}
		}


		for(const float time : {IceJumpLanding,12.75f,13.1f})
		{
			Camera camera;
			const auto state=EvaluateIceCamera(time);
			camera.SetState(state);
			const auto contact=EvaluateIceContacts(time).bladeContacts[1];
			const auto projected=DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&contact),
				camera.ViewMatrix()*camera.ProjectionMatrix(16.0f/9.0f));
			if(std::abs(DirectX::XMVectorGetX(projected))>.25f ||
				std::abs(DirectX::XMVectorGetY(projected))>.25f || state.focusDistance>1.3f ||
				state.position[1]<.15f)return false;
		}
		CinematicSequence shot;shot.Start();
		const float initialDof=shot.CurrentFrame().postProcess.dofStrength;
		shot.SeekBy(17.0f);
		const auto frame=shot.CurrentFrame();
		return frame.stage==CinematicStage::Ice && frame.style.clearColor[2]<.01f &&
			frame.postProcess.whiteBlend<.05f && initialDof<=1.501f &&
			frame.postProcess.dofStrength<=initialDof+.001f;
	}

	// 森林カメラが基準の軌道からずれていないかを見る。川辺を進む感じは毎回同じでいてほしい。
	bool ForestCameraContract()
	{
		using namespace DirectX;

		constexpr float positionTolerance = .0002f;
		for (const auto& reference : ForestCameraReferences)
		{
			const auto state = EvaluateForestCamera(reference.time);
			for (unsigned axis = 0; axis < 3; ++axis)
				if (!std::isfinite(state.position[axis]) ||
					std::abs(state.position[axis] - reference.eye[axis]) > positionTolerance) return false;
			for (const float component : state.rotation)
				if (!std::isfinite(component)) return false;
			if (!std::isfinite(state.focusDistance) ||
				std::abs(state.focusDistance - reference.focus) > positionTolerance ||
				state.fovDegrees != ForestCameraFovDegrees || state.aperture != ForestCameraAperture) return false;
			const auto rotation = XMVectorSet(state.rotation[0], state.rotation[1], state.rotation[2], state.rotation[3]);
			if (std::abs(XMVectorGetX(XMVector4Length(rotation)) - 1.0f) > .00002f) return false;
			const auto eye = XMVectorSet(state.position[0], state.position[1], state.position[2], 0);
			const auto target = eye + XMVector3Rotate(XMVectorSet(0, 0, state.focusDistance, 0), rotation);
			const auto expected = XMVectorSet(reference.target[0], reference.target[1], reference.target[2], 0);
			if (XMVectorGetX(XMVector3Length(target - expected)) > positionTolerance) return false;
		}
		return true;
	}
}

// ---- 時間軸の自己テスト ----
// 仕様: 窓を開かずに、場面切替・一時停止・シーク・雷・音の約束を確かめる。
// 戻り値: 0なら合格。失敗は番号で返す。どの約束が壊れたか追えるようにするため。
// 前提: 描画はしない。画の確認は各場面の自己テスト側。
int RunSequenceSelfTest()
{

	// 境目の直前と直後を比べる。一周した時は、次の森林の先頭から始まる。
	constexpr double cloudStart = App::TitleForestSeconds;
	constexpr double stormStart = cloudStart + App::TitleCloudSeconds;
	constexpr double loopEnd = App::TitleLoopSeconds;
	constexpr double oneFrame = 1.0 / 60.0;
	if (App::EvaluateTitleFrame(cloudStart - oneFrame).stage != CinematicStage::Forest ||
		App::EvaluateTitleFrame(cloudStart).stage != CinematicStage::Cloud ||
		App::EvaluateTitleFrame(stormStart - oneFrame).stage != CinematicStage::Cloud ||
		App::EvaluateTitleFrame(stormStart).stage != CinematicStage::Storm ||
		App::EvaluateTitleFrame(loopEnd - oneFrame).stage != CinematicStage::Storm ||
		App::EvaluateTitleFrame(loopEnd).stage != CinematicStage::Forest) return 53;

	// 雲海から嵐へは空を見せたままつなぎ、森林に戻る時だけ黒で隠す。
	if (App::EvaluateTitleFrame(stormStart - oneFrame).postProcess.blackBlend != 0 ||
		App::EvaluateTitleFrame(stormStart).postProcess.blackBlend != 0 ||
		App::EvaluateTitleFrame(loopEnd).postProcess.blackBlend != 1) return 54;

	// 前進と斜め移動で、同じ時間に進む距離が変わらないことを確認する。
	CameraState origin{};
	origin.rotation = {0, 0, 0, 1};
	FreeCamera camera;
	camera.Anchor(origin);
	camera.Move(0, 0, 1, 0.02f, false);
	const float straightDistance = camera.State().position[2];
	camera.Anchor(origin);
	camera.Move(1, 0, 1, 0.02f, false);
	const auto diagonal = camera.State().position;
	const float diagonalDistance = std::hypot(diagonal[0], diagonal[2]);
	if (std::abs(straightDistance - 0.06f) > 0.00001f ||
		std::abs(diagonalDistance - straightDistance) > 0.00001f) return 55;

	// 1秒止まっても、一歩は通常速度の0.05秒分（0.15）までに収まる。
	camera.Anchor(origin);
	camera.Move(0, 0, 1, 1.0f, false);
	if (std::abs(camera.State().position[2] - 0.15f) > 0.00001f) return 56;

	if (!IceSceneContract()) return 32;
	if (!ForestCameraContract()) return 47;
	for (std::size_t index = 0; index < LightningEvents::Events.size(); ++index)
	{
		const auto& event = LightningEvents::Events[index];
		if (event.time < 54 || event.time + .65f >= 72 || LightningEvents::DistanceMetres(event) <= 0) return 49;
		for (std::size_t previous = 0; previous < index; ++previous)
			if (event.id == LightningEvents::Events[previous].id) return 49;
		const auto strike = LightningEvents::Evaluate(event.time + .02f);
		const float expectedWhite = index + 1 == LightningEvents::Events.size() ? 1.0f : 0.0f;
		if (strike.eventIndex != index || strike.flash <= 0 || strike.bolt <= 0 ||
			strike.whiteBlend != expectedWhite || LightningEvents::Evaluate(event.time + .11f).whiteBlend != 0 ||
			LightningEvents::Evaluate(event.time - .001f).flash != 0 ||
			LightningEvents::Evaluate(event.time + .66f).flash != 0) return 50;
		const auto bolt = LightningEvents::BuildBolt(event);
		const auto repeated = LightningEvents::BuildBolt(event);
		if (bolt.count != 49 || bolt.count > LightningEvents::MaxSegments || bolt.count != repeated.count) return 51;
		for (unsigned segment = 0; segment < bolt.count; ++segment)
		{
			const auto& a = bolt.segments[segment];
			const auto& b = repeated.segments[segment];
			if (!std::isfinite(a.start.x + a.start.y + a.start.z + a.end.x + a.end.y + a.end.z) ||
				a.start.w <= 0 || a.end.w <= 0 || a.end.w > 1 ||
				a.start.x != b.start.x || a.start.y != b.start.y || a.start.z != b.start.z || a.start.w != b.start.w ||
				a.end.x != b.end.x || a.end.y != b.end.y || a.end.z != b.end.z || a.end.w != b.end.w) return 51;
		}
		for (unsigned branch = 0; branch < LightningEvents::BranchRoots.size(); ++branch)
		{
			const auto& root = bolt.segments[LightningEvents::BranchRoots[branch] - 1].end;
			const auto& first = bolt.segments[LightningEvents::TrunkSegments + LightningEvents::BranchSegments * branch].start;
			if (root.x != first.x || root.y != first.y || root.z != first.z) return 51;
		}
		CinematicSequence lightningSequence;
		lightningSequence.Start(); lightningSequence.SeekBy(event.time + .02f);
		const auto initial = lightningSequence.CurrentFrame();
		lightningSequence.TogglePause(); lightningSequence.Update(2);
		const auto paused = lightningSequence.CurrentFrame();
		if (initial.elapsed != paused.elapsed || initial.postProcess.exposureEv != paused.postProcess.exposureEv ||
			initial.postProcess.bloomIntensity != paused.postProcess.bloomIntensity ||
			initial.postProcess.whiteBlend != paused.postProcess.whiteBlend) return 52;
		lightningSequence.SeekBy(1); lightningSequence.SeekBy(-1);
		const auto restored = lightningSequence.CurrentFrame();
		if (std::abs(initial.postProcess.exposureEv - restored.postProcess.exposureEv) > .0001f ||
			std::abs(initial.postProcess.bloomIntensity - restored.postProcess.bloomIntensity) > .0001f) return 52;
		lightningSequence.Replay(); lightningSequence.SeekBy(event.time + .02f);
		if (initial.postProcess.whiteBlend != lightningSequence.CurrentFrame().postProcess.whiteBlend) return 52;
	}
	if (LightningEvents::Evaluate(std::numeric_limits<float>::quiet_NaN()).flash != 0) return 50;

	const auto sameCamera = [](const CameraState& first, const CameraState& second)
	{
		return first.position == second.position && first.rotation == second.rotation &&
			first.fovDegrees == second.fovDegrees && first.focusDistance == second.focusDistance &&
			first.aperture == second.aperture;
	};
	const auto forestStart = EvaluateForestCamera(0);
	for (const float time : {-1.0f, std::numeric_limits<float>::quiet_NaN(),
		std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()})
		if (!sameCamera(EvaluateForestCamera(time), forestStart)) return 48;
	if (!sameCamera(EvaluateForestCamera(ForestCameraDuration + 1),
		EvaluateForestCamera(ForestCameraDuration))) return 48;
	struct CameraBoundary
	{
		CameraState (*previous)(float);
		CameraState (*next)(float);
		float sequenceTime;
		CinematicStage stage;
	};
	const std::array<CameraBoundary, 3> boundaries{{
		{EvaluateForestCamera, EvaluateCloudCamera, 36.0f, CinematicStage::Cloud},
		{EvaluateCloudCamera, EvaluateStormCamera, 54.0f, CinematicStage::Storm},
		{EvaluateStormCamera, EvaluateAfterStormCamera, 72.0f, CinematicStage::AfterStorm}
	}};
	constexpr float cameraStep = 0.01f;
	for (const auto& boundary : boundaries)
	{
		const CameraState end = boundary.previous(CinematicSequence::SceneDuration);
		const CameraState start = boundary.next(0.0f);
		if (!sameCamera(end, start)) return 26;
		const CameraState before = boundary.previous(CinematicSequence::SceneDuration - cameraStep);
		const CameraState after = boundary.next(cameraStep);
		for (size_t axis = 0; axis < 3; ++axis)
		{
			const float incoming = (end.position[axis] - before.position[axis]) / cameraStep;
			const float outgoing = (after.position[axis] - start.position[axis]) / cameraStep;
			if (!std::isfinite(incoming) || !std::isfinite(outgoing) || std::abs(incoming - outgoing) > 0.015f) return 28;
		}
		for (size_t axis = 0; axis < 4; ++axis)
		{
			const float incoming = (end.rotation[axis] - before.rotation[axis]) / cameraStep;
			const float outgoing = (after.rotation[axis] - start.rotation[axis]) / cameraStep;
			if (!std::isfinite(incoming) || !std::isfinite(outgoing) || std::abs(incoming - outgoing) > 0.001f) return 27;
		}
		if (std::abs((after.focusDistance - start.focusDistance) / cameraStep -
			(end.focusDistance - before.focusDistance) / cameraStep) > 0.3f) return 29;
		CinematicSequence dispatch;
		dispatch.Start();
		dispatch.SeekBy(boundary.sequenceTime);
		if (dispatch.CurrentFrame().stage != boundary.stage || !sameCamera(dispatch.CurrentFrame().camera, start)) return 30;
	}
	CinematicSequence finalCamera;
	finalCamera.Start();
	finalCamera.SeekBy(87.0f);
	if (finalCamera.CurrentFrame().postProcess.blackBlend != 0) return 98;
	finalCamera.SeekBy(1.5f);
	if (finalCamera.CurrentFrame().postProcess.blackBlend != .5f) return 98;
	finalCamera.SeekBy(1.5f);
	if (finalCamera.CurrentFrame().stage != CinematicStage::End ||
		!sameCamera(finalCamera.CurrentFrame().camera, EvaluateAfterStormCamera(CinematicSequence::SceneDuration))) return 31;
	if (finalCamera.CurrentFrame().postProcess.blackBlend != 1) return 98;
	finalCamera.Replay();
	if (finalCamera.CurrentFrame().postProcess.blackBlend != 0) return 98;
	CinematicSequence preview;
	preview.SetForestOnly(true);
	preview.Start();
	auto forestFrame = preview.CurrentFrame();
	if (!preview.ForestOnly() || forestFrame.stage != CinematicStage::Forest ||
		forestFrame.elapsed != 18.0f || forestFrame.stageTime != 0 || !forestFrame.playing ||
		forestFrame.postProcess.whiteBlend != 0 || forestFrame.postProcess.blackBlend != 0) return 32;
	const AudioTrack previewAudio;
	const auto forestMix=AudioTrack::Cues[1];
	const auto hasForestAudio=[&](const SequenceFrame& frame)
	{
		const auto mix=previewAudio.Evaluate(frame);
		return mix.bgm==0 && mix.ice==0 && mix.wind==forestMix.wind &&
			std::isfinite(mix.river) && mix.river>0 && mix.river<=forestMix.river && mix.rain==0;
	};
	if (!hasForestAudio(forestFrame)) return 44;
	preview.Update(17.9f);
	const auto beforeWrap = preview.CurrentFrame();
	preview.Update(.25f);
	forestFrame = preview.CurrentFrame();
	if (forestFrame.stage != CinematicStage::Forest || std::abs(forestFrame.stageTime-.15f)>.00001f ||
		forestFrame.historyRevision <= beforeWrap.historyRevision || forestFrame.postProcess.whiteBlend != 0) return 33;
	preview.Update(54.0f);
	if (std::abs(preview.CurrentFrame().stageTime-.15f)>.00001f) return 34;
	preview.TogglePause();
	const auto pausedForest = preview.CurrentFrame();
	preview.Update(90.0f);
	if (preview.CurrentFrame().elapsed != pausedForest.elapsed ||
		preview.CurrentFrame().historyRevision != pausedForest.historyRevision) return 35;
	preview.SeekBy(-1000.0f);
	if (preview.CurrentFrame().elapsed != 18.0f || preview.CurrentFrame().playing) return 36;
	preview.SeekBy(1000.0f);
	if (preview.CurrentFrame().stage != CinematicStage::Forest ||
		preview.CurrentFrame().elapsed != std::nextafter(36.0f,18.0f) || preview.CurrentFrame().playing) return 37;
	if (!hasForestAudio(preview.CurrentFrame())) return 45;
	CinematicSequence audioFilm;
	audioFilm.Start(); audioFilm.SeekBy(18);
	if (previewAudio.Evaluate(audioFilm.CurrentFrame()).ice<=0) return 46;
	preview.Replay();
	if (preview.CurrentFrame().elapsed != 18.0f || !preview.CurrentFrame().playing) return 38;
	const auto finiteForest = preview.CurrentFrame();
	for (const float invalid : { std::numeric_limits<float>::quiet_NaN(),
		std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() })
	{
		preview.Update(invalid);
		preview.SeekBy(invalid);
	}
	if (preview.CurrentFrame().elapsed != finiteForest.elapsed ||
		preview.CurrentFrame().historyRevision != finiteForest.historyRevision) return 39;
	preview.Update(std::numeric_limits<float>::max());
	forestFrame = preview.CurrentFrame();
	if (!std::isfinite(forestFrame.elapsed) || forestFrame.elapsed < 18 || forestFrame.elapsed >= 36 ||
		forestFrame.stage != CinematicStage::Forest) return 40;
	preview.SetForestOnly(false);
	if (preview.ForestOnly() || preview.CurrentFrame().stage != CinematicStage::Title) return 41;
	preview.Start(); preview.Update(CinematicSequence::TotalDuration);
	if (preview.CurrentFrame().stage != CinematicStage::End || preview.CurrentFrame().playing) return 42;
	CinematicSequence finiteFilm;
	finiteFilm.Start(); finiteFilm.Update(std::numeric_limits<float>::quiet_NaN());
	finiteFilm.SeekBy(std::numeric_limits<float>::infinity());
	if (finiteFilm.CurrentFrame().elapsed != 0 || finiteFilm.CurrentFrame().stage != CinematicStage::Ice) return 43;
	Track<float> testTrack;
	testTrack.AddKey({10.0f, 10.0f, InterpolationMode::Linear});
	testTrack.AddKey({0.0f, 0.0f, InterpolationMode::SmoothStep});
	if (std::abs(testTrack.Evaluate(5.0f) - 5.0f) > 0.001f)
	{
		return 20;
	}
	CinematicSequence sequence;
	CinematicSequence transition;
	transition.Start();
	transition.SeekBy(17.99f);
	if (transition.CurrentFrame().stage != CinematicStage::Ice || transition.CurrentFrame().postProcess.whiteBlend < 0.999f) return 23;
	transition.SeekBy(0.02f);
	if (transition.CurrentFrame().stage != CinematicStage::Forest || transition.CurrentFrame().postProcess.whiteBlend < 0.999f) return 24;
	transition.SeekBy(1.5f);
	if (transition.CurrentFrame().postProcess.whiteBlend != 0) return 25;
	if (sequence.CurrentFrame().stage != CinematicStage::Title)
	{
		return 10;
	}
	sequence.Update(30.0f);
	if (sequence.CurrentFrame().stage != CinematicStage::Title)
	{
		return 11;
	}
	sequence.Start();
	sequence.Update(3.0f);
	const CameraState selectedCamera = sequence.CurrentFrame().camera;
	const PostProcessState selectedPost = sequence.CurrentFrame().postProcess;
	sequence.SeekBy(2.0f);
	sequence.SeekBy(-2.0f);
	const CameraState restoredCamera = sequence.CurrentFrame().camera;
	const PostProcessState restoredPost = sequence.CurrentFrame().postProcess;
	if (selectedPost.exposureEv != restoredPost.exposureEv ||
		selectedPost.bloomIntensity != restoredPost.bloomIntensity ||
		selectedPost.colorTint != restoredPost.colorTint || selectedPost.vignette != restoredPost.vignette)
		return 22;
	if (selectedCamera.position != restoredCamera.position ||
		selectedCamera.rotation != restoredCamera.rotation ||
		std::abs(selectedCamera.fovDegrees - restoredCamera.fovDegrees) > 0.001f ||
		std::abs(selectedCamera.focusDistance - restoredCamera.focusDistance) > 0.001f ||
		std::abs(selectedCamera.aperture - restoredCamera.aperture) > 0.001f)
	{
		return 21;
	}
	sequence.SeekBy(CinematicSequence::SceneDuration - 3.0f + 0.01f);
	sequence.Update(0.01f);
	if (sequence.CurrentFrame().stage != CinematicStage::Forest)
	{
		return 12;
	}
	sequence.TogglePause();
	const float pausedTime = sequence.CurrentFrame().elapsed;
	sequence.Update(2.0f);
	if (sequence.CurrentFrame().elapsed != pausedTime)
	{
		return 13;
	}
	sequence.SeekBy(CinematicSequence::SceneDuration);
	if (sequence.CurrentFrame().stage != CinematicStage::Cloud)
	{
		return 14;
	}
	sequence.TogglePause();
	sequence.Update(CinematicSequence::SceneDuration);
	if (sequence.CurrentFrame().stage != CinematicStage::Storm)
	{
		return 15;
	}
	sequence.SeekBy(CinematicSequence::SceneDuration);
	if (sequence.CurrentFrame().stage != CinematicStage::AfterStorm)
	{
		return 16;
	}
	sequence.SeekBy(CinematicSequence::SceneDuration);
	if (sequence.CurrentFrame().stage != CinematicStage::End || sequence.CurrentFrame().playing)
	{
		return 17;
	}
	sequence.Replay();
	if (sequence.CurrentFrame().stage != CinematicStage::Ice || !sequence.CurrentFrame().playing)
	{
		return 18;
	}
	sequence.ResetToTitle();
	return sequence.CurrentFrame().stage == CinematicStage::Title ? 0 : 19;
}

// ---- 森林の自己テスト ----
// 森林だけを繰り返し再生し、巻き戻しで履歴が古いまま残らないかと、カメラが跳ばないかを見る。
// 仕様: renderer/sequenceは借り物。evidenceへ画像と計測と要約を残す。
// 失敗時: 例外。要約は最初に未完了として書くので、途中で落ちても合格に見えない。
void RunForestPreviewSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence)
{
	const auto require = [](bool valid,const char* message)
	{
		if (!valid) throw std::runtime_error(message);
	};

	const auto reportPath = evidence/L"forest-preview.json";
	{
		std::ofstream pending(reportPath);
		require(static_cast<bool>(pending),"Could not create the Forest preview report.");
		pending << "{\n  \"status\": \"running\"\n}\n";
		pending.close();
		require(static_cast<bool>(pending),"Could not initialize the Forest preview report.");
	}
	sequence.SetForestOnly(true);
	sequence.Start();
	unsigned loops=0;
	float capturedTime=0;
	for (unsigned index=0;index<128;++index)
	{
		MSG pending{};
		while (PeekMessageW(&pending,nullptr,0,0,PM_REMOVE))
		{
			if (pending.message==WM_QUIT) throw std::runtime_error("The Forest preview test closed before completion.");
			TranslateMessage(&pending); DispatchMessageW(&pending);
		}
		const auto previous=sequence.CurrentFrame();
		sequence.Update(.3f);
		const auto frame=sequence.CurrentFrame();
		require(frame.stage==CinematicStage::Forest && frame.elapsed>=18 && frame.elapsed<36 &&
			frame.playing && frame.postProcess.whiteBlend==0,"The Forest preview left its isolated interval.");
		if (frame.elapsed<previous.elapsed)
		{
			require(frame.historyRevision>previous.historyRevision,"A Forest loop reused old temporal history.");
			++loops;
		}
		renderer.Render(frame);
		renderer.CollectProfileResults();
		if (index==12)
		{
			renderer.CaptureFrameToPng((evidence/L"forest-preview.png").c_str());
			capturedTime=frame.elapsed;
		}
		if (index%32==31) renderer.ValidateGpu();
	}
	renderer.CollectProfileResults(true);
	renderer.ValidateGpu();
	require(loops==2,"The Forest preview test did not cover two complete wraps.");



	std::filesystem::create_directories(evidence/L"forest-adjacent");
	std::filesystem::create_directories(evidence/L"creek-adjacent");
	constexpr unsigned fineFrames = 18 * 60;
	constexpr unsigned creekStart = 435, ascentStart = 810, adjacentCount = 32;
	constexpr std::array<unsigned, 6> shotFrames{{0, 210, 450, 630, 840, 1050}};
	unsigned adjacentFrames = 0, creekFrames = 0, shotCaptures = 0;
	sequence.Start();
	const auto fineHistory = sequence.CurrentFrame().historyRevision;
	auto previousFine = sequence.CurrentFrame();
	std::vector<GpuProfiler::Result> fineProfiles;
	auto collectFineProfiles=[&](bool wait=false) {
		auto results=renderer.CollectProfileResults(wait);
		fineProfiles.insert(fineProfiles.end(),std::make_move_iterator(results.begin()),std::make_move_iterator(results.end()));
	};
	for (unsigned index = 0; index < fineFrames; ++index)
	{
		MSG pending{};
		while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
		{
			if (pending.message == WM_QUIT) throw std::runtime_error("The fine Forest sweep closed before completion.");
			TranslateMessage(&pending); DispatchMessageW(&pending);
		}
		const float elapsed = CinematicSequence::SceneDuration + static_cast<float>(index) / 60.0f;
		if (index) sequence.Update(elapsed - previousFine.elapsed);
		const auto frame = sequence.CurrentFrame();
		require(frame.stage == CinematicStage::Forest && frame.playing && frame.forestOnly &&
			std::abs(frame.elapsed - elapsed) < .00001f && frame.postProcess.whiteBlend == 0,
			"The fine Forest sweep left its continuous isolated interval.");
		require(frame.historyRevision == fineHistory, "The fine Forest sweep reset temporal history.");
		float movementSquared = 0, rotationDot = 0;
		for (unsigned axis = 0; axis < 3; ++axis)
		{
			const float delta = frame.camera.position[axis] - previousFine.camera.position[axis];
			movementSquared += delta * delta;
		}
		for (unsigned axis = 0; axis < 4; ++axis)
			rotationDot += frame.camera.rotation[axis] * previousFine.camera.rotation[axis];
		require(std::isfinite(movementSquared) && movementSquared <= .12f * .12f &&
			std::isfinite(rotationDot) && std::abs(rotationDot) >= .9998f,
			"The fine Forest camera has an unexpected adjacent-frame jump.");
		renderer.Render(frame);
		collectFineProfiles();
		const bool creek = index >= creekStart && index < creekStart + adjacentCount;
		const bool ascent = index >= ascentStart && index < ascentStart + adjacentCount;
		if (creek || ascent)
		{
			const auto name = L"frame-" + std::to_wstring(index) + L".png";
			const auto folder = creek ? L"creek-adjacent" : L"forest-adjacent";
			renderer.CaptureFrameToPng((evidence/folder/name).c_str());
			if (creek) ++creekFrames;
			else ++adjacentFrames;
		}
		if (std::find(shotFrames.begin(), shotFrames.end(), index) != shotFrames.end())
		{
			const auto name = L"forest-shot-" + std::to_wstring(index) + L".png";
			renderer.CaptureFrameToPng((evidence/name).c_str());
			++shotCaptures;
		}
		if (index % 60 == 59) renderer.ValidateGpu();
		previousFine = frame;
	}
	collectFineProfiles(true);
	renderer.ValidateGpu();
	require(fineProfiles.size()==fineFrames,"The Forest sweep lost GPU profile frames.");
	std::ofstream timings(evidence/L"forest-sweep.csv");
	timings.imbue(std::locale::classic());
	timings<<"frame,sequence_time_s,width,height,cpu_record_ms,gpu_available,gpu_frame_ms\n";
	for(const auto& sample:fineProfiles) {
		const auto& m=sample.metadata;
		timings<<std::setprecision(10)<<m.frameNumber<<','<<m.sequenceTime<<','<<m.width<<','<<m.height<<','
			<<m.cpuRecordMs<<','<<(sample.gpuAvailable?1:0)<<',';
		if(sample.gpuAvailable)timings<<sample.gpuFrameMs;
		timings<<'\n';
	}
	timings.close();require(static_cast<bool>(timings),"Could not save the Forest GPU sweep.");
	require(adjacentFrames == adjacentCount && creekFrames == adjacentCount && shotCaptures == shotFrames.size(),
		"The fine Forest image evidence is incomplete.");
	std::ofstream report(reportPath);
	require(static_cast<bool>(report),"Could not finish the Forest preview report.");
	report.imbue(std::locale::classic());
	report << "{\n  \"schema_version\": 1,\n  \"status\": \"pass\",\n"
#if defined(_DEBUG)
		<< "  \"build_configuration\": \"Debug\",\n"
#else
		<< "  \"build_configuration\": \"Release\",\n"
#endif
		<< "  \"rendered_frames\": 1208,\n  \"coarse_rendered_frames\": 128,\n  \"fine_rendered_frames\": 1080,\n"
		<< "  \"coarse_clock_step_s\": 0.3,\n  \"fine_clock_step_s\": " << std::setprecision(10) << 1.0f/60.0f << ",\n"
		<< "  \"fine_local_start_s\": 0,\n  \"fine_local_end_s\": " << 1079.0f/60.0f << ",\n"
		<< "  \"adjacent_frames\": 32,\n  \"adjacent_frame_folder\": \"forest-adjacent\",\n"
		<< "  \"adjacent_local_start_s\": 13.5,\n  \"adjacent_local_end_s\": " << 841.0f/60.0f << ",\n"
		<< "  \"creek_adjacent_frames\": " << creekFrames << ",\n  \"creek_adjacent_frame_folder\": \"creek-adjacent\",\n"
		<< "  \"creek_adjacent_local_start_s\": " << creekStart / 60.0f
		<< ",\n  \"creek_adjacent_local_end_s\": " << (creekStart + adjacentCount - 1) / 60.0f << ",\n"
		<< "  \"shot_captures\": [\"forest-shot-0.png\", \"forest-shot-210.png\", \"forest-shot-450.png\", "
		<< "\"forest-shot-630.png\", \"forest-shot-840.png\", \"forest-shot-1050.png\"],\n"
		<< "  \"loop_count\": " << loops << ",\n"
		<< "  \"captured_sequence_time_s\": " << std::setprecision(9) << capturedTime << ",\n"
		<< "  \"capture\": \"forest-preview.png\",\n"
		<< "  \"notes\": [\"The coarse pass validates two Forest wraps; the fine pass renders one uninterrupted 60 Hz camera path with retained temporal history.\", "
		<< "\"Adjacent frames and shot stills require visual review; these tests do not measure displayed FPS or prove collision-free artwork.\"]\n}\n";
	report.close();
	require(static_cast<bool>(report),"Could not write the Forest preview result.");
}

// ---- 川の流れの自己テスト ----
// 時刻を止めたまま川の流れだけ進め、水の動きが途切れたり跳んだりしないかを見る。
// 仕様: speedは流れの速さ。evidenceへ連続した画像と要約を残す。失敗時は例外。
// 意図: 画面の下半分が川になる場面では、水の動きが画の勝敗を決める。
void RunWaterFlowSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence, float speed)
{
	const auto require=[](bool valid,const char* message) {if(!valid)throw std::runtime_error(message);};

	std::filesystem::create_directories(evidence/L"adjacent");
	const auto reportPath=evidence/L"water-flow.json";
	{
		std::ofstream pending(reportPath);
		require(static_cast<bool>(pending),"Could not create the water flow report.");
		pending << "{\n  \"status\": \"running\"\n}\n";
		pending.close();require(static_cast<bool>(pending),"Could not initialize the water flow report.");
	}
	sequence.Start();sequence.SeekBy(22.0f);sequence.TogglePause();
	const auto fixed=sequence.CurrentFrame();
	renderer.SetMotionBlurEnabled(false);renderer.SetDofEnabled(false);
	renderer.SetParticlesEnabled(false);renderer.SetWaterDebugView(0);
	renderer.SetWaterFlowSpeed(speed);
	unsigned frames=0,adjacent=0;
	const auto render=[&](float clock)
	{
		MSG pending{};
		while(PeekMessageW(&pending,nullptr,0,0,PM_REMOVE))
		{
			if(pending.message==WM_QUIT)throw std::runtime_error("The water flow test closed before completion.");
			TranslateMessage(&pending);DispatchMessageW(&pending);
		}
		const auto frame=sequence.CurrentFrame();
		require(frame.stage==CinematicStage::Forest && frame.elapsed==22 && !frame.playing &&
			frame.camera.position==fixed.camera.position && frame.camera.rotation==fixed.camera.rotation &&
			frame.historyRevision==fixed.historyRevision,"The water test moved its camera or global clock.");
		renderer.SetWaterClockOverride(clock);renderer.Render(frame);++frames;
		renderer.CollectProfileResults();
		if(frames%60==0)renderer.ValidateGpu();
	};
	const auto capture=[&](const std::wstring& name){renderer.CaptureFrameToPng((evidence/name).c_str());};
	for(unsigned index=0;index<=240;++index)
	{
		render(22.0f+static_cast<float>(index)/60.0f);
		if(index==0)capture(L"water-t0.png");
		if(index==60)capture(L"water-t1.png");
		if(index==120)capture(L"water-t2.png");
		if(index==240)capture(L"water-t4.png");
		if(index>=120 && index<152)
		{
			std::wostringstream name;name<<L"adjacent/frame-"<<std::setw(3)<<std::setfill(L'0')<<adjacent++<<L".png";
			capture(name.str());
		}
	}
	renderer.SetWaterDebugView(4);
	render(22);capture(L"water-normal-22.png");render(26);capture(L"water-normal-26.png");
	renderer.SetWaterDebugView(0);renderer.SetWaterFlowSpeed(0);
	render(22);capture(L"water-zero-22.png");render(26);capture(L"water-zero-26.png");
	renderer.CollectProfileResults(true);renderer.ValidateGpu();
	require(frames==245 && adjacent==32,"The water flow evidence is incomplete.");
	const auto device=renderer.ProfileDeviceInfo();
	std::ofstream report(reportPath);require(static_cast<bool>(report),"Could not finish the water flow report.");
	report.imbue(std::locale::classic());
	report<<"{\n  \"schema_version\": 1,\n  \"status\": \"pass\",\n"
#if defined(_DEBUG)
		<<"  \"build_configuration\": \"Debug\",\n"
#else
		<<"  \"build_configuration\": \"Release\",\n"
#endif
		<<"  \"rendered_frames\": "<<frames<<",\n  \"moving_sweep_frames\": 241,\n  \"adjacent_capture_frames\": "<<adjacent<<",\n"
		<<"  \"fixed_sequence_time_s\": 22,\n  \"water_clock_start_s\": 22,\n  \"water_clock_end_s\": 26,\n  \"clock_step_s\": "<<std::setprecision(10)<<1.0f/60.0f<<",\n"
		<<"  \"flow_speed_mps\": "<<speed<<",\n  \"width\": "<<device.width<<",\n  \"height\": "<<device.height<<",\n"
		<<"  \"notes\": [\"Only the water clock moves; camera, lighting and the global clock remain at 22 seconds.\", "
		<<"\"Image differences, zero-speed hashes and adjacent frames require external visual review.\", "
		<<"\"GPU completion is checked; this does not measure displayed FPS or prove realistic fluid simulation.\"]\n}\n";
	report.close();require(static_cast<bool>(report),"Could not write the water flow result.");
}

// ---- 雲海から嵐の自己テスト ----
// 雲海→嵐→嵐の後を通して再生し、雲の履歴が場面の境目や雷で古いまま残らないかを見る。
// 仕様: renderer/sequenceは借り物。evidenceFolderが空なら画像は残さず判定だけする。
// 失敗時: 例外。記録の表は途中で落ちても残るよう、書きながら進める。
void RunCloudSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence)
{

	constexpr float step = 1.0f / 60.0f;
	unsigned renderedFrames = 0, movingFrames = 0, cloudTimedFrames = 0, resetChecks = 0, lightResetChecks = 0;
	unsigned adjacentCaptures = 0, stormEntryCaptures = 0, stormEntryFrames = 0;
	unsigned stormFlashFrames = 0, stormFlashCaptures = 0, clearingCaptures = 0, fullWhiteFrames = 0;
	unsigned recoveryCaptures = 0, lateRecoveryCaptures = 0;
	bool clearingJoinAccepted = false;
	float testLightMultiplier = 1.0f;
	std::ofstream trace;
	if (!evidenceFolder.empty())
	{
		std::filesystem::create_directories(evidenceFolder);
		if (captureSequence)
		{
			std::filesystem::create_directories(evidenceFolder / L"adjacent");
			std::filesystem::create_directories(evidenceFolder / L"storm-entry-adjacent");
			std::filesystem::create_directories(evidenceFolder / L"storm-flash-adjacent");
			std::filesystem::create_directories(evidenceFolder / L"clearing-adjacent");
			std::filesystem::create_directories(evidenceFolder / L"recovery-adjacent");
			std::filesystem::create_directories(evidenceFolder / L"late-recovery-adjacent");
		}
		trace.open(evidenceFolder / L"cloud-self-test.csv");
		if (!trace) throw std::runtime_error("Could not create the moving-cloud test trace.");
		trace.imbue(std::locale::classic());
		trace << std::setprecision(10)
			<< "test_frame,phase,sequence_time_s,stage,playing,history_revision,history_accepted,history_reset\n";
	}
	const auto require = [](bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	};
	const auto captureAdjacent = [&](const wchar_t* folder, unsigned& captured)
	{
		std::wostringstream filename;
		filename << L"frame-" << std::setw(3) << std::setfill(L'0') << captured << L".png";
		renderer.CaptureFrameToPng((evidenceFolder / folder / filename.str()).c_str());
		++captured;
	};
	const auto collect = [&](bool drain = false)
	{
		for (const auto& result : renderer.CollectProfileResults(drain))
		{
			if (!result.gpuAvailable || result.metadata.stage != "CLOUD") continue;
			const auto found = std::find_if(result.passes.begin(), result.passes.end(),
				[](const auto& pass) { return pass.name == "Cloud"; });
			require(found != result.passes.end(), "A moving-cloud GPU frame omitted its Cloud profiling range.");
			for (const char* name : { "Cloud.March", "Cloud.Temporal", "Cloud.Composite" })
				require(std::any_of(result.passes.begin(), result.passes.end(),
					[&](const auto& pass) { return pass.name == name; }),
					"A moving-cloud GPU frame omitted a cloud pass timing range.");
			++cloudTimedFrames;
		}
	};
	const auto render = [&](const char* phase, float delta)
	{
		MSG pending{};
		while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
		{
			require(pending.message != WM_QUIT, "The cloud test was interrupted before completion.");
			TranslateMessage(&pending);
			DispatchMessageW(&pending);
		}
		const auto previous = sequence.CurrentFrame();
		sequence.Update(delta);
		auto frame = sequence.CurrentFrame();
		frame.style.lightIntensity *= testLightMultiplier;
		for (const float value : frame.camera.position) require(std::isfinite(value), "The moving cloud camera position became non-finite.");
		for (const float value : frame.camera.rotation) require(std::isfinite(value), "The moving cloud camera rotation became non-finite.");
		require(std::isfinite(frame.camera.fovDegrees) && std::isfinite(frame.camera.focusDistance) &&
			std::isfinite(frame.camera.aperture), "The moving cloud camera lens became non-finite.");
		if (delta > 0.0f && previous.playing)
		{
			require(std::abs(frame.elapsed - previous.elapsed - step) < 0.00001f,
				"The moving cloud test did not advance by 1/60 second.");
			++movingFrames;
		}
		const auto beforeHistory = renderer.CloudHistoryCounts();
		renderer.Render(frame);
		++renderedFrames;
		const auto history = renderer.CloudHistoryCounts();
		const bool stormEntry = std::string_view(phase) == "continuous-sweep" &&
			frame.elapsed >= 50.5f && frame.elapsed <= 53.5f;
		if (stormEntry)
		{
			++stormEntryFrames;
			require(history[0] == beforeHistory[0] + 1,
				"Continuous storm growth reset cloud history during the arrival ramp.");
		}
		if (trace.is_open())
		{
			std::string stage;

			for (const wchar_t character : CinematicSequence::StageName(frame.stage)) stage.push_back(static_cast<char>(character));
			trace << renderedFrames << ',' << phase << ',' << frame.elapsed << ',' << DiagnosticReport::CsvString(stage)
				<< ',' << (frame.playing ? 1 : 0) << ',' << frame.historyRevision << ',' << history[0] << ',' << history[1] << '\n';
		}
		collect();


		if (captureSequence && std::string_view(phase) == "continuous-sweep" && movingFrames >= 360 && movingFrames < 424)
			captureAdjacent(L"adjacent", adjacentCaptures);
		if (captureSequence && stormEntry && frame.elapsed >= 51.48f && stormEntryCaptures < 64)
			captureAdjacent(L"storm-entry-adjacent", stormEntryCaptures);
		if (std::string_view(phase) == "storm-weather-sweep")
		{
			const auto lightning = LightningEvents::Evaluate(frame.elapsed);
			if (lightning.flash >= .005f)
			{
				require(history[1] == beforeHistory[1] + 1, "A lightning flash reused cloud history.");
				++stormFlashFrames;
			}
			if (frame.postProcess.whiteBlend >= .999f) ++fullWhiteFrames;
			if (previous.stage == CinematicStage::Storm && frame.stage == CinematicStage::AfterStorm)
				clearingJoinAccepted = history[0] == beforeHistory[0] + 1;
			if (frame.elapsed >= 56.47f && stormFlashCaptures < 64)
				captureAdjacent(L"storm-flash-adjacent", stormFlashCaptures);
			if (frame.elapsed >= 71.10f && clearingCaptures < 64)
				captureAdjacent(L"clearing-adjacent", clearingCaptures);

			if (frame.elapsed >= 81.20f && recoveryCaptures < 64)
				captureAdjacent(L"recovery-adjacent", recoveryCaptures);
			if (frame.elapsed >= 85.5f && lateRecoveryCaptures < 64)
				captureAdjacent(L"late-recovery-adjacent", lateRecoveryCaptures);
			if (frame.elapsed >= 78.75f)
				require(history[0] == beforeHistory[0] + 1, "The recovery shot broke continuous cloud history.");
		}

		if (renderedFrames % 120 == 0)
		{
			renderer.ValidateGpu();
			if (trace.is_open()) trace.flush();
		}
	};
	const auto advance = [&](const char* phase, unsigned frames)
	{
		for (unsigned index = 0; index < frames; ++index) render(phase, step);
		renderer.ValidateGpu();
	};
	const auto capture = [&](const wchar_t* name)
	{
		if (!evidenceFolder.empty()) renderer.CaptureFrameToPng((evidenceFolder / name).c_str());
	};
	const auto resetGate = [&](const char* phase, const std::array<std::uint64_t, 2>& previous)
	{
		render(phase, 0.0f);
		require(renderer.CloudHistoryCounts()[1] > previous[1], "A cloud discontinuity reused stale temporal history.");
		++resetChecks;
	};

	renderer.SetQuality(QualityPreset::Preview);
	renderer.SetProfilerEnabled(true);
	sequence.Start();
	sequence.SeekBy(2.0f * CinematicSequence::SceneDuration);
	const auto initialHistory = renderer.CloudHistoryCounts();
	render("cloud-entry", 0.0f);
	capture(L"cloud-entry.png");
	for (unsigned segment = 0; segment < 6; ++segment)
	{
		advance("continuous-sweep", 180);
		if (segment == 1) capture(L"cloud-moving-42.png");
		if (segment == 3) capture(L"cloud-moving-48.png");
	}
	const auto sweepHistory = renderer.CloudHistoryCounts();
	require(sweepHistory[0] - initialHistory[0] >= 1000,
		"The continuous 1/60-second cloud sweep did not accept temporal history.");
	require(sequence.CurrentFrame().stage == CinematicStage::Cloud &&
		std::abs(sequence.CurrentFrame().elapsed - 54.0f) < 0.005f,
		"The moving cloud sweep did not cover the complete 18-second shot.");
	capture(L"cloud-exit.png");
	advance("cloud-to-storm", 2);
	require(sequence.CurrentFrame().stage == CinematicStage::Storm, "The moving cloud test failed to leave the shot.");
	if (captureSequence)
	{

		advance("storm-weather-sweep", 35 * 60 - 2);
		require(sequence.CurrentFrame().stage == CinematicStage::AfterStorm &&
			std::abs(sequence.CurrentFrame().elapsed - 89.0f) < .02f, "The storm sweep missed its closing shot.");
		require(stormFlashFrames > 0 && fullWhiteFrames > 0 && clearingJoinAccepted,
			"The moving storm test missed the flash or the seamless clearing join.");
	}

	const auto beforeSeekFromWeather = renderer.CloudHistoryCounts();
	sequence.SeekBy(42.0f - sequence.CurrentFrame().elapsed);
	resetGate("seek-from-weather", beforeSeekFromWeather);
	advance("pause-setup", 30);
	sequence.TogglePause();
	const auto paused = sequence.CurrentFrame();
	for (unsigned index = 0; index < 12; ++index) render("paused", step);
	require(sequence.CurrentFrame().elapsed == paused.elapsed &&
		sequence.CurrentFrame().historyRevision == paused.historyRevision,
		"Pause changed the cloud clock or invalidated history every frame.");
	capture(L"cloud-paused.png");
	sequence.TogglePause();
	advance("resumed", 30);
	require(sequence.CurrentFrame().elapsed > paused.elapsed, "The cloud test did not resume playback.");

	for (const float target : { 50.0f, 40.0f })
	{
		const auto before = renderer.CloudHistoryCounts();
		const auto revision = sequence.CurrentFrame().historyRevision;
		sequence.SeekBy(target - sequence.CurrentFrame().elapsed);
		require(sequence.CurrentFrame().historyRevision > revision, "Seek did not revise cinematic history.");
		resetGate("seek-in-cloud", before);
		advance("after-seek", 30);
	}
	for (const auto size : { std::array<UINT, 2>{960, 540}, std::array<UINT, 2>{1280, 720} })
	{
		const auto before = renderer.CloudHistoryCounts();
		renderer.Resize(size[0], size[1]);
		resetGate("resize", before);
		advance("after-resize", 30);
	}
	for (const auto preset : { QualityPreset::High, QualityPreset::Cinematic, QualityPreset::Preview })
	{
		const auto before = renderer.CloudHistoryCounts();
		renderer.SetQuality(preset);
		resetGate("quality-change", before);
		advance("after-quality", 30);
	}


	for (const float multiplier : { 8.0f, 1.0f })
	{
		const auto before = renderer.CloudHistoryCounts();
		testLightMultiplier = multiplier;
		resetGate(multiplier > 1.0f ? "light-jump" : "light-restored", before);
		++lightResetChecks;
	}
	advance("after-light-reset", 30);
	const auto beforeReplay = renderer.CloudHistoryCounts();
	const auto replayRevision = sequence.CurrentFrame().historyRevision;
	sequence.Replay();
	render("replay-ice", 0.0f);
	sequence.SeekBy(42.0f);
	require(sequence.CurrentFrame().historyRevision > replayRevision, "Replay did not revise cinematic history.");
	resetGate("replay-cloud", beforeReplay);
	advance("after-replay", 60);
	capture(L"cloud-replayed.png");
	collect(true);
	renderer.ValidateGpu();
	const auto finalHistory = renderer.CloudHistoryCounts();
	require(stormEntryFrames >= 179, "The storm entry history check did not cover its full interval.");
	require(!captureSequence || (adjacentCaptures == 64 && stormEntryCaptures == 64 &&
		stormFlashCaptures == 64 && clearingCaptures == 64 && recoveryCaptures == 64 && lateRecoveryCaptures == 64),
		"The cloud visual sequence is incomplete.");
	const auto device = renderer.ProfileDeviceInfo();
	require(!device.gpuTimestampAvailable || cloudTimedFrames > 0, "The cloud test did not collect its enabled GPU timing ranges.");
	if (trace.is_open())
	{
		trace.close();
		require(static_cast<bool>(trace), "Could not finish the moving-cloud trace.");
		std::ofstream report(evidenceFolder / L"cloud-self-test.json");
		require(static_cast<bool>(report), "Could not create the moving-cloud test report.");
		report << "{\n  \"schema_version\": 1,\n  \"status\": \"pass\",\n"
#if defined(_DEBUG)
			<< "  \"build_configuration\": \"Debug\",\n"
#else
			<< "  \"build_configuration\": \"Release\",\n"
#endif
			<< "  \"clock_step_s\": " << std::setprecision(10) << step << ",\n"
			<< "  \"rendered_frames\": " << renderedFrames << ",\n  \"moving_frames\": " << movingFrames << ",\n"
			<< "  \"continuous_sweep_accepted_frames\": " << sweepHistory[0] - initialHistory[0] << ",\n"
			<< "  \"history_accepted_frames\": " << finalHistory[0] << ",\n  \"history_reset_frames\": " << finalHistory[1] << ",\n"
			<< "  \"discontinuity_reset_checks\": " << resetChecks << ",\n  \"gpu_cloud_timed_frames\": " << cloudTimedFrames << ",\n"
			<< "  \"lighting_discontinuity_reset_checks\": " << lightResetChecks << ",\n"
			<< "  \"adjacent_capture_frames\": " << adjacentCaptures << ",\n"
			<< "  \"storm_entry_accepted_frames\": " << stormEntryFrames << ",\n"
			<< "  \"storm_entry_capture_frames\": " << stormEntryCaptures << ",\n"
			<< "  \"storm_flash_rejected_frames\": " << stormFlashFrames << ",\n"
			<< "  \"storm_flash_capture_frames\": " << stormFlashCaptures << ",\n"
			<< "  \"clearing_capture_frames\": " << clearingCaptures << ",\n"
			<< "  \"recovery_capture_frames\": " << recoveryCaptures << ",\n"
			<< "  \"late_recovery_capture_frames\": " << lateRecoveryCaptures << ",\n"
			<< "  \"full_white_frames\": " << fullWhiteFrames << ",\n"
			<< "  \"clearing_join_accepted\": " << (clearingJoinAccepted ? "true" : "false") << ",\n"
			<< "  \"gpu_timestamp_available\": " << (device.gpuTimestampAvailable ? "true" : "false") << ",\n"
			<< "  \"adapter_name\": " << DiagnosticReport::JsonString(device.adapterName) << ",\n"
			<< "  \"notes\": [\"The clock step exercises temporal rendering; it does not measure displayed FPS.\", "
			<< "\"History counters prove CPU acceptance and resets; screenshots require visual inspection for ghosting.\", "
			<< "\"Debug builds validate the DirectX message queue; Release checks completion and device state.\"]\n}\n";
		report.close();
		require(static_cast<bool>(report), "Could not finish the moving-cloud test report.");
	}
}

// ---- 氷の自己テスト ----
// 氷の場面を通して再生し、刃の跡・跳躍・白への切替・一時停止の約束を画でも確かめる。
// 仕様: renderer/sequenceは借り物。restoreMotion/restoreTransitionは終わった後に元の設定へ戻すため。
// 失敗時: 例外。evidenceFolderが空なら画像は残さない。
void RunIceSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence, bool restoreMotion, bool restoreTransition)
{

	constexpr float step=1.0f/60.0f;
	unsigned renderedFrames=0,sweepFrames=0,adjacentCaptures=0,jumpAdjacentCaptures=0,particleTimedFrames=0;
	unsigned framingFramesWithContacts=0,invalidFramingProjections=0;
	float minFramingPatchWidth=0,maxFramingNdcX=0,maxFramingNdcY=0;
	bool particlesOn=true,motionOn=restoreMotion,transitionOn=restoreTransition;
	std::ofstream trace;
	const auto require=[](bool condition,const char* message)
	{if(!condition)throw std::runtime_error(message);};
	require(IceSceneContract(),"The ICE scene, permanent grooves or lens contract failed.");
	if(!evidenceFolder.empty())
	{
		std::filesystem::create_directories(evidenceFolder);
		if(captureSequence)
		{
			std::filesystem::create_directories(evidenceFolder/L"adjacent");
			std::filesystem::create_directories(evidenceFolder/L"jump-adjacent");
		}
		trace.open(evidenceFolder/L"ice-self-test.csv");
		require(static_cast<bool>(trace),"Could not create the moving-ice trace.");
		trace.imbue(std::locale::classic());
		trace<<std::setprecision(10)<<"test_frame,phase,sequence_time_s,stage,playing,particles_enabled,motion_enabled,transition_enabled,camera_to_contact_m,active_blade_contacts,invalid_contact_projections,max_abs_contact_ndc_x,max_abs_contact_ndc_y,min_contact_patch_width_px_720p\n";
	}
	const auto collect=[&](bool drain=false)
	{
		for(const auto& result:renderer.CollectProfileResults(drain))
			if(result.gpuAvailable&&result.metadata.stage=="ICE"&&
				std::any_of(result.passes.begin(),result.passes.end(),
					[](const auto& pass){return pass.name=="Particle";}))++particleTimedFrames;
	};
	const auto capture=[&](const wchar_t* name)
	{if(!evidenceFolder.empty())renderer.CaptureFrameToPng((evidenceFolder/name).c_str());};
	const auto render=[&](const char* phase,float delta)
	{
		MSG pending{};
		while(PeekMessageW(&pending,nullptr,0,0,PM_REMOVE))
		{
			require(pending.message!=WM_QUIT,"The ICE test was interrupted before completion.");
			TranslateMessage(&pending);DispatchMessageW(&pending);
		}
		const auto previous=sequence.CurrentFrame();
		sequence.Update(delta);
		const auto frame=sequence.CurrentFrame();
		for(const float value:frame.camera.position)require(std::isfinite(value),"ICE camera position became non-finite.");
		for(const float value:frame.camera.rotation)require(std::isfinite(value),"ICE camera rotation became non-finite.");
		require(std::isfinite(frame.camera.fovDegrees)&&frame.camera.fovDegrees>0&&frame.camera.fovDegrees<179&&
			std::isfinite(frame.camera.focusDistance)&&frame.camera.focusDistance>0&&
			std::isfinite(frame.camera.aperture)&&frame.camera.aperture>=1,"ICE camera lens became invalid.");
		if(delta>0&&previous.playing)
			require(std::abs(frame.elapsed-previous.elapsed-step)<.00001f,"ICE did not advance by 1/60 second.");
		if(frame.stage==CinematicStage::Ice)
		{
			const auto scene=EvaluateScene(frame.stage,frame.stageTime);
			require(std::none_of(scene.objects.begin(),scene.objects.end(),
				[](const auto& object){return object.stableId>=200&&object.stableId<=225;}),"A removed person object returned during ICE.");
		}
		renderer.Render(frame);++renderedFrames;collect();
		const auto framing=frame.stage==CinematicStage::Ice ?
			MeasureIceContactFraming(frame.stageTime,frame.camera) : IceContactFraming{};
		if(framing.activeContacts>0)
		{
			minFramingPatchWidth=framingFramesWithContacts==0 ? framing.minPatchWidthPixels :
				std::min(minFramingPatchWidth,framing.minPatchWidthPixels);
			++framingFramesWithContacts;
			invalidFramingProjections+=framing.invalidProjections;
			maxFramingNdcX=std::max(maxFramingNdcX,framing.maxAbsNdcX);
			maxFramingNdcY=std::max(maxFramingNdcY,framing.maxAbsNdcY);
		}
		if(trace.is_open())
		{
			std::string stage;
			for(const wchar_t character:CinematicSequence::StageName(frame.stage))stage.push_back(static_cast<char>(character));
			const auto contact=EvaluateIceContacts(std::clamp(frame.elapsed,0.0f,IceTrailLifetime)).position;
			const float dx=frame.camera.position[0]-contact.x,dy=frame.camera.position[1]-contact.y,dz=frame.camera.position[2]-contact.z;
			trace<<renderedFrames<<','<<phase<<','<<frame.elapsed<<','<<DiagnosticReport::CsvString(stage)<<','<<(frame.playing?1:0)
				<<','<<particlesOn<<','<<motionOn<<','<<transitionOn<<','<<std::sqrt(dx*dx+dy*dy+dz*dz)
				<<','<<framing.activeContacts<<','<<framing.invalidProjections
				<<','<<framing.maxAbsNdcX<<','<<framing.maxAbsNdcY<<','<<framing.minPatchWidthPixels<<'\n';
		}
		if(renderedFrames%120==0){renderer.ValidateGpu();if(trace.is_open())trace.flush();}
	};
	const auto particlePair=[&](const wchar_t* onName,const wchar_t* offName)
	{

		renderer.SetMotionBlurEnabled(false);motionOn=false;
		renderer.SetTransitionEnabled(false);transitionOn=false;
		render("particle-pair-on",0);render("particle-pair-on",0);capture(onName);
		renderer.SetParticlesEnabled(false);particlesOn=false;
		render("particle-pair-off",0);capture(offName);
		renderer.SetParticlesEnabled(true);particlesOn=true;
		renderer.SetMotionBlurEnabled(restoreMotion);motionOn=restoreMotion;
		renderer.SetTransitionEnabled(restoreTransition);transitionOn=restoreTransition;
	};
	renderer.SetQuality(QualityPreset::Preview);
	renderer.SetParticlesEnabled(true);renderer.SetIceTrailEnabled(true);
	renderer.SetProfilerEnabled(true);sequence.Start();render("ice-entry",0);
	for(unsigned frame=1;frame<=1068;++frame)
	{
		render("continuous-sweep",step);++sweepFrames;
		if(captureSequence&&frame>=480&&frame<512)
		{
			std::wostringstream name;name<<L"frame-"<<std::setw(3)<<std::setfill(L'0')<<adjacentCaptures<<L".png";
			renderer.CaptureFrameToPng((evidenceFolder/L"adjacent"/name.str()).c_str());++adjacentCaptures;
		}
		if(frame==180)capture(L"ice-3.png");
		if(frame==480){capture(L"ice-8.png");particlePair(L"ice-8-particles.png",L"ice-8-no-particles.png");}
		if(frame==1008)capture(L"ice-16p8.png");
		if(frame==693)capture(L"jump-prepare-11p55.png");
		if(frame==714)capture(L"jump-takeoff-11p9.png");
		if(frame==738)capture(L"jump-airborne-12p3.png");
		if(frame==765)
		{
			capture(L"jump-landing-12p75.png");
			particlePair(L"jump-landing-particles.png",L"jump-landing-no-particles.png");
		}
		if(frame==786)capture(L"jump-settled-13p1.png");
		if(captureSequence && frame>=738 && frame<770)
		{
			std::wostringstream name;name<<L"frame-"<<std::setw(3)<<std::setfill(L'0')<<jumpAdjacentCaptures<<L".png";
			renderer.CaptureFrameToPng((evidenceFolder/L"jump-adjacent"/name.str()).c_str());++jumpAdjacentCaptures;
		}
		if(frame==1032){capture(L"ice-17p2.png");particlePair(L"ice-17p2-particles.png",L"ice-17p2-no-particles.png");}
	}
	require(sequence.CurrentFrame().stage==CinematicStage::Ice&&
		std::abs(sequence.CurrentFrame().elapsed-17.8f)<.005f,"ICE sweep did not cover 0..17.8 seconds.");
	renderer.ValidateGpu();
	for(const auto& snapshot:std::array<std::pair<float,const wchar_t*>,2>{{{17.99f,L"ice-17p99.png"},{18.01f,L"forest-18p01.png"}}})
	{
		sequence.SeekBy(snapshot.first-sequence.CurrentFrame().elapsed);render("transition-seek",0);capture(snapshot.second);
		require(sequence.CurrentFrame().stage==(snapshot.first<18?CinematicStage::Ice:CinematicStage::Forest),"ICE-to-FOREST boundary selected the wrong scene.");
		require(sequence.CurrentFrame().postProcess.whiteBlend>.999f,"The white transition exposed the scene cut.");
	}

	renderer.SetMotionBlurEnabled(false);motionOn=false;
	sequence.Replay();sequence.SeekBy(8);sequence.TogglePause();
	render("frozen-baseline",0);render("frozen-baseline",0);capture(L"ice-frozen-baseline.png");
	const float frozenTime=sequence.CurrentFrame().elapsed;
	sequence.Update(5);require(sequence.CurrentFrame().elapsed==frozenTime,"Pause advanced the ICE clock.");
	render("frozen-pause",0);capture(L"ice-frozen-pause.png");
	sequence.SeekBy(3);render("frozen-detour",0);sequence.SeekBy(-3);
	render("frozen-seek",0);capture(L"ice-frozen-seek.png");
	sequence.Replay();sequence.SeekBy(8);sequence.TogglePause();
	render("frozen-replay",0);capture(L"ice-frozen-replay.png");
	renderer.SetMotionBlurEnabled(restoreMotion);motionOn=restoreMotion;
	collect(true);renderer.ValidateGpu();
	const auto device=renderer.ProfileDeviceInfo();
	require(!device.gpuTimestampAvailable||particleTimedFrames>=1000,"ICE did not collect its enabled particle GPU range.");
	require(!captureSequence||adjacentCaptures==32,"ICE adjacent frame sequence is incomplete.");
	require(!captureSequence||jumpAdjacentCaptures==32,"ICE landing adjacent frame sequence is incomplete.");
	if(trace.is_open())
	{
		trace.close();require(static_cast<bool>(trace),"Could not finish the ICE trace.");
		std::ofstream report(evidenceFolder/L"ice-self-test.json");require(static_cast<bool>(report),"Could not create the ICE report.");
		report<<"{\n  \"schema_version\": 1,\n  \"status\": \"pass\",\n"
#if defined(_DEBUG)
			<<"  \"build_configuration\": \"Debug\",\n"
#else
			<<"  \"build_configuration\": \"Release\",\n"
#endif
			<<"  \"clock_step_s\": "<<std::setprecision(10)<<step<<",\n  \"rendered_frames\": "<<renderedFrames
			<<",\n  \"continuous_sweep_frames\": "<<sweepFrames<<",\n  \"adjacent_capture_frames\": "<<adjacentCaptures
			<<",\n  \"jump_adjacent_capture_frames\": "<<jumpAdjacentCaptures
			<<",\n  \"jump_takeoff_s\": "<<IceJumpTakeoff<<",\n  \"jump_landing_s\": "<<IceJumpLanding
			<<",\n  \"both_blades_s\": "<<IceJumpBothBlades<<",\n  \"authoring_reference_samples\": "<<std::size(IceContactReferences)
			<<",\n  \"framing_frames_with_contacts\": "<<framingFramesWithContacts
			<<",\n  \"framing_invalid_contact_projections\": "<<invalidFramingProjections
			<<",\n  \"framing_min_contact_patch_width_px_720p\": "<<minFramingPatchWidth
			<<",\n  \"framing_max_abs_contact_ndc_x\": "<<maxFramingNdcX
			<<",\n  \"framing_max_abs_contact_ndc_y\": "<<maxFramingNdcY
			<<",\n  \"gpu_particle_timed_frames\": "<<particleTimedFrames
			<<",\n  \"gpu_timestamp_available\": "<<(device.gpuTimestampAvailable?"true":"false")
			<<",\n  \"adapter_name\": "<<DiagnosticReport::JsonString(device.adapterName)
			<<",\n  \"notes\": [\"GPU completion and CPU scene contracts passed; the script separately checks frozen image hashes and visible particle contribution.\", "
			<<"\"Particle pairs disable motion blur and the white transition; normal snapshots retain their requested settings.\", "
			<<"\"Framing measures both currently touching blades and a 0.5 m camera-transverse ground patch at 1280x720; airborne frames have no contact metrics.\", "
			<<"\"Adjacent frames require visual inspection; this test does not establish displayed FPS.\"]\n}\n";
		report.close();require(static_cast<bool>(report),"Could not finish the ICE report.");
	}
}
