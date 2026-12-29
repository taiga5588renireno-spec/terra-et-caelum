// ============================================================
// ファイル: PostProcess.cpp
// 最終画作りの担当。HDRで描いた絵に、動きのぼけ・被写界深度・ブルームを乗せて出力へ落とす。
// 問題は、明るい水面の光や木漏れ日を潰さず、映像らしい柔らかさにすること。
// 各効果はフルスクリーンのパスを繋ぐ形にして、切ればその段だけ素通りできるようにした。
// ============================================================
#include "../h/PlaybackShader.h"
#include "PostProcess.h"

#include <Windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace
{
	// 失敗したら操作名付きで止める。どのパスの生成で落ちたか分からないと直しようがない。
	void CheckPost(HRESULT result, const char* operation)
	{
		if (FAILED(result)) throw std::runtime_error(std::string(operation) + " failed.");
	}

	// シェーダは実行ファイルの隣から読む。起動場所に依存させないため。
	std::wstring PostShaderPath()
	{
		wchar_t path[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate PostProcess.hlsl.");
		const std::wstring executable(path, length);
		return executable.substr(0, executable.find_last_of(L"\\/") + 1) + L"PostProcess.hlsl";
	}

	D3D12_RESOURCE_BARRIER PostTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from,
		D3D12_RESOURCE_STATES to)
	{
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
		return barrier;
	}
}


// パイプラインを先に作り、次に中間ターゲットを用意する。深度と速度は外のものを借りる。
// 所有権: deviceとoverlayAtlasはComPtrで保持する。depthとvelocityはSRVへ焼く借り物で、
// 差し替えたらResizeで張り直す。中間ターゲットはこのクラス所有。
PostProcess::PostProcess(ID3D12Device* device, UINT width, UINT height,
	ID3D12Resource* depth, ID3D12Resource* velocity, ID3D12Resource* overlayAtlas)
	: m_device(device), m_overlayAtlas(overlayAtlas), m_width(width), m_height(height)
{
	CreatePipeline();
	CreateTargets(depth, velocity);
}


// 中間ターゲットの書き先の住所計算。番号の意味はRender側の流れと対応している。
D3D12_CPU_DESCRIPTOR_HANDLE PostProcess::Rtv(UINT index) const
{
	auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(index) * m_rtvStride;
	return handle;
}


// 入力の組み合わせ表の住所計算。パスごとに表を切り替えるだけで入力を差し替える。
D3D12_GPU_DESCRIPTOR_HANDLE PostProcess::Table(UINT index) const
{
	auto handle = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<UINT64>(index) * DescriptorsPerTable * m_srvStride;
	return handle;
}


// シーンはまず0番へHDRで描く。ポストはその絵を材料に加工していく。
D3D12_CPU_DESCRIPTOR_HANDLE PostProcess::SceneColorRtv() const { return Rtv(0); }


// 定数は32bit定数で直接渡し、入力テクスチャは表で渡す。小さい値のためにバッファを増やさない。
void PostProcess::CreatePipeline()
{
	D3D12_ROOT_PARAMETER parameters[2]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[0].Constants = {0, 0, ConstantCount};
	parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_DESCRIPTOR_RANGE range{};
	range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	range.NumDescriptors = DescriptorsPerTable;
	range.OffsetInDescriptorsFromTableStart = 0;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {1, &range};
	parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	// 画面系のサンプラはClamp。端で反対側の絵が回り込むと、ぼかしの縁が汚れる。
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_ROOT_SIGNATURE_DESC signature{};
	signature.NumParameters = 2;
	signature.pParameters = parameters;
	signature.NumStaticSamplers = 1;
	signature.pStaticSamplers = &sampler;
	ComPtr<ID3DBlob> serialized, errors;
	CheckPost(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize post root signature");
	CheckPost(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_rootSignature)), "Create post root signature");
	const auto shaderPath = PostShaderPath();
	ComPtr<ID3DBlob> vertex, pixel;
	const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& blob)
	{
		const HRESULT result = LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors);
		if (FAILED(result)) throw std::runtime_error(errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
	};
	// 頂点は全パス共通のフルスクリーン。ピクセル側だけ7種作って使い分ける。
	// 並びはShader列挙と対応するので、順番を変えたら両方合わせる。
	compile("VSFullScreen", "vs_5_0", vertex);
	constexpr std::array<const char*, 7> entries{"MotionPS", "DofPS", "ExtractPS", "DownsamplePS", "BlurPS", "UpsamplePS", "CompositePS"};
	for (UINT index = 0; index < entries.size(); ++index)
	{
		compile(entries[index], "ps_5_0", pixel);
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
		pipeline.pRootSignature = m_rootSignature.Get();
		pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
		pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
		auto& blend = pipeline.BlendState.RenderTarget[0];
		blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
		blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		blend.LogicOp = D3D12_LOGIC_OP_NOOP;
		blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		pipeline.SampleMask = UINT_MAX;
		pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		pipeline.RasterizerState.DepthClipEnable = TRUE;
		pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pipeline.NumRenderTargets = 1;
		// 最後の合成だけ表示用形式へ落とす。途中はHDRのまま保ち、明るさの情報を捨てない。
		pipeline.RTVFormats[0] = index == static_cast<UINT>(Shader::Composite)
			? DXGI_FORMAT_R8G8B8A8_UNORM : ColorFormat;
		pipeline.SampleDesc.Count = 1;
		CheckPost(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_pipelines[index])), "Create post pipeline");
	}
}


// 中間ターゲットと入力表を用意する。実行中に張り替えない形にして、流れを固定する。
void PostProcess::CreateTargets(ID3D12Resource* depth, ID3D12Resource* velocity)
{
	D3D12_DESCRIPTOR_HEAP_DESC heap{};
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	heap.NumDescriptors = TargetCount;
	CheckPost(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_rtvHeap)), "Create post RTV heap");
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heap.NumDescriptors = TableCount * DescriptorsPerTable;
	heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	CheckPost(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)), "Create post SRV heap");
	m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	m_srvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_HEAP_PROPERTIES properties{};
	properties.Type = D3D12_HEAP_TYPE_DEFAULT;
	properties.CreationNodeMask = properties.VisibleNodeMask = 1;
	for (UINT index = 0; index < TargetCount; ++index)
	{

		// 先頭3枚は原寸、以降はブルーム用に段階的に小さくする。
		// 大きくぼかすほど小さい絵で足りるので、原寸で何度もぼかす無駄を避ける。
		const bool fullResolution = index < 3;
		const UINT divisor = fullResolution ? 1u : 1u << ((index - 3) / 2 + 1);
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = std::max(1u, m_width / divisor);
		desc.Height = std::max(1u, m_height / divisor);
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = ColorFormat;
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		D3D12_CLEAR_VALUE clear{};
		clear.Format = ColorFormat;
		CheckPost(m_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&m_targets[index])), "Create post target");
		m_device->CreateRenderTargetView(m_targets[index].Get(), nullptr, Rtv(index));
	}

	// 各パスが読む2枚の組み合わせを先に登録しておく。Render側は表番号を選ぶだけになる。
	// ブルームの縮小・ぼかし・拡大合成まで、入力の繋がりはこの表が正になる。
	constexpr std::array<std::array<UINT, 2>, TableCount> sources{{
		{{0,0}},  
		{{1,1}},  
		{{1,1}},  
		{{3,3}}, {{4,4}},  
		{{3,3}}, {{5,5}}, {{6,6}},  
		{{5,5}}, {{7,7}}, {{8,8}},  
		{{7,7}}, {{9,9}}, {{10,10}},  
		{{9,7}}, {{8,5}}, {{6,3}},  
		{{1,4}},  
		{{0,0}},  
		{{1,0}},  
		{{2,2}}   
	}};
	for (UINT table = 0; table < TableCount; ++table)
	{
		ID3D12Resource* resources[DescriptorsPerTable]{m_targets[sources[table][0]].Get(),
			m_targets[sources[table][1]].Get(), depth, velocity, m_overlayAtlas.Get()};
		for (UINT input = 0; input < DescriptorsPerTable; ++input)
		{
			// 深度はR32、オーバーレイは通常の色として読む。形式の取り違えは静かに絵を壊すので固定する。
			D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = input == 2 ? DXGI_FORMAT_R32_FLOAT :
				input >= 4 ? DXGI_FORMAT_R8G8B8A8_UNORM : resources[input]->GetDesc().Format;
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv.Texture2D.MipLevels = 1;
			auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
			handle.ptr += (static_cast<SIZE_T>(table) * DescriptorsPerTable + input) * m_srvStride;
			m_device->CreateShaderResourceView(resources[input], &srv, handle);
		}
	}
}


// サイズ変更では中間ターゲットだけ作り直す。パイプラインは解像度に依存しない。
// 前提: 呼ぶ前にGPUが旧ターゲットを読み終わっていること。旧ターゲットはResetして作り直す。
// depthとvelocityは新しい借り物を渡す。
void PostProcess::Resize(UINT width, UINT height, ID3D12Resource* depth, ID3D12Resource* velocity)
{

	m_width = width;
	m_height = height;
	for (auto& target : m_targets) target.Reset();
	CreateTargets(depth, velocity);
}


// 1パス分の共通処理。入力のテクセル幅を渡し、書き先の大きさでフルスクリーンを描く。
// 描き終わったら読む側の状態へ戻し、次のパスがそのまま材料にできるようにする。
void PostProcess::Draw(ID3D12GraphicsCommandList* commands, Shader shader, UINT table,
	UINT source, UINT destination, Constants constants)
{

	const auto sourceDesc = m_targets[source]->GetDesc();
	constants.sampling[0] = 1.0f / static_cast<float>(sourceDesc.Width);
	constants.sampling[1] = 1.0f / static_cast<float>(sourceDesc.Height);
	const auto outputDesc = m_targets[destination]->GetDesc();

	// 書き先だけ状態を切り替える。入力側は読む状態のまま触らない。
	const auto begin = PostTransition(m_targets[destination].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	commands->ResourceBarrier(1, &begin);
	const auto output = Rtv(destination);
	commands->OMSetRenderTargets(1, &output, FALSE, nullptr);
	const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(outputDesc.Width), static_cast<float>(outputDesc.Height), 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(outputDesc.Width), static_cast<LONG>(outputDesc.Height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->SetPipelineState(m_pipelines[static_cast<UINT>(shader)].Get());
	commands->SetGraphicsRoot32BitConstants(0, ConstantCount, &constants, 0);
	commands->SetGraphicsRootDescriptorTable(1, Table(table));
	commands->DrawInstanced(3, 1, 0, 0);
	const auto end = PostTransition(m_targets[destination].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	commands->ResourceBarrier(1, &end);
}


// 最終合成だけは外の出力へ直接書く。ここで露出や色味を決めて表示用へ落とす。
// 出力の状態管理は呼び出し側の責任なので、ここではバリアを張らない。
void PostProcess::Composite(ID3D12GraphicsCommandList* commands, UINT table,
	D3D12_CPU_DESCRIPTOR_HANDLE output, Constants constants)
{

	constants.sampling[0] = 1.0f / static_cast<float>(m_width);
	constants.sampling[1] = 1.0f / static_cast<float>(m_height);
	const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->OMSetRenderTargets(1, &output, FALSE, nullptr);
	commands->SetPipelineState(m_pipelines[static_cast<UINT>(Shader::Composite)].Get());
	commands->SetGraphicsRoot32BitConstants(0, ConstantCount, &constants, 0);
	commands->SetGraphicsRootDescriptorTable(1, Table(table));
	commands->DrawInstanced(3, 1, 0, 0);
}


// 流れは、モーション→被写界深度→ブルーム→最終合成。効果を切るとその段を飛ばす。
// 順番を固定するのは、ぼけの重なり方で絵の印象が変わるため。比べながら決めた並びを守る。
// 前提: commandsとoutputは借り物。入力の深度・速度・シーン色が今のフレームのものであること。
// 中間ターゲットの状態は各段で描画先⇔読み取りを切り替え、終わったら読み取りへ戻す。
void PostProcess::Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE output,
	const PostProcessSettings& settings)
{

	// 設定をシェーダ用に詰める。切った効果は強さを0にして、シェーダ側でも効かないようにする。
	Constants constants;
	constants.grading = {settings.exposureEv, settings.bloomEnabled ? settings.bloomStrength : 0.0f, settings.saturation, settings.vignette};
	constants.lens = {settings.focusDistance, settings.aperture, settings.nearClip, settings.farClip};
	constants.options = {settings.bloomThreshold, settings.motionEnabled ? settings.motionScale : 0.0f,
		settings.dofEnabled ? settings.maxDofRadiusPixels : 0.0f, settings.debugGBuffer ? 1.0f : 0.0f};
	constants.colorTint = {settings.colorTint[0], settings.colorTint[1], settings.colorTint[2], std::clamp(settings.whiteBlend,0.0f,1.0f)};
	commands->SetGraphicsRootSignature(m_rootSignature.Get());
	ID3D12DescriptorHeap* heaps[]{m_srvHeap.Get()};
	commands->SetDescriptorHeaps(1, heaps);
	commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	// デバッグ表示は加工を全部飛ばして出す。材料そのものを見たいときに加工が邪魔になるため。
	if (settings.debugGBuffer)
	{
		Composite(commands, 18, output, constants);
		return;
	}


	// まず速度で動きのぼけを付ける。水面も速度を書いているので、川だけ浮いて見えない。
	Draw(commands, Shader::Motion, 0, 0, 1, constants);
	// 被写界深度は横・縦の2回に分ける。結果は1番へ戻して、後段の入力を変えずに済ませる。
	if (settings.dofEnabled && settings.maxDofRadiusPixels > 0.0f)
	{
		constants.sampling[2] = 1; constants.sampling[3] = 0;
		Draw(commands, Shader::Dof, 1, 1, 2, constants);
		constants.sampling[2] = 0; constants.sampling[3] = 1;
		Draw(commands, Shader::Dof, 20, 2, 1, constants);
	}
	// ブルームは明るい所だけ抜き、小さくしながらぼかし、大きい順に重ね戻す。
	// 水面の光の跳ねや木漏れ日が、にじんで映像らしくなるのはこの段の仕事。
	if (settings.bloomEnabled)
	{

		// 抜き出しは原寸ではなく縮小側へ入れる。細かい明点がチラつくのを抑えるため。
		Draw(commands, Shader::Extract, 2, 1, 3, constants);
		for (UINT level = 0; level < BloomLevels; ++level)
		{
			const UINT bloomTarget = 3 + level * 2;
			const UINT horizontalBlurTarget = bloomTarget + 1;
			const UINT downsampleTable = 2 + level * 3;
			if (level > 0)
				Draw(commands, Shader::Downsample, downsampleTable, bloomTarget - 2, bloomTarget, constants);
			constants.sampling[2] = 1;
			constants.sampling[3] = 0;
			Draw(commands, Shader::Blur, downsampleTable + 1, bloomTarget, horizontalBlurTarget, constants);
			constants.sampling[2] = 0;
			constants.sampling[3] = 1;
			Draw(commands, Shader::Blur, downsampleTable + 2, horizontalBlurTarget, bloomTarget, constants);
		}
		// 小さい段から順に拡大して重ねる。にじみの広がりを段階で作るための戻し方。
		for (UINT step = 0; step < BloomLevels - 1; ++step)
		{
			const UINT level = BloomLevels - 2 - step;
			const UINT source = step == 0 ? 9 : 8 - (step - 1) * 2;
			const UINT combinedBloomTarget = 4 + level * 2;
			Draw(commands, Shader::Upsample, 14 + step, source, combinedBloomTarget, constants);
		}
	}
	// 黒・白への寄せとオーバーレイは最後に効かせる。場面転換の見え方をここで決める。
	// オーバーレイが無いときは不透明度を0に落とし、読めない材料を混ぜない。
	constants.cloudEntry = {settings.cloudEntrySeconds, settings.cloudEntryOpacity, 0.f, 0.f};
	constants.sampling[2] = std::clamp(settings.blackBlend, 0.0f, 1.0f);
	constants.sampling[3] = m_overlayAtlas ? std::clamp(settings.overlayOpacity, 0.0f, 1.0f) : 0.0f;
	// ブルームの有無で入力表を切り替える。切ったときに古いブルームが残らないようにするため。
	Composite(commands, settings.bloomEnabled ? 17 : 19, output, constants);
}
