// ============================================================
// ファイル: RendererCapture.cpp
// 描き終わった画面をCPU側へ読み戻す担当。PNG保存と生ピクセルの受け渡し。
// 撮影は毎フレームの仕事ではないので、速さより「確実に今の絵が取れる」ことを優先する。
// ============================================================
#include "Renderer.h"
#include "RendererResources.h"
#include <d3d12sdklayers.h>
#include <wincodec.h>
#include <ostream>
#include <cstring>

using Microsoft::WRL::ComPtr;
using namespace RendererDetail;



// 直近に描いたフレームを読み戻す。描く前に呼ばれたら、古い絵を返さず止める。
// 所有権: 読み戻しバッファは関数内のComPtr。コピーのフェンス完了を待ってからMapし、
// 画素をvectorへ写してUnmapする。戻り値の所有は呼び出し側。
// 前提: 直前にフレームを描いていること。描いていないと例外。
std::vector<std::byte> Renderer::ReadbackFrame()
{
	// 先にGPU側のエラーを拾う。壊れた絵を正常な撮影結果として渡さないため。
	ValidateGpu();
	if (m_lastRenderedIndex>=FrameCount) throw std::runtime_error("Render a frame before capturing it.");

	// 読み戻すのは最後に描いたバッファ。描画中のものを触らないよう、完了を待ってから始める。
	const UINT renderedIndex = m_lastRenderedIndex;
	WaitForFrame(renderedIndex);
	Check(m_commandAllocators[renderedIndex]->Reset(), "Reset capture command allocator");
	Check(m_commandList->Reset(m_commandAllocators[renderedIndex].Get(), nullptr), "Reset capture command list");
	const D3D12_RESOURCE_DESC textureDescription = m_renderTargets[renderedIndex]->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
	UINT rows = 0;
	UINT64 rowSize = 0;
	UINT64 totalBytes = 0;
	// GPU側の行幅は水増しされることがある。実際の配置を聞いてから受け皿を作る。
	m_device->GetCopyableFootprints(&textureDescription, 0, 1, 0, &footprint, &rows, &rowSize, &totalBytes);
	const D3D12_HEAP_PROPERTIES readbackHeap = HeapProperties(D3D12_HEAP_TYPE_READBACK);
	const D3D12_RESOURCE_DESC readbackDescription = BufferDescription(totalBytes);
	ComPtr<ID3D12Resource> readback;
	Check(m_device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &readbackDescription,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)), "Create capture readback buffer");

	// 表示用の状態のままではコピー元にできない。用途を切り替えて、終わったら表示用に戻す。
	// 戻し忘れると次の表示で問題になる。
	const auto toCopy = TransitionBarrier(m_renderTargets[renderedIndex].Get(), D3D12_RESOURCE_STATE_PRESENT,
		D3D12_RESOURCE_STATE_COPY_SOURCE);
	m_commandList->ResourceBarrier(1, &toCopy);
	D3D12_TEXTURE_COPY_LOCATION source{};
	source.pResource = m_renderTargets[renderedIndex].Get();
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination{};
	destination.pResource = readback.Get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint = footprint;
	m_commandList->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
	D3D12_RESOURCE_BARRIER toPresent = toCopy;
	toPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
	toPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
	m_commandList->ResourceBarrier(1, &toPresent);
	Check(m_commandList->Close(), "Close capture command list");
	ID3D12CommandList* commandLists[]{m_commandList.Get()};
	m_commandQueue->ExecuteCommandLists(1, commandLists);
	const UINT64 fenceValue = m_nextFenceValue++;
	m_frameFenceValues[renderedIndex] = fenceValue;
	Check(m_commandQueue->Signal(m_fence.Get(), fenceValue), "Signal capture fence");

	// コピーが終わるまで待ってから読む。待たずに読むと途中までの絵になる。
	WaitForFrame(renderedIndex);
	std::vector<std::byte> pixels(static_cast<size_t>(rowSize) * rows);
	void* mappedData = nullptr;
	const D3D12_RANGE readRange{0, static_cast<SIZE_T>(totalBytes)};
	Check(readback->Map(0, &readRange, &mappedData), "Map capture readback buffer");


	const auto* sourcePixels = static_cast<const std::byte*>(mappedData) + footprint.Offset;
	// 水増しされた行幅のまま渡すと受け手がずれる。隙間を除いて詰め直す。
	for (UINT row = 0; row < rows; ++row)
		std::memcpy(pixels.data() + row * rowSize, sourcePixels + row * static_cast<size_t>(footprint.Footprint.RowPitch), static_cast<size_t>(rowSize));
	readback->Unmap(0, nullptr);
	return pixels;
}


// 生ピクセルをそのまま流す。形式変換は受け手に任せる一番単純な出口。
void Renderer::CaptureFrameToRgba(std::ostream& output)
{
	const auto pixels = ReadbackFrame();
	output.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
	if (!output) throw std::runtime_error("Could not stream the rendered frame.");
}


// PNG保存はOS標準のWICに任せる。自前で圧縮を書く理由がない。
// WICのComPtrは関数内だけで、書き終わったら解放してよい。失敗は例外。
void Renderer::CaptureFrameToPng(const wchar_t* filePath)
{
	auto pixels = ReadbackFrame();
	const UINT rowSize = m_width * 4;
	// COMは初期化した側が後片付けする。既に初期化済みなら、こちらでは閉じない。
	const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	const bool uninitializeCom = SUCCEEDED(comResult);
	if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE)
	{
		Check(comResult, "Initialize COM for PNG capture");
	}
	try
	{
		ComPtr<IWICImagingFactory> factory;
		Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&factory)), "Create WIC imaging factory");
		ComPtr<IWICStream> stream;
		Check(factory->CreateStream(&stream), "Create WIC stream");
		Check(stream->InitializeFromFilename(filePath, GENERIC_WRITE), "Open PNG output");
		ComPtr<IWICBitmapEncoder> encoder;
		Check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Create PNG encoder");
		Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Initialize PNG encoder");
		ComPtr<IWICBitmapFrameEncode> frame;
		ComPtr<IPropertyBag2> properties;
		Check(encoder->CreateNewFrame(&frame, &properties), "Create PNG frame");
		Check(frame->Initialize(properties.Get()), "Initialize PNG frame");
		Check(frame->SetSize(m_width, m_height), "Set PNG dimensions");

		// 画面の並び（RGBA）とPNG側で扱う並び（BGRA）が違うので、変換を挟む。
		// 勝手に別の形式へ落とされたら、色が狂う前に止める。
		WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
		Check(frame->SetPixelFormat(&format), "Set PNG pixel format");
		if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA) || pixels.size() > UINT_MAX)
		{
			throw std::runtime_error("WIC could not represent the captured frame in the expected format.");
		}
		ComPtr<IWICBitmap> bitmap;
		Check(factory->CreateBitmapFromMemory(m_width, m_height, GUID_WICPixelFormat32bppRGBA,
			rowSize, static_cast<UINT>(pixels.size()),
			reinterpret_cast<BYTE*>(pixels.data()), &bitmap), "Create bitmap from captured frame");
		ComPtr<IWICFormatConverter> converter;
		Check(factory->CreateFormatConverter(&converter), "Create PNG format converter");
		Check(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppBGRA,
			WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom), "Convert captured frame to BGRA");
		Check(frame->WriteSource(converter.Get(), nullptr), "Write PNG pixels");
		Check(frame->Commit(), "Commit PNG frame");
		Check(encoder->Commit(), "Commit PNG file");
	}
	catch (...)
	{
		if (uninitializeCom) CoUninitialize();
		throw;
	}
	if (uninitializeCom) CoUninitialize();
}


// GPUのエラーメッセージを拾って例外にする。
// 黙って進むと、絵が壊れた理由が分からないまま先へ行ってしまう。
void Renderer::ValidateGpu()
{
	WaitForGpu();

	ComPtr<ID3D12InfoQueue> info;
	if (FAILED(m_device.As(&info))) return;
	for (UINT64 index = 0; index < info->GetNumStoredMessages(); ++index)
	{
		SIZE_T bytes = 0;
		info->GetMessage(index, nullptr, &bytes);
		std::vector<std::byte> storage(bytes);
		auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
		if (SUCCEEDED(info->GetMessage(index, message, &bytes)) && message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
			throw std::runtime_error(message->pDescription);
	}
	// 読み終えた分は消す。同じエラーを何度も報告しないため。
	info->ClearStoredMessages();
}
