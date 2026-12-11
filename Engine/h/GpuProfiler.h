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




class GpuProfiler final
{
  public:
    static constexpr UINT FrameCount = RenderFrameCount;
    static constexpr UINT MaxRangesPerFrame = 32;  

    struct DrawWork
    {
        double visibilityCpuMs = 0.0;
        double recordingCpuMs = 0.0;
        std::uint64_t tested = 0;
        std::uint64_t culled = 0;
        std::uint64_t drawCalls = 0;
        std::uint64_t triangles = 0;
    };


    struct LoopWork
    {
        double deadlineLatenessMs = 0.0;
        double presentQueueWaitMs = 0.0;
        double previousProgressPublishMs = 0.0;
        double previousAfterRenderMs = 0.0;
        double windowMessagesMs = 0.0;
    };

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

    struct PassTiming
    {
        std::string name;
        double gpuMs = 0.0;
    };

    struct Result
    {
        Metadata metadata;
        bool gpuAvailable = false;
        std::string unavailableReason;


        double gpuFrameMs = 0.0;
        std::vector<PassTiming> passes;  
    };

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

    GpuProfiler(ID3D12Device *device, ID3D12CommandQueue *queue);
    GpuProfiler(const GpuProfiler &) = delete;
    GpuProfiler &operator=(const GpuProfiler &) = delete;



    bool Consume(UINT slot, UINT64 completedFence);
    void BeginFrame(ID3D12GraphicsCommandList *commands, UINT slot);
    [[nodiscard]] Scope GetScope(ID3D12GraphicsCommandList *commands, std::string_view name);

    void EndFrame(ID3D12GraphicsCommandList *commands);

    void MarkSubmitted(UINT slot, UINT64 fence, Metadata metadata);

    std::vector<Result> TakeResults();
    const Result *Latest() const;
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
