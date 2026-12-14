// ============================================================
// ファイル: GpuProfiler.cpp
// 担当範囲: 描画パスごとのGPU時間を測って、結果をフレーム単位で渡すところまで。
// 重い所を感覚で決めると外すので、どのパスが何msかを見て最適化を判断できるようにする。
// 測れない環境でも描画は止めず、理由だけ残して無効化する方針。
// ============================================================
#include "GpuProfiler.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace
{
std::string Failure(const char *operation, HRESULT status)
{

    return std::string(operation) + " failed (HRESULT " + std::to_string(static_cast<std::uint32_t>(status)) + ").";
}
}  

// Scopeの寿命＝パスの区間。閉じ忘れで計測が壊れるのを防ぐため、
// 終了はデストラクタ側に寄せて、呼び出し側は囲むだけで済むようにした。
GpuProfiler::Scope::Scope(GpuProfiler *owner, ID3D12GraphicsCommandList *commands, UINT range)
    : m_owner(owner), m_commands(commands), m_range(range)
{
}

GpuProfiler::Scope::~Scope()
{

    Close();
}

// ムーブしたら元のScopeは無効にする。二重に終了クエリを打たないため。
GpuProfiler::Scope::Scope(Scope &&other) noexcept
    : m_owner(std::exchange(other.m_owner, nullptr)), m_commands(other.m_commands), m_range(other.m_range)
{
}

GpuProfiler::Scope &GpuProfiler::Scope::operator=(Scope &&other) noexcept
{

    if (this != &other)
    {
        Close();
        m_owner = std::exchange(other.m_owner, nullptr);
        m_commands = other.m_commands;
        m_range = other.m_range;
    }
    return *this;
}

// Closeを何度呼んでも安全にしておく。ムーブ代入とデストラクタの両方から来るため。
void GpuProfiler::Scope::Close() noexcept
{

    if (m_owner)
    {
        m_owner->EndPass(m_commands, m_range);
        m_owner = nullptr;
    }
}


// ここで計測に必要なものを先に全部用意する。
// 描画の途中で確保に失敗して止まるより、最初に諦めて理由を残す方が扱いやすい。
// 所有権: queueはComPtrで保持する。deviceは生成時だけ使う借り物。
// 読み戻しバッファとクエリヒープはこのクラス所有。作れなければ無効化して描画は続ける。
GpuProfiler::GpuProfiler(ID3D12Device *device, ID3D12CommandQueue *queue) : m_queue(queue)
{
    if (!device || !queue)
        throw std::invalid_argument("GPU profiler requires a device and its rendering queue.");
    for (auto &slot : m_slots)
        slot.ranges.reserve(MaxRangesPerFrame);


// タイムスタンプが意味を持つのは描画・計算のキューだけ。
// 違うキューで測った数字を信じるくらいなら、最初から無効にする。
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT &&
        queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_COMPUTE)
    {
        Disable("GPU profiler supports the direct or compute rendering queue only.");
        return;
    }
    HRESULT status = queue->GetTimestampFrequency(&m_frequency);
    if (FAILED(status) || !m_frequency)
    {
        Disable(FAILED(status) ? Failure("Timestamp frequency query", status) : "GPU timestamp frequency was zero.");
        return;
    }

// クエリはフレームのスロット分まとめて確保する。
// 前フレームの結果を読み終わる前に上書きしないための分け方。
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = FrameCount * QueriesPerFrame;
    status = device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_queries));
    if (FAILED(status))
    {
        Disable(Failure("Timestamp heap creation", status));
        return;
    }
    m_queries->SetName(L"FRAGMENTS GPU timestamp slots");

// 結果はREADBACKに置く。GPUが書いた時刻をCPUで読むための受け皿。
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = QueriesPerFrame * sizeof(UINT64);
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    for (UINT index = 0; index < FrameCount; ++index)
    {
        status = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&m_slots[index].readback));
        if (FAILED(status))
        {
            Disable(Failure("Timestamp readback creation", status));

            m_queries.Reset();
            for (auto &slot : m_slots)
                slot.readback.Reset();
            return;
        }
        m_slots[index].readback->SetName(index == 0 ? L"FRAGMENTS GPU timing readback 0"
                                                    : L"FRAGMENTS GPU timing readback 1");
    }
    m_available = true;
}


// 無効化しても理由は捨てない。測れていないのに数字が出ない、で終わらせないため。
void GpuProfiler::Disable(std::string reason)
{
    m_available = false;
    m_unavailableReason = std::move(reason);

}


void GpuProfiler::ValidateSlot(UINT slot) const
{
    if (slot >= FrameCount)
        throw std::out_of_range("GPU profiler frame slot is outside the renderer's two slots.");
}


// 別フレームのコマンドリストにクエリを混ぜると、数字の対応が全部ずれる。
// 気づかず壊れるより、ここで止めて呼び出し側のミスだと分かるようにする。
void GpuProfiler::ValidateCommands(ID3D12GraphicsCommandList *commands) const
{
    if (!m_recording || !commands || commands != m_commands)
        throw std::logic_error("GPU profiler command list does not match its active frame.");
}


// フレーム全体も1つの区間として測る。パス合計と全体の差が見えると、
// 測っていない所が重いのかどうかを切り分けられる。
void GpuProfiler::BeginFrame(ID3D12GraphicsCommandList *commands, UINT slot)
{
    ValidateSlot(slot);
    if (!commands)
        throw std::invalid_argument("GPU profiler cannot record a null command list.");
    if (commands->GetType() != m_queue->GetDesc().Type)
        throw std::invalid_argument("GPU profiler command list must execute on its timestamp queue.");
    if (m_recording)
        throw std::logic_error("GPU profiler frame is already recording.");
    auto &frame = m_slots[slot];
    if (frame.pending || frame.readyForSubmission)
        throw std::logic_error("GPU profiler slot must be consumed before it is reused.");


// 前の結果を消費する前のスロット再利用は禁止。読み終わる前に潰さないため。
    frame.ranges.clear();
    frame.ranges.push_back({"Frame", false});
    frame.hasQueries = m_available;
    m_activeSlot = slot;
    m_commands = commands;
    m_recording = true;
    if (frame.hasQueries)
        commands->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * QueriesPerFrame);
}


// パス名を付けて区間を開く。名前がない数字は後で見ても判断に使えない。
GpuProfiler::Scope GpuProfiler::GetScope(ID3D12GraphicsCommandList *commands, std::string_view name)
{
    ValidateCommands(commands);
    if (name.empty())
        throw std::invalid_argument("GPU profiler pass name cannot be empty.");
    auto &frame = m_slots[m_activeSlot];
    if (frame.ranges.size() >= MaxRangesPerFrame)
        throw std::length_error("GPU profiler exceeded 32 ranges including Frame.");
    const UINT range = static_cast<UINT>(frame.ranges.size());
    frame.ranges.push_back({std::string(name), false});

// クエリ番号はスロットで分ける。フレーム同士が同じ場所を取り合わないように。
    const UINT firstFrameQuery = m_activeSlot * QueriesPerFrame;
    const UINT beginQuery = firstFrameQuery + range * 2;
    if (frame.hasQueries)
        commands->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, beginQuery);
    return Scope(this, commands, range);
}


// 終了側は例外を投げない。デストラクタから呼ばれるので、ここで落ちると後始末ができない。
// 壊れた呼び出しは無視して、計測より描画を優先する。
void GpuProfiler::EndPass(ID3D12GraphicsCommandList *commands, UINT range) noexcept
{
    auto &frame = m_slots[m_activeSlot];

    assert(m_recording && commands == m_commands && range > 0 && range < frame.ranges.size());
    if (!m_recording || commands != m_commands || range == 0 || range >= frame.ranges.size())
        return;
    assert(!frame.ranges[range].ended);
    if (frame.ranges[range].ended)
        return;
    if (frame.hasQueries)
        commands->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_activeSlot * QueriesPerFrame + range * 2 + 1);
    frame.ranges[range].ended = true;
}


// 閉じていないScopeが残っていたらエラーにする。
// 区間が開いたままの数字を、それっぽく出してしまうのが一番まずい。
void GpuProfiler::EndFrame(ID3D12GraphicsCommandList *commands)
{
    ValidateCommands(commands);
    auto &frame = m_slots[m_activeSlot];
    for (std::size_t index = 1; index < frame.ranges.size(); ++index)
        if (!frame.ranges[index].ended)
            throw std::logic_error("GPU profiler pass Scope is still alive at EndFrame.");
    if (frame.hasQueries)
    {
        const UINT queryStart = m_activeSlot * QueriesPerFrame;
        commands->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryStart + 1);

// ここで初めて結果をREADBACKへ移す。クエリを打つだけではCPUからは読めない。
        commands->ResolveQueryData(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, queryStart,
                                   static_cast<UINT>(frame.ranges.size()) * 2, frame.readback.Get(), 0);
    }
    frame.ranges[0].ended = true;
    frame.readyForSubmission = true;
    m_recording = false;
    m_commands = nullptr;
}


// 提出した時点のフェンスを覚えておく。
// GPUが終わる前に読みに行くと、古い値や途中の値を掴むため。
// 前提: fenceは実際にSignalした値。完了判定はこの値と比べるので、嘘の値を渡すと
// 読み戻しが早過ぎて壊れた数字になる。metadataの所有はここへ移る。
void GpuProfiler::MarkSubmitted(UINT slot, UINT64 fence, Metadata metadata)
{
    ValidateSlot(slot);
    auto &frame = m_slots[slot];
    if (!frame.readyForSubmission || frame.pending || (m_recording && m_activeSlot == slot))
        throw std::logic_error("GPU profiler slot has no ended frame ready for submission.");
    if (!fence || fence == std::numeric_limits<UINT64>::max())
        throw std::invalid_argument("GPU profiler requires a valid signaled frame fence.");

    frame.metadata = std::move(metadata);
    frame.fence = fence;
    frame.pending = true;
    frame.readyForSubmission = false;
}


// フェンスが届いたフレームだけ結果にする。待たずに読める分だけ返すのがこの関数の役目。
// フェンスが届いていないフレームは読まずにfalseを返す。読み戻しはMapして写してUnmapする。
// Mapに失敗したら計測を無効化する。描画は止めない。
bool GpuProfiler::Consume(UINT slot, UINT64 completedFence)
{
    ValidateSlot(slot);
    auto &frame = m_slots[slot];

    if (!frame.pending || completedFence < frame.fence || completedFence == std::numeric_limits<UINT64>::max())
        return false;

    Result result;
    result.metadata = frame.metadata;
    if (frame.hasQueries)
    {
// 周波数は読むたびに取り直す。古い換算でmsにすると、数字の意味がずれるため。
        UINT64 frequency = 0;
        const HRESULT frequencyStatus = m_queue->GetTimestampFrequency(&frequency);
        if (FAILED(frequencyStatus) || !frequency)
            Disable(FAILED(frequencyStatus) ? Failure("Timestamp frequency query", frequencyStatus)
                                            : "GPU timestamp frequency was zero.");
        else
        {
            m_frequency = frequency;
            const D3D12_RANGE readRange{0, frame.ranges.size() * 2 * sizeof(UINT64)};
            void *mapped = nullptr;
            const HRESULT mapStatus = frame.readback->Map(0, &readRange, &mapped);
            if (FAILED(mapStatus))
                Disable(Failure("Timestamp readback map", mapStatus));
            else
            {

                std::array<UINT64, QueriesPerFrame> ticks{};
                std::memcpy(ticks.data(), mapped, readRange.End);
                const D3D12_RANGE writtenRange{0, 0};
                frame.readback->Unmap(0, &writtenRange);
// 終了が開始より前の区間があれば、そのフレームの数字は全部捨てる。
// 一部だけ信じるより、測れなかったと分かる方が判断を誤らない。
                bool valid = true;
                for (std::size_t index = 0; index < frame.ranges.size(); ++index)
                    if (ticks[index * 2 + 1] < ticks[index * 2])
                        valid = false;
                if (valid)
                {
                    result.gpuAvailable = true;

                    // GPUの時計が1秒に何回進むかがfrequency。1000ミリ秒をその回数で割る。
                    const double millisecondsPerTick = 1000.0 / static_cast<double>(frequency);
                    // 最初の二つは画面全体の開始と終了。差を取ってから単位を変える。
                    const UINT64 frameTicks = ticks[1] - ticks[0];
                    result.gpuFrameMs = static_cast<double>(frameTicks) * millisecondsPerTick;
                    result.passes.reserve(frame.ranges.size() - 1);
                    for (std::size_t index = 1; index < frame.ranges.size(); ++index)
                    {
                        // 一つの処理に開始と終了の二枠を使う。最初の処理は2番と3番を読む。
                        const std::size_t startQuery = index * 2;
                        const std::size_t endQuery = startQuery + 1;
                        const UINT64 elapsedTicks = ticks[endQuery] - ticks[startQuery];
                        const double elapsedMilliseconds = static_cast<double>(elapsedTicks) * millisecondsPerTick;
                        result.passes.push_back({frame.ranges[index].name, elapsedMilliseconds});
                    }
                }
                else
                    result.unavailableReason = "GPU timestamp range ended before it started.";
            }
        }
    }
    if (!result.gpuAvailable && result.unavailableReason.empty())
        result.unavailableReason = m_unavailableReason;
    m_results.push_back(result);
    if (!m_latest || result.metadata.frameNumber >= m_latest->metadata.frameNumber)
        m_latest = std::move(result);
    frame.pending = false;
    frame.fence = 0;
    frame.ranges.clear();
    return true;
}


// 結果はフレーム番号順に並べて渡す。消費した順と描画した順がずれても、
// 時系列として追えるようにするため。
// 溜まった結果の所有を呼び出し側へ移す。取った分は内部から消える。
std::vector<GpuProfiler::Result> GpuProfiler::TakeResults()
{
    std::vector<Result> results;
    results.swap(m_results);

    std::sort(results.begin(), results.end(), [](const Result &left, const Result &right) {
        return left.metadata.frameNumber < right.metadata.frameNumber;
    });
    return results;
}


const GpuProfiler::Result *GpuProfiler::Latest() const
{
    return m_latest ? &*m_latest : nullptr;
}
