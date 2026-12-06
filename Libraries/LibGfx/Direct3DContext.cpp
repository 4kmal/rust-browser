/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Error.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/kmalloc.h>
#include <LibGfx/Direct3DContext.h>

#ifdef USE_DIRECTX

#    include <AK/Time.h>
#    include <AK/Windows.h>
#    include <LibCore/Environment.h>
#    include <LibGfx/WaitForMark.h>
#    include <d3d12.h>
#    include <dxgi1_4.h>

// NOTE: Not using the newer winrt that supersedes wrl as that uses exceptions for error handling.
#    include <wrl/client.h>

namespace Gfx {

using namespace Microsoft::WRL;

static u64 pack_adapter_luid(LUID luid)
{
    return (static_cast<u64>(static_cast<u32>(luid.HighPart)) << 32) | static_cast<u32>(luid.LowPart);
}

struct Direct3DContext::Impl {
    AK_ALLOC_WITH_KMALLOC;

    Impl(ComPtr<IDXGIAdapter1> adapter, ComPtr<ID3D12Device> device, ComPtr<ID3D12CommandQueue> queue)
        : adapter(move(adapter))
        , device(move(device))
        , queue(move(queue))
    {
    }

    ~Impl()
    {
        if (mark_reached_event)
            CloseHandle(mark_reached_event);
    }

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;

    // A fence that the queue signals at each mark, made when the first mark is.
    ComPtr<ID3D12Fence> mark_fence;
    HANDLE mark_reached_event { nullptr };
    u64 last_mark { 0 };
    bool marks_are_unavailable { false };
    // The mark behind the fence of another device that the queue was told last to wait for.
    Optional<u64> mark_behind_last_fence_of_another_device;
};

Direct3DContext::Direct3DContext(NonnullOwnPtr<Impl> impl)
    : m_impl(move(impl))
{
}

Direct3DContext::~Direct3DContext() = default;

IDXGIAdapter1* Direct3DContext::adapter() const
{
    return m_impl->adapter.Get();
}

ID3D12Device* Direct3DContext::device() const
{
    return m_impl->device.Get();
}

ID3D12CommandQueue* Direct3DContext::queue() const
{
    return m_impl->queue.Get();
}

u64 Direct3DContext::adapter_luid() const
{
    return pack_adapter_luid(m_impl->device->GetAdapterLuid());
}

Optional<u64> Direct3DContext::mark_end_of_queued_work()
{
    if (m_impl->marks_are_unavailable)
        return {};
    if (!m_impl->mark_fence) {
        ComPtr<ID3D12Fence> fence;
        auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event || FAILED(m_impl->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            if (event)
                CloseHandle(event);
            m_impl->marks_are_unavailable = true;
            return {};
        }
        m_impl->mark_fence = move(fence);
        m_impl->mark_reached_event = event;
    }
    auto mark = m_impl->last_mark + 1;
    if (FAILED(m_impl->queue->Signal(m_impl->mark_fence.Get(), mark)))
        return {};
    m_impl->last_mark = mark;
    return mark;
}

// LADYBIRD_GPU_MARK_WAIT=first has the first setting of the event end a wait again, whichever mark it was set for.
static WakeForAnotherMark wake_for_another_mark()
{
    static auto const result = [] {
        auto value = Core::Environment::get("LADYBIRD_GPU_MARK_WAIT"sv);
        return value.has_value() && *value == "first"sv ? WakeForAnotherMark::EndsTheWait : WakeForAnotherMark::IsPassedOver;
    }();
    return result;
}

bool Direct3DContext::wait_for_work_before(u64 mark, u32 timeout_in_milliseconds)
{
    if (!m_impl->mark_fence || mark > m_impl->last_mark)
        return false;
    if (m_impl->mark_fence->GetCompletedValue() >= mark)
        return true;
    if (FAILED(m_impl->mark_fence->SetEventOnCompletion(mark, m_impl->mark_reached_event)))
        return false;
    // NB: The event is set for the mark of a wait that gave up as well, once the queue reaches that mark. That is no
    //     end to this wait. Taken for one, it ended every wait after one that gave up as soon as the wait began, until
    //     the queue happened to reach two marks at once: each such wait left the setting for its own mark to come,
    //     for the next.
    auto began = MonotonicTime::now();
    return wait_for_mark_by_shared_event(
        [&](u32 milliseconds) { return WaitForSingleObject(m_impl->mark_reached_event, milliseconds) == WAIT_OBJECT_0; },
        [&] { return m_impl->mark_fence->GetCompletedValue() >= mark; },
        [&] { return static_cast<u64>((MonotonicTime::now() - began).to_milliseconds()); },
        timeout_in_milliseconds, wake_for_another_mark());
}

bool Direct3DContext::has_done_work_before(u64 mark) const
{
    return m_impl->mark_fence && mark <= m_impl->last_mark && m_impl->mark_fence->GetCompletedValue() >= mark;
}

bool Direct3DContext::start_later_work_after(ID3D12Fence& fence, u64 value)
{
    if (FAILED(m_impl->queue->Wait(&fence, value)))
        return false;
    // NB: Where there are no marks, nothing can tell how long the queue is held back, and it counts as not held back.
    m_impl->mark_behind_last_fence_of_another_device = mark_end_of_queued_work();
    return true;
}

bool Direct3DContext::is_held_back_by_another_device() const
{
    auto const& mark = m_impl->mark_behind_last_fence_of_another_device;
    return mark.has_value() && !has_done_work_before(*mark);
}

Optional<Error> Direct3DContext::reason_device_was_removed() const
{
    auto reason = m_impl->device->GetDeviceRemovedReason();
    if (reason == S_OK)
        return {};
    return Error::from_windows_error(reason);
}

static ErrorOr<ComPtr<IDXGIAdapter1>> get_hardware_adapter(IDXGIFactory4& factory)
{
    for (UINT adapter_index = 0;; ++adapter_index) {
        ComPtr<IDXGIAdapter1> adapter;
        auto hr = factory.EnumAdapters1(adapter_index, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            return Error::from_windows_error(hr);

        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
            return move(adapter);
    }

    return Error::from_string_literal("No Direct3D 12 adapter found");
}

ErrorOr<NonnullRefPtr<Direct3DContext>> create_direct3d_context()
{
    ComPtr<IDXGIFactory4> factory;
    auto hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr))
        return Error::from_windows_error(hr);

    auto adapter = TRY(get_hardware_adapter(*factory.Get()));

    ComPtr<ID3D12Device> device;
    hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
    if (FAILED(hr))
        return Error::from_windows_error(hr);

    D3D12_COMMAND_QUEUE_DESC queue_description {};
    queue_description.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queue_description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

    ComPtr<ID3D12CommandQueue> queue;
    hr = device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue));
    if (FAILED(hr))
        return Error::from_windows_error(hr);

    return adopt_ref(*new Direct3DContext(make<Direct3DContext::Impl>(move(adapter), move(device), move(queue))));
}

Optional<u64> default_dxgi_adapter_luid()
{
    // The result cannot change within a process lifetime, so compute it once.
    static Optional<u64> const cached_adapter_luid = []() -> Optional<u64> {
        ComPtr<IDXGIFactory4> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return {};

        UINT adapter_index = 0;
        if (auto adapter_index_override = Core::Environment::get("QT_D3D_ADAPTER_INDEX"sv); adapter_index_override.has_value()) {
            if (auto value = adapter_index_override->to_number<UINT>(); value.has_value())
                adapter_index = *value;
        }

        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(adapter_index, &adapter)))
            return {};

        DXGI_ADAPTER_DESC1 description {};
        if (FAILED(adapter->GetDesc1(&description)))
            return {};

        return pack_adapter_luid(description.AdapterLuid);
    }();
    return cached_adapter_luid;
}

}

#endif
