// ============================================================
// ファイル: RendererDevice.cpp
// RendererDevice.cpp：デバイス・スワップチェーン・描画先・パイプライン・バッファの初期化担当。
// 毎フレームのコマンド記録は RendererPasses.cpp 側。ここで作った資源がその前提になる。
// 初期化は同期してよい代わりに、失敗したら場所が分かる形で止める。
// 起動の土台。GPU選びを間違えると内蔵GPUで重くなって、計測も作品の評価もずれる。
// ============================================================
#include "../h/PlaybackShader.h"
#include "Renderer.h"
#include "RiverFlowData.h"
#include "PostProcess.h"
#include "GpuParticles.h"
#include "Atmosphere.h"
#include "VolumetricCloud.h"
#include "GpuCapture.h"
#include "WaterRenderer.h"
#include "TreeVertexPacking.h"
#include "SceneVisibility.h"
#include "WaterMaterialData.h"
#include "AtmosphericWeather.h"
#include "CinematicMenu.h"
#include "LightningEvents.h"

#include <DirectXMath.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include <chrono>
#include <sstream>
#include <utility>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

#include "RendererResources.h"
using namespace RendererDetail;


// ---- デバイスとスワップチェーン ----
// windowは借り物で、スワップチェーンが生きている間ウィンドウも生きている前提。
// 作った資源は全部RendererのComPtrが所有する。失敗は例外で止める。
// displayPacingが有効な時だけ、表示待ち用のイベントを持つ。イベントの所有はRenderer側。
void Renderer::CreateDeviceAndSwapChain(HWND window, UINT width, UINT height, bool displayPacing)
{
#if defined(_DEBUG)
	ComPtr<ID3D12Debug> debugController;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
	{
		debugController->EnableDebugLayer();
	}
#endif

	ComPtr<IDXGIFactory4> factory;
	UINT factoryFlags = 0;
#if defined(_DEBUG)
	factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
#endif
	Check(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");


// 高性能GPUを優先して探す。ソフトウェアアダプタは描画用としては選ばない。
	ComPtr<IDXGIFactory6> factory6;
	if (SUCCEEDED(factory.As(&factory6)))
	{
		for (UINT index = 0; ; ++index)
		{
			ComPtr<IDXGIAdapter1> adapter;
			const HRESULT enumerateResult = factory6->EnumAdapterByGpuPreference(index,
				DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
			if (enumerateResult == DXGI_ERROR_NOT_FOUND)
			{
				break;
			}
			if (FAILED(enumerateResult))
			{
				break;
			}
			DXGI_ADAPTER_DESC1 description{};
			adapter->GetDesc1(&description);
			if (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}
			if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
				IID_PPV_ARGS(&m_device))))
			{
				break;
			}
		}
	}

// 実GPUで作れなかった時だけWARPへ落とす。起動できないより、遅くても開ける方が切り分けやすい。
	if (!m_device)
	{
		ComPtr<IDXGIAdapter> warpAdapter;
		Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&warpAdapter)), "EnumWarpAdapter");
		Check(D3D12CreateDevice(warpAdapter.Get(), D3D_FEATURE_LEVEL_11_0,
			IID_PPV_ARGS(&m_device)), "D3D12CreateDevice (WARP)");
	}

	D3D12_COMMAND_QUEUE_DESC queueDescription{};
	queueDescription.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	queueDescription.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
	Check(m_device->CreateCommandQueue(&queueDescription, IID_PPV_ARGS(&m_commandQueue)), "CreateCommandQueue");

// 実際に選ばれたGPU名とLUIDを残す。速い遅いの話は、どのGPUで測ったかとセットでないと意味がない。
	ComPtr<IDXGIAdapter1> selectedAdapter;
	if (SUCCEEDED(factory->EnumAdapterByLuid(m_device->GetAdapterLuid(),IID_PPV_ARGS(&selectedAdapter))))
	{
		DXGI_ADAPTER_DESC1 description{};
		if (SUCCEEDED(selectedAdapter->GetDesc1(&description)))
		{
			const int count=WideCharToMultiByte(CP_UTF8,0,description.Description,-1,nullptr,0,nullptr,nullptr);
			if(count>0)
			{
				m_adapterName.resize(count);
				WideCharToMultiByte(CP_UTF8,0,description.Description,-1,m_adapterName.data(),count,nullptr,nullptr);
				m_adapterName.pop_back();
			}
			m_adapterVendorId=description.VendorId; m_adapterDeviceId=description.DeviceId;
			m_adapterSoftware=(description.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)!=0;
			std::ostringstream luid;
			luid<<std::hex<<static_cast<UINT>(description.AdapterLuid.HighPart)<<'-'<<description.AdapterLuid.LowPart;
			m_adapterLuid=luid.str();
		}
		selectedAdapter.As(&m_profileAdapter);
	}
	m_profiler=std::make_unique<GpuProfiler>(m_device.Get(),m_commandQueue.Get());


// 表示ペーシングを使う時だけ待てるスワップチェーンにする。待ち方を変えると体感の遅れも変わる。
	DXGI_SWAP_CHAIN_DESC1 swapChainDescription{};
	swapChainDescription.Width = width;
	swapChainDescription.Height = height;
	swapChainDescription.Format = BackBufferFormat;
	swapChainDescription.SampleDesc.Count = 1;
	swapChainDescription.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	swapChainDescription.BufferCount = FrameCount;
	swapChainDescription.Scaling = DXGI_SCALING_STRETCH;
	swapChainDescription.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	m_swapChainFlags = displayPacing ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0;
	swapChainDescription.Flags = m_swapChainFlags;
	ComPtr<IDXGISwapChain1> swapChain;
	Check(factory->CreateSwapChainForHwnd(m_commandQueue.Get(), window,
		&swapChainDescription, nullptr, nullptr, &swapChain), "CreateSwapChainForHwnd");
	Check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
	Check(swapChain.As(&m_swapChain), "Query IDXGISwapChain3");
	if (displayPacing)
	{
		Check(m_swapChain->SetMaximumFrameLatency(2), "SetMaximumFrameLatency");
		m_presentReadyEvent.reset(m_swapChain->GetFrameLatencyWaitableObject());
	}

// RTVはバックバッファ分＋GBuffer4枚＋平面反射1枚。枚数をここで固定して、後段はオフセットで指す。
	D3D12_DESCRIPTOR_HEAP_DESC heapDescription{};
	heapDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	heapDescription.NumDescriptors = FrameCount + 5;
	Check(m_device->CreateDescriptorHeap(&heapDescription, IID_PPV_ARGS(&m_rtvHeap)), "Create RTV heap");
	m_rtvStart = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
	m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

// フレームごとにアロケータを分ける。GPUが読んでいる最中のコマンドをCPUが書き換えないため。
	for (auto& allocator : m_commandAllocators)
	{
		Check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
			IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
	}
	Check(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
	m_fenceEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
	if (!m_fenceEvent)
	{
		throw std::runtime_error("Could not create the GPU fence event.");
	}
	Check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
		m_commandAllocators[0].Get(), nullptr, IID_PPV_ARGS(&m_commandList)), "CreateCommandList");
	Check(m_commandList->Close(), "Close initial command list");
}


// スワップチェーンのバッファをComPtrで保持し、RTVを張る。
// バッファはスワップチェーン所有なので、作り直す前に保持分を手放す必要がある（Resize側）。
void Renderer::CreateRenderTargets()
{
	for (UINT index = 0; index < FrameCount; ++index)
	{
		Check(m_swapChain->GetBuffer(index, IID_PPV_ARGS(&m_renderTargets[index])), "Get swap-chain buffer");
		D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvStart;
		handle.ptr += static_cast<SIZE_T>(index) * m_rtvDescriptorSize;
		m_device->CreateRenderTargetView(m_renderTargets[index].Get(), nullptr, handle);
	}
}


// 深度はR32_TYPELESSで作り、DSVではD32として書く。後でライティング側から深度として読むため。
// ---- 描画先と深度 ----
// 深度の所有はm_depthBuffer。DSVヒープは初回だけ作って使い回す。
// 作り直す時は、旧深度をGPUが読み終わっている前提で呼ぶ。
void Renderer::CreateDepthBuffer()
{

	D3D12_DESCRIPTOR_HEAP_DESC heapDescription{};

	heapDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;

	heapDescription.NumDescriptors = 2 + ShadowPassCount;
	if (!m_dsvHeap)
	{

		Check(m_device->CreateDescriptorHeap(&heapDescription, IID_PPV_ARGS(&m_dsvHeap)), "Create DSV heap");

		m_dsvHandle = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
	}


	// 画面の各点に「いちばん手前にある物の奥行き」を記録する。
	// 例えば、木の後ろに岩を描いても、手前の幹は岩に塗りつぶされない。
	D3D12_RESOURCE_DESC depthDescription{}; // 使わない項目も含め、まず全体をゼロにする。
	depthDescription.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; // 画面と同じ縦横の表を作る。
	depthDescription.Width = m_width;   // 横に並ぶ画素の数。
	depthDescription.Height = m_height; // 縦に並ぶ画素の数。
	depthDescription.DepthOrArraySize = 1; // 今の視点の分だけ一枚用意する。
	depthDescription.MipLevels = 1; // 元の大きさだけ使うので、縮小版は不要。
	depthDescription.Format = DXGI_FORMAT_R32_TYPELESS; // 32ビットの領域。書く時と読む時で用途を変える。
	depthDescription.SampleDesc.Count = 1; // 各画素で奥行きを一度ずつ記録する場所を用意する。
	depthDescription.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN; // GPUに適したメモリの並び方をドライバーに任せる。
	depthDescription.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL; // 描画中に奥行きを比較、更新できるようにする。

	// ここでは初期化に使う値をGPUに知らせる。実際に消す命令は描画の直前に出す。
	D3D12_CLEAR_VALUE clearValue{};
	clearValue.Format = DXGI_FORMAT_D32_FLOAT; // 下の書き込み用の設定と同じ形式にする。
	clearValue.DepthStencil.Depth = 1.0f; // 最初は一番奥。手前の物が描かれるたびに小さな値に置き換わる。

	const D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);

	Check(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &depthDescription,
		D3D12_RESOURCE_STATE_DEPTH_WRITE, &clearValue, IID_PPV_ARGS(&m_depthBuffer)), "Create depth buffer");

	D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};

	// DSVは奥行きの書き込み口。同じメモリを指すので、画像をもう一枚作る必要はない。
	dsv.Format = DXGI_FORMAT_D32_FLOAT;
	dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsv, m_dsvHandle);
}


// GBufferは最初からシェーダ読み取り状態で作る。描く直前に描画先へ、終わったら読み取りへ戻す運用。
void Renderer::CreateGBuffer()
{
	const auto heap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
	for (UINT index = 0; index < m_gBuffer.size(); ++index)
	{
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = m_width;
		desc.Height = m_height;
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = GBufferFormats[index];
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		D3D12_CLEAR_VALUE clear{};
		clear.Format = desc.Format;
		Check(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&m_gBuffer[index])), "Create GBuffer");
		auto rtv = m_rtvStart;
		rtv.ptr += (FrameCount + index) * m_rtvDescriptorSize;
		m_device->CreateRenderTargetView(m_gBuffer[index].Get(), nullptr, rtv);
	}
}


// 平面反射用の色と深度。水面に映す景色を、メインとは別のカメラで一度描くための置き場。
void Renderer::CreateReflectionTargets()
{
	const auto heap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
	D3D12_RESOURCE_DESC desc{};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	desc.Width = m_width;
	desc.Height = m_height;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Format = PostProcess::ColorFormat;
	desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	D3D12_CLEAR_VALUE colorClear{};
	colorClear.Format = desc.Format;
	Check(m_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,&colorClear,IID_PPV_ARGS(&m_reflectionColor)), "Create planar reflection HDR target");
	auto rtv = m_rtvStart;
	rtv.ptr += (FrameCount+4) * m_rtvDescriptorSize;
	m_device->CreateRenderTargetView(m_reflectionColor.Get(),nullptr,rtv);
	desc.Format = DXGI_FORMAT_R32_TYPELESS;
	desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	D3D12_CLEAR_VALUE depthClear{};
	depthClear.Format = DXGI_FORMAT_D32_FLOAT;
	depthClear.DepthStencil.Depth = 1.0f;
	Check(m_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
		D3D12_RESOURCE_STATE_DEPTH_WRITE,&depthClear,IID_PPV_ARGS(&m_reflectionDepth)), "Create planar reflection depth target");
	D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
	dsv.Format = DXGI_FORMAT_D32_FLOAT;
	dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
	auto depthHandle = m_dsvHandle;
	depthHandle.ptr += (1+ShadowPassCount) * m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
	m_device->CreateDepthStencilView(m_reflectionDepth.Get(),&dsv,depthHandle);
}


// SRVテーブルは「通常／反射」×マテリアル分を先に全部作る。描画中はテーブルの先頭をずらすだけで切り替える。
// 川底のテクスチャだけ地形マテリアルから引く。川の見た目は地形側の素材と揃えたいため。
// SRVは資源を所有しない。指す先のテクスチャやGBufferが生きている間だけ有効なので、
// 資源を差し替えたらテーブルも張り直す。
void Renderer::CreateSceneDescriptorTables()
{
	const UINT stride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	const auto start = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
	const ProductionMaterial* riverbed = nullptr;
	for (const auto& model : m_productionModels)
		if (model.mesh.name == "forest_terrain" && model.materials.size() >= 3)
			riverbed = &m_productionMaterials.at(model.materials[2]);

// スロット番号はシェーダ側のレジスタと対応させて固定する。GBuffer・深度・影・反射・環境を同じ並びで渡す。
	const auto materialTableCount = 2 + 2 * m_productionMaterials.size();
	for (UINT table = 0; table < materialTableCount; ++table) for (UINT index = 0; index < SceneSrvCount; ++index)
	{
		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture2D.MipLevels = 1;
		srv.Format = DXGI_FORMAT_R32_FLOAT;
		ID3D12Resource* resource = nullptr;
		if (index == 0) {resource = m_texture.Get(); srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;}
		else if (index <= 4) {resource = m_gBuffer[index-1].Get(); srv.Format = GBufferFormats[index-1];}
		else if (index == 5) resource = table % 2 == 0 ? m_depthBuffer.Get() : m_reflectionDepth.Get();
		else if (index == 6)
		{
			resource = m_directionalShadow.Get();
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
			srv.Texture2DArray.MipLevels = 1;
			srv.Texture2DArray.ArraySize = CascadeCount;
		}
		else if (index == 7) resource = m_spotShadow.Get();
		else if (index == 8)
		{
			resource = m_pointShadow.Get();
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
			srv.TextureCube.MipLevels = 1;
		}
		else
		{
			srv.Format = PostProcess::ColorFormat;

			if (index == 9 && table % 2 == 0) resource = m_reflectionColor.Get();
		}
		if (index >= 11) { srv.Format=DXGI_FORMAT_R8G8B8A8_UNORM; }
// ベースカラーだけsRGBで読み、法線などはそのまま読む。ここを揃えるとライティングが静かにずれる。
		if (table >= 2 && (index == 0 || index == 11 || index == 12))
		{
			const UINT channel=index == 0 ? 0 : index-10;
			resource=m_productionMaterials[(table-2)/2].textures[channel].Get();
			srv.Format=channel == 0 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
			srv.Texture2D.MipLevels=resource->GetDesc().MipLevels;
		}
		if(index==13) { resource=m_environment.Get(); srv.Format=DXGI_FORMAT_R16G16B16A16_FLOAT; srv.Texture2D.MipLevels=resource?resource->GetDesc().MipLevels:1; }
		if(index==14) { resource=m_brdf.Get(); srv.Format=DXGI_FORMAT_R16G16_FLOAT; }

		if (index >= 15)
		{
			const UINT channel = index - 15;
			resource = riverbed ? riverbed->textures[channel].Get() : nullptr;
			srv.Format = channel == 0 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
			srv.Texture2D.MipLevels = resource ? resource->GetDesc().MipLevels : 1;
		}
		auto handle = start;
		handle.ptr += (table*SceneSrvCount+index)*stride;
		m_device->CreateShaderResourceView(resource,&srv,handle);
	}
}

// 品質変更は影マップを作り直すので、先にGPUを止める。古い資源を参照している空と水も張り直す。
// 品質変更の入口。同じ品質なら何もしない。
// 先にGPUの完了を待ってから影マップを作り直し、影を指す空と水も張り直す。
void Renderer::SetQuality(QualityPreset preset)
{
	if (preset == m_quality) return;

	WaitForGpu();
	m_quality = preset;
	CreateShadowMaps();
	CreateSceneDescriptorTables();
	if (m_atmosphere) m_atmosphere->RebindResources(m_depthBuffer.Get(), m_directionalShadow.Get(),m_reflectionDepth.Get());
	if (m_water) m_water->RebindResources(m_reflectionColor.Get(),m_environment.Get(),m_directionalShadow.Get(),m_waterNormal.Get());
}


// 影は方向光カスケード・スポット・ポイントライトの6面。解像度は品質プリセットで決める。
// 影マップの所有はRenderer側のComPtr。作り直しでは旧資源をResetしてから作るので、
// 呼ぶ前にGPUが旧影マップを読み終わっている前提。DSVの枠位置は固定の並び。
void Renderer::CreateShadowMaps()
{
	m_emptyShadowMaps.fill(false);
	const ShadowQuality quality = GetShadowQuality(m_quality);
	const auto heap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
	const UINT dsvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
	auto create = [&](ComPtr<ID3D12Resource>& resource, UINT resolution, UINT slices, UINT firstDsv)
	{
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = resolution;
		desc.Height = resolution;
		desc.DepthOrArraySize = static_cast<UINT16>(slices);
		desc.MipLevels = 1;
		desc.Format = DXGI_FORMAT_R32_TYPELESS;
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
		D3D12_CLEAR_VALUE clear{};
		clear.Format = DXGI_FORMAT_D32_FLOAT;
		clear.DepthStencil.Depth = 1.0f;
		resource.Reset();
		Check(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&resource)), "Create shadow depth texture");
		for (UINT slice = 0; slice < slices; ++slice)
		{
			D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
			dsv.Format = DXGI_FORMAT_D32_FLOAT;
			if (slices == 1) dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
			else
			{
				dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
				dsv.Texture2DArray.FirstArraySlice = slice;
				dsv.Texture2DArray.ArraySize = 1;
			}
			auto handle = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
			handle.ptr += (firstDsv + slice) * dsvStride;
			m_device->CreateDepthStencilView(resource.Get(), &dsv, handle);
		}
	};
// 作りたてはシェーダ読み取り状態。影パス側で深度書き込みへ切り替え、終わったら戻す。
	create(m_directionalShadow, quality.mapResolution, CascadeCount, 1);
	create(m_spotShadow, quality.mapResolution, 1, 1 + CascadeCount);
	create(m_pointShadow, quality.pointResolution, 6, 2 + CascadeCount);
}


// ルートシグネチャはフレーム定数・SRVテーブル・ドロー定数の3つに絞る。描画ごとの差し替えを少なくしたい。
// ---- パイプライン ----
// ルートシグネチャとPSOを作る。シェーダのblobは生成時だけ持ち、作ったら解放してよい。
// 失敗は例外。半端なパイプラインで描画へ進まない。
void Renderer::CreatePipeline()
{

	D3D12_DESCRIPTOR_RANGE textureRange{};
	textureRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	textureRange.NumDescriptors = SceneSrvCount;
	textureRange.BaseShaderRegister = 0;
	textureRange.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
	D3D12_ROOT_PARAMETER parameters[3]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[0].Descriptor.ShaderRegister = 0;
	parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable.NumDescriptorRanges = 1;
	parameters[1].DescriptorTable.pDescriptorRanges = &textureRange;
	parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[2].Descriptor.ShaderRegister = 1;
	parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
// サンプラは用途で分ける。通常は繰り返し、影は比較サンプラで範囲外を明るく、反射は端で伸びないようクランプ。
	D3D12_STATIC_SAMPLER_DESC samplers[3]{};
	auto& sampler = samplers[0];
	sampler.Filter = D3D12_FILTER_ANISOTROPIC;
	sampler.MaxAnisotropy=8;
	sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ShaderRegister = 0;
	sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	auto& shadowSampler = samplers[1];
	shadowSampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
	shadowSampler.AddressU = shadowSampler.AddressV = shadowSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	shadowSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
	shadowSampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
	shadowSampler.MaxLOD = D3D12_FLOAT32_MAX;
	shadowSampler.ShaderRegister = 1;
	shadowSampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	auto& reflectionSampler = samplers[2];
	reflectionSampler = sampler;
	reflectionSampler.AddressU = reflectionSampler.AddressV = reflectionSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	reflectionSampler.ShaderRegister = 2;
	D3D12_ROOT_SIGNATURE_DESC rootDescription{};
	rootDescription.NumParameters = static_cast<UINT>(std::size(parameters));
	rootDescription.pParameters = parameters;
	rootDescription.NumStaticSamplers = static_cast<UINT>(std::size(samplers));
	rootDescription.pStaticSamplers = samplers;
	rootDescription.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	ComPtr<ID3DBlob> serializedRoot;
	ComPtr<ID3DBlob> errorBlob;
	const HRESULT serializeResult = D3D12SerializeRootSignature(&rootDescription,
		D3D_ROOT_SIGNATURE_VERSION_1, &serializedRoot, &errorBlob);
	if (FAILED(serializeResult))
	{
		const char* details = errorBlob ? static_cast<const char*>(errorBlob->GetBufferPointer()) : "";
		throw std::runtime_error(std::string("D3D12SerializeRootSignature failed: ") + details);
	}
	Check(m_device->CreateRootSignature(0, serializedRoot->GetBufferPointer(),
		serializedRoot->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature)), "CreateRootSignature");

// シェーダは厳格モードでコンパイルする。曖昧な書き方を通すと、後で別の環境でだけ壊れる。
	const std::wstring shaderPath = ShaderPath();
	ComPtr<ID3DBlob> vertexShader;
	ComPtr<ID3DBlob> pixelShader;
	const UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSMain", "vs_5_0", compileFlags, 0, &vertexShader, &errorBlob), "Compile TexturedMesh vertex shader");
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"GBufferMain", "ps_5_0", compileFlags, 0, &pixelShader, &errorBlob), "Compile GBuffer pixel shader");


// 頂点にはマテリアル情報と色も持たせる。プロシージャルな形状でも見た目を頂点側で変えられるようにするため。
	const D3D12_INPUT_ELEMENT_DESC inputElements[] =
	{
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "MATERIAL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
	};
// ジオメトリ用はGBuffer4枚へ同時に出す。カリングなしは、裏面も見える葉や薄い形状を落とさないため。
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
	pipeline.InputLayout = { inputElements, static_cast<UINT>(std::size(inputElements)) };
	pipeline.pRootSignature = m_rootSignature.Get();
	pipeline.VS = { vertexShader->GetBufferPointer(), vertexShader->GetBufferSize() };
	pipeline.PS = { pixelShader->GetBufferPointer(), pixelShader->GetBufferSize() };
	pipeline.BlendState.AlphaToCoverageEnable = FALSE;
	pipeline.BlendState.IndependentBlendEnable = FALSE;
	D3D12_RENDER_TARGET_BLEND_DESC& blend = pipeline.BlendState.RenderTarget[0];
	blend.BlendEnable = FALSE;
	blend.LogicOpEnable = FALSE;
	blend.SrcBlend = D3D12_BLEND_ONE;
	blend.DestBlend = D3D12_BLEND_ZERO;
	blend.BlendOp = D3D12_BLEND_OP_ADD;
	blend.SrcBlendAlpha = D3D12_BLEND_ONE;
	blend.DestBlendAlpha = D3D12_BLEND_ZERO;
	blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
	blend.LogicOp = D3D12_LOGIC_OP_NOOP;
	blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	pipeline.SampleMask = UINT_MAX;
	pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	pipeline.RasterizerState.DepthClipEnable = TRUE;
	pipeline.DepthStencilState.DepthEnable = TRUE;
	pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
	pipeline.DepthStencilState.StencilEnable = FALSE;
	pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pipeline.NumRenderTargets = 4;
	for (UINT index = 0; index < 4; ++index) pipeline.RTVFormats[index] = GBufferFormats[index];
	pipeline.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	pipeline.SampleDesc.Count = 1;
	Check(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_pipelineState)), "CreateGraphicsPipelineState");
// 木は種類ごとにパイプラインを分ける。静的・パック済み・遠景インポスターで、頂点の持ち方が違うため。
// 木が重くてLODを入れた結果、実測で20.17msから16.66msまで下がった。ここはその受け皿。
	auto staticTreePipeline=pipeline;
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSStaticTree", "vs_5_0", compileFlags, 0, &vertexShader, &errorBlob), "Compile static tree vertex shader");
	staticTreePipeline.VS={vertexShader->GetBufferPointer(),vertexShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&staticTreePipeline,IID_PPV_ARGS(&m_treeStaticPipeline)), "Create static tree pipeline");

// パック済み頂点は要素を減らして転送量を下げる。木の本数が多い場面では、頂点の太さがそのまま効く。
	// 位置・法線・UVはスロット0。色だけはスロット1から読み、材質単位で共有できるようにする。
    const D3D12_INPUT_ELEMENT_DESC packedElements[]{
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,offsetof(PackedTreeVertex,position),D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,offsetof(PackedTreeVertex,normal),D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,offsetof(PackedTreeVertex,uv),D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT,1,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}};
    auto packedPipeline=pipeline;
	packedPipeline.InputLayout={packedElements,static_cast<UINT>(std::size(packedElements))};
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSPackedTree","vs_5_0",compileFlags,0,&vertexShader,&errorBlob),"Compile packed tree vertex shader");
	packedPipeline.VS={vertexShader->GetBufferPointer(),vertexShader->GetBufferSize()};
	ComPtr<ID3DBlob> foliageShader;
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"FoliagePS", "ps_5_0", compileFlags, 0, &foliageShader, &errorBlob), "Compile foliage PS");
	auto foliagePipeline = packedPipeline;
	foliagePipeline.PS = {foliageShader->GetBufferPointer(), foliageShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&foliagePipeline, IID_PPV_ARGS(&m_foliagePipeline)), "Create foliage pipeline");
	Check(m_device->CreateGraphicsPipelineState(&packedPipeline,IID_PPV_ARGS(&m_treePackedPipeline)),"Create packed tree pipeline");
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSStaticPackedTree","vs_5_0",compileFlags,0,&vertexShader,&errorBlob),"Compile static packed tree vertex shader");
	packedPipeline.VS={vertexShader->GetBufferPointer(),vertexShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&packedPipeline,IID_PPV_ARGS(&m_treePackedStaticPipeline)),"Create static packed tree pipeline");
	// 不透明な森の本画面だけ、葉の切り抜きが不要な描画経路を使う。
	ComPtr<ID3DBlob> opaqueForestShader;
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"OpaqueForestPS", "ps_5_0", compileFlags, 0, &opaqueForestShader, &errorBlob), "Compile opaque forest PS");
	auto opaqueForest = packedPipeline;
	opaqueForest.PS = {opaqueForestShader->GetBufferPointer(), opaqueForestShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&opaqueForest, IID_PPV_ARGS(&m_opaqueForestPipeline)), "Create opaque forest pipeline");

// 影パスは色を出さず深度だけ書く。バイアスはアクネと影の浮きの綱引きなので、傾斜分も付ける。
	D3D12_GRAPHICS_PIPELINE_STATE_DESC shadowPipeline = pipeline;
// 遠くの木は板に焼いた絵で済ませる。影側は深度バイアスを入れて、板特有の縞を抑える。
	auto impostorPipeline = pipeline;
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSImpostor","vs_5_0",compileFlags,0,&vertexShader,&errorBlob),"Compile tree impostor VS");
	impostorPipeline.VS={vertexShader->GetBufferPointer(),vertexShader->GetBufferSize()};
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"ImpostorGBuffer","ps_5_0",compileFlags,0,&pixelShader,&errorBlob),"Compile tree impostor GBuffer");
	impostorPipeline.PS={pixelShader->GetBufferPointer(),pixelShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&impostorPipeline,IID_PPV_ARGS(&m_treeImpostorPipeline)),"Create tree impostor pipeline");
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"LevelImpostorGBuffer","ps_5_0",compileFlags,0,&pixelShader,&errorBlob),"Compile level tree impostor");
	impostorPipeline.PS={pixelShader->GetBufferPointer(),pixelShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&impostorPipeline,IID_PPV_ARGS(&m_levelImpostorPipeline)),"Create level tree impostor pipeline");
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"ImpostorShadow","ps_5_0",compileFlags,0,&pixelShader,&errorBlob),"Compile tree impostor shadow");
	impostorPipeline.PS={pixelShader->GetBufferPointer(),pixelShader->GetBufferSize()};
	impostorPipeline.NumRenderTargets=0;
	for(auto& format:impostorPipeline.RTVFormats)format=DXGI_FORMAT_UNKNOWN;

	impostorPipeline.RasterizerState.DepthBias=100;
	Check(m_device->CreateGraphicsPipelineState(&impostorPipeline,IID_PPV_ARGS(&m_treeImpostorShadowPipeline)),"Create tree impostor shadow pipeline");
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"ShadowVS", "vs_5_0", compileFlags, 0, &vertexShader, &errorBlob), "Compile shadow vertex shader");
	shadowPipeline.VS = {vertexShader->GetBufferPointer(), vertexShader->GetBufferSize()};
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"ShadowPS", "ps_5_0", compileFlags, 0, &pixelShader, &errorBlob), "Compile shadow pixel shader");
	shadowPipeline.PS = {pixelShader->GetBufferPointer(), pixelShader->GetBufferSize()};
	shadowPipeline.NumRenderTargets = 0;
	for (auto& format : shadowPipeline.RTVFormats) format = DXGI_FORMAT_UNKNOWN;
	shadowPipeline.RasterizerState.SlopeScaledDepthBias = 1.5f;
	shadowPipeline.RasterizerState.DepthBiasClamp = 0.002f;
	Check(m_device->CreateGraphicsPipelineState(&shadowPipeline, IID_PPV_ARGS(&m_shadowPipeline)), "Create shadow pipeline");
	auto packedShadowPipeline=shadowPipeline;
	packedShadowPipeline.InputLayout={packedElements,static_cast<UINT>(std::size(packedElements))};
	Check(LoadPlaybackShader(shaderPath.c_str(),nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"PackedTreeShadowVS","vs_5_0",compileFlags,0,&vertexShader,&errorBlob),"Compile packed tree shadow vertex shader");
	packedShadowPipeline.VS={vertexShader->GetBufferPointer(),vertexShader->GetBufferSize()};
	Check(m_device->CreateGraphicsPipelineState(&packedShadowPipeline,IID_PPV_ARGS(&m_treePackedShadowPipeline)),"Create packed tree shadow pipeline");
// 不透明な木の影は位置だけ読んでピクセルシェーダなし。切り抜きが要らない木まで同じ重さにしない。
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"OpaqueTreeShadowVS", "vs_5_0", compileFlags, 0, &vertexShader, &errorBlob), "Compile opaque tree shadow vertex shader");
	shadowPipeline.VS = {vertexShader->GetBufferPointer(), vertexShader->GetBufferSize()};
	shadowPipeline.PS = {};
	shadowPipeline.InputLayout={inputElements,1};  

	Check(m_device->CreateGraphicsPipelineState(&shadowPipeline, IID_PPV_ARGS(&m_treeOpaqueShadowPipeline)), "Create opaque tree shadow pipeline");
// ライティングはフルスクリーンの三角形1枚。深度テストなしで、GBufferを読むだけのパスにする。
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"VSFullScreen", "vs_5_0", compileFlags, 0, &vertexShader, &errorBlob), "Compile fullscreen vertex shader");
	Check(LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		"LightingPS", "ps_5_0", compileFlags, 0, &pixelShader, &errorBlob), "Compile lighting pixel shader");

	pipeline.InputLayout = {};
	pipeline.VS = {vertexShader->GetBufferPointer(), vertexShader->GetBufferSize()};
	pipeline.PS = {pixelShader->GetBufferPointer(), pixelShader->GetBufferSize()};
	pipeline.DepthStencilState.DepthEnable = FALSE;
	pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
	pipeline.DSVFormat = DXGI_FORMAT_UNKNOWN;
	pipeline.NumRenderTargets = 1;
	for (auto& format : pipeline.RTVFormats) format = DXGI_FORMAT_UNKNOWN;
	pipeline.RTVFormats[0] = PostProcess::ColorFormat;
	Check(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_lightingPipeline)), "Create lighting pipeline");
}


// ---- バッファ転送 ----
// 手続き生成の形状をGPUへ上げる。頂点数と索引数はここで確定し、描画側が前提にする。
void Renderer::CreateMeshBuffers()
{
	const ProceduralGeometry geometry = BuildProceduralGeometry();
	m_meshes = geometry.meshes;
	m_indexCount = static_cast<UINT>(geometry.indices.size());
	m_vertexCount = static_cast<UINT>(geometry.vertices.size());
	UploadMeshBuffers(geometry, m_vertexBuffer, m_indexBuffer);

	const ProceduralGeometry forest = BuildForestGeometry();
	m_forestMeshes = forest.meshes;
	m_forestIndexCount = static_cast<UINT>(forest.indices.size());
	m_forestVertexCount = static_cast<UINT>(forest.vertices.size());
	UploadMeshBuffers(forest, m_forestVertexBuffer, m_forestIndexBuffer);
}


// アップロード用からGPU側のバッファへコピーする。初期化時だけ同期して、描画中は触らない。
// geometryは借り物で、関数が終わるまで生きている前提。
// 出来上がったバッファの所有は引数のComPtrへ移る。アップロード用は関数内の所有で、
// コピーの完了を待ってから戻るので、戻った時点で描画に使えて、アップロード用も解放してよい。
// Mapした領域はUnmapしてからコピーを積む。
void Renderer::UploadMeshBuffers(const ProceduralGeometry& geometry,
	ComPtr<ID3D12Resource>& vertexBuffer, ComPtr<ID3D12Resource>& indexBuffer, VertexLayout layout,
	DXGI_FORMAT indexFormat)
{
	const auto& vertices = geometry.vertices;
	const auto& indices = geometry.indices;
	const D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
	const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
	// 元の配列は変えず、GPUに送る分だけ詰め直す。
    std::vector<PackedTreeVertex> colored;
    std::vector<CompactTreeVertex> compact;
    const void* vertexData = vertices.data();
    size_t dataBytes = vertices.size() * sizeof(SceneVertex);
    if (layout == VertexLayout::SharedColor)
    {
        compact.reserve(vertices.size());
        for (const auto& vertex : vertices) compact.push_back(PackCompactTreeVertex(vertex));
        vertexData = compact.data();
        dataBytes = compact.size() * sizeof(CompactTreeVertex);
    }
    else if (layout == VertexLayout::Colored)
    {
        colored.reserve(vertices.size());
        for (const auto& vertex : vertices) colored.push_back(PackTreeVertex(vertex));
        vertexData = colored.data();
        dataBytes = colored.size() * sizeof(PackedTreeVertex);
    }
    const bool use16BitIndices = indexFormat == DXGI_FORMAT_R16_UINT;
    const UINT64 vertexBytes = dataBytes + (compact.empty() ? 0 : sizeof(SharedTreeColors));
    const UINT64 indexBytes = indices.size() * (use16BitIndices ? sizeof(std::uint16_t) : sizeof(std::uint32_t));
	const D3D12_RESOURCE_DESC vertexDescription = BufferDescription(vertexBytes);
	const D3D12_RESOURCE_DESC indexDescription = BufferDescription(indexBytes);
	ComPtr<ID3D12Resource> vertexUpload;
	ComPtr<ID3D12Resource> indexUpload;
	Check(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vertexDescription,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&vertexBuffer)), "Create default vertex buffer");
	Check(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &indexDescription,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&indexBuffer)), "Create default index buffer");
	Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &vertexDescription,
		D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertexUpload)), "Create vertex upload buffer");
	Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &indexDescription,
		D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&indexUpload)), "Create index upload buffer");
	void* mapped = nullptr;
	const D3D12_RANGE noRead{0, 0};
	Check(vertexUpload->Map(0, &noRead, &mapped), "Map vertex upload buffer");
	std::memcpy(mapped, vertexData, dataBytes);
    if (!compact.empty())
        std::memcpy(static_cast<std::byte*>(mapped) + dataBytes, SharedTreeColors, sizeof(SharedTreeColors));
    vertexUpload->Unmap(0, nullptr);
	Check(indexUpload->Map(0, &noRead, &mapped), "Map index upload buffer");

	if (use16BitIndices)
		std::transform(indices.begin(), indices.end(), static_cast<std::uint16_t*>(mapped),
			[](std::uint32_t index) { return static_cast<std::uint16_t>(index); });
	else
		std::memcpy(mapped, indices.data(), static_cast<size_t>(indexBytes));
	indexUpload->Unmap(0, nullptr);

// コピーが終わったら頂点・インデックスとして読める状態へ遷移させる。状態を曖昧なまま描画に入らない。
	Check(m_commandAllocators[0]->Reset(), "Reset mesh upload allocator");
	Check(m_commandList->Reset(m_commandAllocators[0].Get(), nullptr), "Reset mesh upload command list");
	m_commandList->CopyBufferRegion(vertexBuffer.Get(), 0, vertexUpload.Get(), 0, vertexBytes);
	m_commandList->CopyBufferRegion(indexBuffer.Get(), 0, indexUpload.Get(), 0, indexBytes);
	D3D12_RESOURCE_BARRIER barriers[2]{};
	for (auto& barrier : barriers)
	{
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
		barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
	}
	barriers[0].Transition.pResource = vertexBuffer.Get();
	barriers[1] = barriers[0];
	barriers[1].Transition.pResource = indexBuffer.Get();
	barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_INDEX_BUFFER;
	m_commandList->ResourceBarrier(2, barriers);
	Check(m_commandList->Close(), "Close mesh upload command list");
	ID3D12CommandList* commandLists[]{m_commandList.Get()};
	m_commandQueue->ExecuteCommandLists(1, commandLists);
	SubmitAndWait();
}


// チェッカーは素材が無くてもUVとマテリアルの割り当てを確認できるように置く。見た目の本命ではない。
// チェッカーの所有はm_texture。転送用バッファは関数内の所有で、完了を待ってから戻る。
void Renderer::CreateCheckerTexture()
{
	std::vector<std::uint8_t> pixels(TextureWidth * TextureHeight * 4);
	for (UINT y = 0; y < TextureHeight; ++y)
	{
		for (UINT x = 0; x < TextureWidth; ++x)
		{
			const bool alternate = ((x / 32) + (y / 32)) % 2 != 0;
			const size_t offset = (static_cast<size_t>(y) * TextureWidth + x) * 4;
			pixels[offset + 0] = alternate ? 45 : 30;
			pixels[offset + 1] = alternate ? 190 : 90;
			pixels[offset + 2] = alternate ? 205 : 235;
			pixels[offset + 3] = 255;
		}
	}

	D3D12_RESOURCE_DESC textureDescription{};
	textureDescription.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	textureDescription.Width = TextureWidth;
	textureDescription.Height = TextureHeight;
	textureDescription.DepthOrArraySize = 1;
	textureDescription.MipLevels = 1;
	textureDescription.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	textureDescription.SampleDesc.Count = 1;
	textureDescription.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
	const D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);
	Check(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &textureDescription,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_texture)), "Create checker texture");

	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT rows = 0;
	UINT64 rowBytes = 0;
	UINT64 uploadBytes = 0;
// テクスチャ転送は行ピッチの余白があるので、行ごとにコピーする。詰めて書くと絵が斜めにずれる。
	m_device->GetCopyableFootprints(&textureDescription, 0, 1, 0, &footprint, &rows, &rowBytes, &uploadBytes);
	const D3D12_RESOURCE_DESC uploadDescription = BufferDescription(uploadBytes);
	const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
	ComPtr<ID3D12Resource> textureUpload;
	Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDescription,
		D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&textureUpload)), "Create texture upload buffer");
	void* mapped = nullptr;
	const D3D12_RANGE noRead{0, 0};
	Check(textureUpload->Map(0, &noRead, &mapped), "Map texture upload buffer");
	for (UINT row = 0; row < rows; ++row)
	{
		std::memcpy(static_cast<std::uint8_t*>(mapped) + footprint.Offset + row * footprint.Footprint.RowPitch,
			pixels.data() + static_cast<size_t>(row) * TextureWidth * 4,
			static_cast<size_t>(rowBytes));
	}
	textureUpload->Unmap(0, nullptr);

	Check(m_commandAllocators[0]->Reset(), "Reset texture upload allocator");
	Check(m_commandList->Reset(m_commandAllocators[0].Get(), nullptr), "Reset texture upload command list");
	D3D12_TEXTURE_COPY_LOCATION source{};
	source.pResource = textureUpload.Get();
	source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	source.PlacedFootprint = footprint;
	D3D12_TEXTURE_COPY_LOCATION destination{};
	destination.pResource = m_texture.Get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	m_commandList->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
	D3D12_RESOURCE_BARRIER toShader{};
	toShader.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	toShader.Transition.pResource = m_texture.Get();
	toShader.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	toShader.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
	toShader.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
	m_commandList->ResourceBarrier(1, &toShader);
	Check(m_commandList->Close(), "Close texture upload command list");
	ID3D12CommandList* commandLists[]{m_commandList.Get()};
	m_commandQueue->ExecuteCommandLists(1, commandLists);
	SubmitAndWait();
}


// フレーム定数はフレーム分をマップしっぱなしにする。毎フレームMapし直す手間と、GPUとの競合を避けるため。
// フレーム定数と軌跡バッファはフレーム分をMapしっぱなしにする。
// m_mapped〜は対応するComPtrが生きている間だけ有効で、UnmapはRendererの破棄時。
// 書く枠はフレームで分けるので、その枠をGPUが読み終わってから書く前提。
void Renderer::CreateFrameConstants()
{
	const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
	const D3D12_RESOURCE_DESC bufferDescription = BufferDescription(ConstantBufferSize);
	const D3D12_RANGE noRead{0, 0};
	for (UINT index = 0; index < FrameCount; ++index)
	{
		Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bufferDescription,
			D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_frameConstants[index])), "Create frame constant buffer");
		Check(m_frameConstants[index]->Map(0, &noRead, &m_mappedFrameConstants[index]), "Map frame constant buffer");
		const auto trailDescription = BufferDescription(TrailBufferSize);
		Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &trailDescription,
			D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_trailBuffers[index])), "Create trail upload buffer");
		Check(m_trailBuffers[index]->Map(0, &noRead, &m_mappedTrailBuffers[index]), "Map trail upload buffer");
	}
}


// 初期化のコピー完了を待つためだけの同期。毎フレームの描画で使うとCPUとGPUが直列になってしまう。
// 積んだコマンドを実行して、フェンスで完了まで待つ。初期化と転送専用。
// 待つためのイベントはRenderer所有。毎フレームの描画では使わない。
void Renderer::SubmitAndWait()
{

	const UINT64 fenceValue = m_nextFenceValue++;
	Check(m_commandQueue->Signal(m_fence.Get(), fenceValue), "Signal upload fence");
	if (m_fence->GetCompletedValue() < fenceValue)
	{
		Check(m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent.get()), "Wait for upload fence");
		WaitForSingleObject(m_fenceEvent.get(), INFINITE);
	}
}

