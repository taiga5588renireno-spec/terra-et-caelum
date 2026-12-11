// ============================================================
// ファイル: GpuProfiler.h
// 描画パスごとのGPU時間を測る担当。重い場所を勘でなく数字で特定したい。
// 計測が描画を壊さないよう、取れない時は理由を残して無効化する。
// ============================================================
#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include "RenderFrameCount.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>




// パスごとのGPU時間を測る。クエリと読み戻しバッファはComPtrで所有する。
// queueは保持する。commandsは記録の間だけ借りる。破棄前にGPU完了を待つこと。
// 計測できない環境ではAvailableがfalseになり、描画自体は止めない。
class GpuProfiler final
{
  public:
    static constexpr UINT FrameCount = RenderFrameCount;
    static constexpr UINT MaxRangesPerFrame = 32;  

    // 描画の仕事量。判定数・落とした数・描画回数・三角形数を分けて残す。
    struct DrawWork
    {
        double visibilityCpuMs = 0.0;
        double recordingCpuMs = 0.0;
        std::uint64_t tested = 0;
        std::uint64_t culled = 0;
        std::uint64_t drawCalls = 0;
        std::uint64_t triangles = 0;
    };


    // フレームループ側の待ち時間。GPUでなくCPU側の詰まりを見つけるため。
    struct LoopWork
    {
        double deadlineLatenessMs = 0.0;
        double presentQueueWaitMs = 0.0;
        double previousProgressPublishMs = 0.0;
        double previousAfterRenderMs = 0.0;
        double windowMessagesMs = 0.0;
    };

    // フレームの素性。時刻・解像度・CPU時間等、数字の前提を一緒に残す。
    struct Metadata
    {
        std::uint64_t frameNumber = 0;
        double sequenceTime = 0.0;
        double titleTime = -1.0;
        std::string stage;
        UINT width = 0;
        UINT height = 0;
        double cpuUpdateMs = 0.0;
        double loopIntervalMs = 0.0;
        double cpuRecordMs = 0.0;
        double fenceWaitMs = 0.0;
        double presentMs = 0.0;
        double cpuSubmitMs = 0.0;
        std::int64_t presentQpc = 0;
        LoopWork loopWork;
        DrawWork mainDraw, reflectionDraw, shadowDraw;
    };

    // パス名とGPU時間（ms）の組。
    struct PassTiming
    {
        std::string name;
        double gpuMs = 0.0;
    };

    // 1フレーム分の計測結果。取れなかった場合はgpuAvailable=falseで理由を持つ。
    struct Result
    {
        Metadata metadata;
        bool gpuAvailable = false;
        std::string unavailableReason;


        double gpuFrameMs = 0.0;
        std::vector<PassTiming> passes;  
    };

    // パスの開始／終了を積むRAII。ownerとcommandsは借り物で所有しない。
    // スコープを抜けると自動で閉じる。プロファイラとコマンド列より長く生かさない。
    // ムーブ可、コピー不可。二重に閉じないため。
    class Scope final
    {
      public:
        Scope() = default;
        ~Scope();
        Scope(Scope &&other) noexcept;
        Scope &operator=(Scope &&other) noexcept;
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

      private:
        friend class GpuProfiler;
        Scope(GpuProfiler *owner, ID3D12GraphicsCommandList *commands, UINT range);
        void Close() noexcept;
        GpuProfiler *m_owner = nullptr;
        ID3D12GraphicsCommandList *m_commands = nullptr;
        UINT m_range = 0;
    };

    // deviceとqueueからクエリを作る。失敗しても描画は続け、理由を保持する。
    GpuProfiler(ID3D12Device *device, ID3D12CommandQueue *queue);
    GpuProfiler(const GpuProfiler &) = delete;
    GpuProfiler &operator=(const GpuProfiler &) = delete;



    // slotの結果が読み戻せるか、完了フェンスで確認して取り込む。取れたらtrue。
    bool Consume(UINT slot, UINT64 completedFence);
    // このフレームの計測開始。slotはフレーム番号に対応する枠。
    // GetScopeより先に、EndFrameと対で呼ぶ。
    void BeginFrame(ID3D12GraphicsCommandList *commands, UINT slot);
    // nameのパスの計測スコープを返す。戻り値を保持している間が計測範囲。
    // [[nodiscard]]なのは、受け取らずに捨てると測れないため。
    [[nodiscard]] Scope GetScope(ID3D12GraphicsCommandList *commands, std::string_view name);

    // フレームの計測を締める。提出前に呼ぶ。
    void EndFrame(ID3D12GraphicsCommandList *commands);

    // 提出済みフェンスと素性を結び付ける。これで後から結果を回収できる。
    void MarkSubmitted(UINT slot, UINT64 fence, Metadata metadata);

    // 回収済み結果を全部渡し、内部は空にする。所有権は呼び出し側へ移る。
    std::vector<Result> TakeResults();
    // 最新の結果へのポインタ。無ければnullptr。次の更新までだけ有効。
    const Result *Latest() const;
    // GPU計測が使えるか。falseならUnavailableReasonに理由がある。
    bool Available() const
    {
        return m_available;
    }
    UINT64 TimestampFrequency() const
    {
        return m_frequency;
    }
    const std::string &UnavailableReason() const
    {
        return m_unavailableReason;
    }

  private:
    static constexpr UINT QueriesPerFrame = MaxRangesPerFrame * 2;
    struct Range
    {
        std::string name;
        bool ended = false;
    };
    struct FrameSlot
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> readback;
        std::vector<Range> ranges;
        Metadata metadata;
        UINT64 fence = 0;
        bool readyForSubmission = false;
        bool pending = false;
        bool hasQueries = false;
    };

    void ValidateSlot(UINT slot) const;
    void ValidateCommands(ID3D12GraphicsCommandList *commands) const;
    void EndPass(ID3D12GraphicsCommandList *commands, UINT range) noexcept;
    void Disable(std::string reason);

    Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_queue;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> m_queries;
    std::array<FrameSlot, FrameCount> m_slots;
    ID3D12GraphicsCommandList *m_commands = nullptr;
    UINT m_activeSlot = 0;
    UINT64 m_frequency = 0;
    bool m_recording = false;
    bool m_available = false;
    std::string m_unavailableReason;
    std::vector<Result> m_results;
    std::optional<Result> m_latest;
};
