/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#ifdef USE_DIRECTX

#    include <AK/Error.h>
#    include <AK/NonnullOwnPtr.h>
#    include <AK/NonnullRefPtr.h>
#    include <AK/Optional.h>
#    include <AK/RefCounted.h>

struct ID3D12CommandQueue;
struct ID3D12Device;
struct ID3D12Fence;
struct IDXGIAdapter1;

namespace Gfx {

class Direct3DContext final : public RefCounted<Direct3DContext> {
public:
    ~Direct3DContext();

    IDXGIAdapter1* adapter() const;
    ID3D12Device* device() const;
    ID3D12CommandQueue* queue() const;
    u64 adapter_luid() const;

    // Marks the end of the work that the queue has been given so far. Answers nothing where that cannot be done.
    Optional<u64> mark_end_of_queued_work();
    // Waits until the GPU has done the work that the queue was given before the mark, for the time given at most.
    // Answers whether it has.
    bool wait_for_work_before(u64 mark, u32 timeout_in_milliseconds);
    // Whether the GPU has done the work that the queue was given before the mark.
    bool has_done_work_before(u64 mark) const;

    // Has the queue start nothing that it is given from now on before the fence, which another device signals, has
    // reached the value. Answers whether the queue took that.
    bool start_later_work_after(ID3D12Fence&, u64 value);
    // Whether the queue is still held back by a fence of another device.
    bool is_held_back_by_another_device() const;

    // Why the driver removed the device, if it has: nothing drawn with a removed device shows any more.
    Optional<Error> reason_device_was_removed() const;

private:
    struct Impl;

    explicit Direct3DContext(NonnullOwnPtr<Impl>);

    NonnullOwnPtr<Impl> m_impl;

    friend ErrorOr<NonnullRefPtr<Direct3DContext>> create_direct3d_context();
};

ErrorOr<NonnullRefPtr<Direct3DContext>> create_direct3d_context();

// LUID of the adapter that Qt's D3D11 backend will pick in the UI process (the first enumerated
// adapter unless overridden by QT_D3D_ADAPTER_INDEX). Used to check that a texture shared by the
// Compositor process can be opened by the UI process.
Optional<u64> default_dxgi_adapter_luid();

}

#endif
