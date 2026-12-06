/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/CompositorClient.h>

#include <LibCore/EventLoop.h>

namespace WebView {

CompositorClient::CompositorClient(NonnullOwnPtr<IPC::Transport> transport)
    : IPC::ConnectionToServer<CompositorControlClientEndpoint, CompositorControlServerEndpoint>(*this, move(transport))
{
}

void CompositorClient::die()
{
    if (auto callback = move(on_death)) {
        Core::deferred_invoke([callback = move(callback)]() mutable {
            callback();
        });
    }
}

void CompositorClient::gpu_device_identity_reported(Optional<Gfx::GpuDeviceIdentity> identity)
{
    if (on_gpu_device_identity_reported)
        on_gpu_device_identity_reported(move(identity));
}

void CompositorClient::gpu_device_was_lost()
{
    if (on_gpu_device_was_lost)
        on_gpu_device_was_lost();
}

void CompositorClient::web_content_was_cut_off(i32 web_content_connection_id, ByteString what_the_process_did)
{
    if (on_web_content_was_cut_off)
        on_web_content_was_cut_off(web_content_connection_id, what_the_process_did);
}

}
