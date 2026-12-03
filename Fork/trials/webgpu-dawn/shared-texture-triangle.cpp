// A trial of WebGPU for this fork, outside the browser.
//
// The browser's GPU process hands every WebGL canvas to its compositor as a Direct3D 12 texture with a handle that
// other devices can open (Libraries/LibGfx/D3DSharedTexture.cpp), and orders the devices that draw into it and read
// it with a fence. This program checks that Dawn, Chrome's implementation of WebGPU, can be the device that draws:
//
//   1. It makes a texture exactly as the browser makes one, and a handle for it.
//   2. Dawn, on Direct3D 12, opens the handle, draws a triangle into the texture, and hands back a fence.
//   3. A command queue that is not Dawn's waits for the fence, as the browser's compositor would, and copies the
//      texture out.
//   4. The pixels are checked, and written to a picture.
//
// It ends with 0 if the pixels are the triangle, the right way up.

#include <dawn/webgpu_cpp.h>

#if __has_include(<dawn/native/D3D12Backend.h>) && defined(TRIAL_USES_DAWN_NATIVE)
#    include <dawn/native/D3D12Backend.h>
#    define TRIAL_HAS_DAWN_NATIVE 1
#endif

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t texture_width = 640;
constexpr uint32_t texture_height = 480;

// The triangle's corners are at the top middle, the bottom left and the bottom right, half way out from the centre.
constexpr char shader_source[] = R"(
@vertex
fn vertex_main(@builtin(vertex_index) index : u32) -> @builtin(position) vec4f {
    var corners = array<vec2f, 3>(vec2f(0.0, 0.5), vec2f(-0.5, -0.5), vec2f(0.5, -0.5));
    return vec4f(corners[index], 0.0, 1.0);
}

@group(0) @binding(0) var<uniform> shade : vec4f;

@fragment
fn fragment_main() -> @location(0) vec4f {
    return shade;
}
)";

struct Pixel {
    uint8_t red, green, blue, alpha;
    bool is_near(Pixel other) const
    {
        // NB: Not "near", which the headers of Windows define as nothing.
        auto close = [](uint8_t a, uint8_t b) { return (a > b ? a - b : b - a) <= 2; };
        return close(red, other.red) && close(green, other.green) && close(blue, other.blue) && close(alpha, other.alpha);
    }
};

constexpr Pixel background { 0, 0, 64, 255 };
constexpr Pixel triangle { 255, 128, 0, 255 };

[[noreturn]] void fail(char const* what, HRESULT result = S_OK)
{
    if (FAILED(result))
        std::fprintf(stderr, "FAILED: %s (0x%08lx)\n", what, static_cast<unsigned long>(result));
    else
        std::fprintf(stderr, "FAILED: %s\n", what);
    std::exit(1);
}

void check(HRESULT result, char const* what)
{
    if (FAILED(result))
        fail(what, result);
}

double milliseconds_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string to_string(wgpu::StringView view)
{
    return std::string(std::string_view(view));
}

// What stands for the browser's own side: a device, a queue that is not Dawn's, and the shared texture.
struct BrowserSide {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Resource> texture;
    HANDLE texture_handle { nullptr };

    static BrowserSide create()
    {
        BrowserSide side;

        ComPtr<IDXGIFactory6> factory;
        check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "creating the DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;
        check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)),
            "finding the GPU");
        DXGI_ADAPTER_DESC1 description {};
        adapter->GetDesc1(&description);
        std::printf("Browser side: Direct3D 12 on \"%ls\"\n", description.Description);

        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&side.device)),
            "creating the Direct3D 12 device");

        D3D12_COMMAND_QUEUE_DESC queue_description {};
        queue_description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(side.device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&side.queue)),
            "creating the command queue");

        // NB: The same description as in Gfx::D3DSharedTexture::create().
        D3D12_HEAP_PROPERTIES heap_properties {};
        heap_properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC resource_description {};
        resource_description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        resource_description.Width = texture_width;
        resource_description.Height = texture_height;
        resource_description.DepthOrArraySize = 1;
        resource_description.MipLevels = 1;
        resource_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        resource_description.SampleDesc.Count = 1;
        resource_description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        resource_description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        check(side.device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_SHARED, &resource_description,
                  D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&side.texture)),
            "creating the shared texture");
        check(side.device->CreateSharedHandle(side.texture.Get(), nullptr, GENERIC_ALL, nullptr, &side.texture_handle),
            "creating the handle of the shared texture");
        return side;
    }

    // Copies the texture out once the fence has reached the value, without this thread waiting for the fence
    // itself: the queue does, as the queue of the browser's compositor does for a WebGL canvas.
    std::vector<Pixel> read_texture_after(HANDLE fence_handle, uint64_t fence_value) const
    {
        ComPtr<ID3D12Fence> drawn;
        if (fence_handle)
            check(device->OpenSharedHandle(fence_handle, IID_PPV_ARGS(&drawn)), "opening the fence that Dawn handed back");

        auto texture_description = texture->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
        UINT64 size_in_bytes = 0;
        device->GetCopyableFootprints(&texture_description, 0, 1, 0, &footprint, nullptr, nullptr, &size_in_bytes);

        D3D12_HEAP_PROPERTIES heap_properties {};
        heap_properties.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer_description {};
        buffer_description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer_description.Width = size_in_bytes;
        buffer_description.Height = 1;
        buffer_description.DepthOrArraySize = 1;
        buffer_description.MipLevels = 1;
        buffer_description.SampleDesc.Count = 1;
        buffer_description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> buffer;
        check(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &buffer_description,
                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer)),
            "creating the buffer to read into");

        ComPtr<ID3D12CommandAllocator> allocator;
        check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)),
            "creating the command allocator");
        ComPtr<ID3D12GraphicsCommandList> list;
        check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
            "creating the command list");

        // NB: A texture that allows simultaneous access is taken from the common state to the state a command needs
        //     without a barrier, and falls back to the common state when the commands have run.
        D3D12_TEXTURE_COPY_LOCATION from {};
        from.pResource = texture.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION to {};
        to.pResource = buffer.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        check(list->Close(), "closing the command list");

        if (drawn)
            check(queue->Wait(drawn.Get(), fence_value), "having the queue wait for Dawn's fence");
        ID3D12CommandList* lists[] = { list.Get() };
        queue->ExecuteCommandLists(1, lists);

        ComPtr<ID3D12Fence> copied;
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copied)), "creating a fence");
        check(queue->Signal(copied.Get(), 1), "signalling the fence");
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        check(copied->SetEventOnCompletion(1, event), "waiting for the copy");
        if (WaitForSingleObject(event, 10'000) != WAIT_OBJECT_0)
            fail("the copy of the texture did not finish in ten seconds");
        CloseHandle(event);

        std::vector<Pixel> pixels(static_cast<size_t>(texture_width) * texture_height);
        void* mapped = nullptr;
        D3D12_RANGE whole { 0, static_cast<SIZE_T>(size_in_bytes) };
        check(buffer->Map(0, &whole, &mapped), "mapping the buffer");
        for (uint32_t y = 0; y < texture_height; ++y) {
            std::memcpy(&pixels[static_cast<size_t>(y) * texture_width],
                static_cast<uint8_t const*>(mapped) + footprint.Offset + static_cast<size_t>(y) * footprint.Footprint.RowPitch,
                static_cast<size_t>(texture_width) * sizeof(Pixel));
        }
        D3D12_RANGE nothing_written { 0, 0 };
        buffer->Unmap(0, &nothing_written);
        return pixels;
    }
};

void write_picture(char const* path, std::vector<Pixel> const& pixels)
{
    BITMAPFILEHEADER file_header {};
    BITMAPINFOHEADER info_header {};
    auto size_of_pixels = static_cast<DWORD>(pixels.size() * 4);
    file_header.bfType = 0x4d42;
    file_header.bfOffBits = sizeof(file_header) + sizeof(info_header);
    file_header.bfSize = file_header.bfOffBits + size_of_pixels;
    info_header.biSize = sizeof(info_header);
    info_header.biWidth = static_cast<LONG>(texture_width);
    // NB: A negative height is a picture whose first row is its top one.
    info_header.biHeight = -static_cast<LONG>(texture_height);
    info_header.biPlanes = 1;
    info_header.biBitCount = 32;
    info_header.biCompression = BI_RGB;

    std::vector<uint8_t> blue_green_red;
    blue_green_red.reserve(size_of_pixels);
    for (auto pixel : pixels) {
        blue_green_red.push_back(pixel.blue);
        blue_green_red.push_back(pixel.green);
        blue_green_red.push_back(pixel.red);
        blue_green_red.push_back(pixel.alpha);
    }

    FILE* file = nullptr;
    if (fopen_s(&file, path, "wb") != 0 || !file)
        fail("opening the picture file");
    std::fwrite(&file_header, sizeof(file_header), 1, file);
    std::fwrite(&info_header, sizeof(info_header), 1, file);
    std::fwrite(blue_green_red.data(), 1, blue_green_red.size(), file);
    std::fclose(file);
}

struct DrawnFrame {
    HANDLE fence_handle { nullptr };
    uint64_t fence_value { 0 };
};

}

int main(int argument_count, char** arguments)
{
    char const* picture_path = argument_count > 1 ? arguments[1] : "shared-texture-triangle.bmp";
    int frames_to_time = argument_count > 2 ? std::atoi(arguments[2]) : 300;

    auto browser_side = BrowserSide::create();

    // Dawn: an instance, the GPU, and a device that can open shared textures and hand back fences.
    auto started = std::chrono::steady_clock::now();
    static constexpr auto timed_wait_any = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor instance_descriptor;
    instance_descriptor.requiredFeatureCount = 1;
    instance_descriptor.requiredFeatures = &timed_wait_any;
    wgpu::Instance instance = wgpu::CreateInstance(&instance_descriptor);
    if (!instance)
        fail("creating Dawn's instance");

    wgpu::RequestAdapterOptions adapter_options;
    adapter_options.backendType = wgpu::BackendType::D3D12;
    adapter_options.powerPreference = wgpu::PowerPreference::HighPerformance;
    wgpu::Adapter adapter;
    auto adapter_requested = instance.RequestAdapter(&adapter_options, wgpu::CallbackMode::WaitAnyOnly,
        [&adapter](wgpu::RequestAdapterStatus status, wgpu::Adapter found, wgpu::StringView message) {
            if (status == wgpu::RequestAdapterStatus::Success)
                adapter = std::move(found);
            else
                std::fprintf(stderr, "Dawn: %s\n", to_string(message).c_str());
        });
    instance.WaitAny(adapter_requested, UINT64_MAX);
    if (!adapter)
        fail("finding the GPU with Dawn");

    wgpu::AdapterInfo adapter_info;
    adapter.GetInfo(&adapter_info);
    std::printf("Dawn side:    %s on \"%s\" (%s)\n",
        adapter_info.backendType == wgpu::BackendType::D3D12 ? "Direct3D 12" : "another backend",
        to_string(adapter_info.device).c_str(), to_string(adapter_info.description).c_str());

    std::array wanted_features {
        wgpu::FeatureName::SharedTextureMemoryDXGISharedHandle,
        wgpu::FeatureName::SharedFenceDXGISharedHandle,
    };
    for (auto feature : wanted_features) {
        if (!adapter.HasFeature(feature))
            fail("Dawn's adapter does not offer shared textures or shared fences");
    }

    wgpu::DeviceDescriptor device_descriptor;
    device_descriptor.requiredFeatureCount = wanted_features.size();
    device_descriptor.requiredFeatures = wanted_features.data();
    device_descriptor.SetUncapturedErrorCallback(
        [](wgpu::Device const&, wgpu::ErrorType, wgpu::StringView message) {
            std::fprintf(stderr, "Dawn error: %s\n", to_string(message).c_str());
            std::exit(1);
        });
    device_descriptor.SetDeviceLostCallback(wgpu::CallbackMode::AllowSpontaneous,
        [](wgpu::Device const&, wgpu::DeviceLostReason reason, wgpu::StringView message) {
            if (reason != wgpu::DeviceLostReason::Destroyed)
                std::fprintf(stderr, "Dawn lost its device: %s\n", to_string(message).c_str());
        });
    wgpu::Device device = adapter.CreateDevice(&device_descriptor);
    if (!device)
        fail("creating Dawn's device");
    std::printf("Dawn's instance, adapter and device: %.1f ms\n", milliseconds_since(started));

#ifdef TRIAL_HAS_DAWN_NATIVE
    {
        auto dawns_device = dawn::native::d3d12::GetD3D12Device(device.Get());
        std::printf("Dawn's Direct3D 12 device is %s the browser side's.\n",
            dawns_device.Get() == browser_side.device.Get() ? "the same object as" : "another object than");
    }
#endif

    // Dawn opens the browser's texture.
    started = std::chrono::steady_clock::now();
    wgpu::SharedTextureMemoryDXGISharedHandleDescriptor handle_descriptor;
    handle_descriptor.handle = browser_side.texture_handle;
    handle_descriptor.useKeyedMutex = false;
    wgpu::SharedTextureMemoryDescriptor memory_descriptor;
    memory_descriptor.nextInChain = &handle_descriptor;
    wgpu::SharedTextureMemory memory = device.ImportSharedTextureMemory(&memory_descriptor);
    if (!memory)
        fail("opening the shared texture with Dawn");
    wgpu::SharedTextureMemoryProperties properties;
    memory.GetProperties(&properties);
    std::printf("Dawn sees the texture as %ux%u, format %u, usages 0x%llx (opened in %.1f ms)\n",
        properties.size.width, properties.size.height, static_cast<unsigned>(properties.format),
        static_cast<unsigned long long>(properties.usage), milliseconds_since(started));
    if (properties.format != wgpu::TextureFormat::RGBA8Unorm)
        fail("Dawn does not see the texture as RGBA8Unorm");
    if (!(properties.usage & wgpu::TextureUsage::RenderAttachment))
        fail("Dawn cannot draw into the texture");
    wgpu::Texture texture = memory.CreateTexture();
    if (!texture)
        fail("making a WebGPU texture of the shared texture");

    // The triangle.
    started = std::chrono::steady_clock::now();
    wgpu::ShaderSourceWGSL shader_code;
    shader_code.code = shader_source;
    wgpu::ShaderModuleDescriptor shader_descriptor;
    shader_descriptor.nextInChain = &shader_code;
    wgpu::ShaderModule shader = device.CreateShaderModule(&shader_descriptor);

    wgpu::ColorTargetState color_target;
    color_target.format = wgpu::TextureFormat::RGBA8Unorm;
    wgpu::FragmentState fragment_state;
    fragment_state.module = shader;
    fragment_state.entryPoint = "fragment_main";
    fragment_state.targetCount = 1;
    fragment_state.targets = &color_target;
    wgpu::RenderPipelineDescriptor pipeline_descriptor;
    pipeline_descriptor.vertex.module = shader;
    pipeline_descriptor.vertex.entryPoint = "vertex_main";
    pipeline_descriptor.fragment = &fragment_state;
    wgpu::RenderPipeline pipeline = device.CreateRenderPipeline(&pipeline_descriptor);
    if (!pipeline)
        fail("creating the render pipeline");
    std::printf("Shader and pipeline, first time: %.1f ms\n", milliseconds_since(started));

    wgpu::BufferDescriptor shade_descriptor;
    shade_descriptor.size = 4 * sizeof(float);
    shade_descriptor.usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst;
    wgpu::Buffer shade = device.CreateBuffer(&shade_descriptor);
    wgpu::BindGroupEntry shade_entry;
    shade_entry.binding = 0;
    shade_entry.buffer = shade;
    shade_entry.size = shade_descriptor.size;
    wgpu::BindGroupDescriptor bind_group_descriptor;
    bind_group_descriptor.layout = pipeline.GetBindGroupLayout(0);
    bind_group_descriptor.entryCount = 1;
    bind_group_descriptor.entries = &shade_entry;
    wgpu::BindGroup bind_group = device.CreateBindGroup(&bind_group_descriptor);

    bool texture_has_content = false;
    auto draw_frame = [&](std::array<float, 4> const& shade_of_triangle) -> DrawnFrame {
        wgpu::SharedTextureMemoryBeginAccessDescriptor begin;
        begin.concurrentRead = false;
        begin.initialized = texture_has_content;
        begin.fenceCount = 0;
        if (memory.BeginAccess(texture, &begin) != wgpu::Status::Success)
            fail("beginning Dawn's access to the texture");

        device.GetQueue().WriteBuffer(shade, 0, shade_of_triangle.data(), sizeof(shade_of_triangle));

        wgpu::RenderPassColorAttachment attachment;
        attachment.view = texture.CreateView();
        attachment.loadOp = wgpu::LoadOp::Clear;
        attachment.storeOp = wgpu::StoreOp::Store;
        attachment.clearValue = { 0.0, 0.0, 64.0 / 255.0, 1.0 };
        wgpu::RenderPassDescriptor pass_descriptor;
        pass_descriptor.colorAttachmentCount = 1;
        pass_descriptor.colorAttachments = &attachment;

        wgpu::CommandEncoder encoder = device.CreateCommandEncoder();
        wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&pass_descriptor);
        pass.SetPipeline(pipeline);
        pass.SetBindGroup(0, bind_group);
        pass.Draw(3);
        pass.End();
        wgpu::CommandBuffer commands = encoder.Finish();
        device.GetQueue().Submit(1, &commands);

        wgpu::SharedTextureMemoryEndAccessState end;
        if (memory.EndAccess(texture, &end) != wgpu::Status::Success)
            fail("ending Dawn's access to the texture");
        texture_has_content = end.initialized;

        DrawnFrame frame;
        if (end.fenceCount > 1)
            fail("Dawn handed back more than one fence");
        if (end.fenceCount == 1) {
            wgpu::SharedFenceDXGISharedHandleExportInfo handle_info;
            wgpu::SharedFenceExportInfo export_info;
            export_info.nextInChain = &handle_info;
            end.fences[0].ExportInfo(&export_info);
            if (export_info.type != wgpu::SharedFenceType::DXGISharedHandle)
                fail("Dawn's fence is not one that Direct3D can open");
            // NB: The handle is Dawn's, which keeps it open for as long as it keeps the fence.
            if (!DuplicateHandle(GetCurrentProcess(), handle_info.handle, GetCurrentProcess(), &frame.fence_handle, 0,
                    FALSE, DUPLICATE_SAME_ACCESS))
                fail("duplicating the handle of Dawn's fence");
            frame.fence_value = end.signaledValues[0];
        }
        return frame;
    };

    // One frame, read back by the other queue and checked.
    started = std::chrono::steady_clock::now();
    auto frame = draw_frame({ 1.0f, 128.0f / 255.0f, 0.0f, 1.0f });
    std::printf("Dawn handed back %s (value %llu) for the frame.\n", frame.fence_handle ? "a fence" : "no fence",
        static_cast<unsigned long long>(frame.fence_value));
    auto pixels = browser_side.read_texture_after(frame.fence_handle, frame.fence_value);
    std::printf("First frame, drawn and read back: %.1f ms\n", milliseconds_since(started));
    if (frame.fence_handle)
        CloseHandle(frame.fence_handle);
    write_picture(picture_path, pixels);
    std::printf("Picture written to %s\n", picture_path);

    auto pixel_at = [&](double x, double y) {
        auto column = static_cast<uint32_t>(x * texture_width);
        auto row = static_cast<uint32_t>(y * texture_height);
        return pixels[static_cast<size_t>(row) * texture_width + column];
    };
    struct Expectation {
        char const* where;
        double x, y;
        Pixel pixel;
    };
    // NB: Positions are fractions of the width and of the height, from the top left corner. The triangle is narrow
    //     at its top and wide at its bottom, which is what the last two tell apart from a picture upside down.
    Expectation expectations[] = {
        { "the top left corner", 0.01, 0.01, background },
        { "the centre", 0.5, 0.5, triangle },
        { "low and to the right, inside the triangle", 0.68, 0.70, triangle },
        { "high and to the right, outside the triangle", 0.68, 0.30, background },
    };
    bool all_as_expected = true;
    for (auto const& expectation : expectations) {
        auto pixel = pixel_at(expectation.x, expectation.y);
        bool as_expected = pixel.is_near(expectation.pixel);
        all_as_expected &= as_expected;
        std::printf("  %-45s %3u %3u %3u %3u  %s\n", expectation.where, pixel.red, pixel.green, pixel.blue, pixel.alpha,
            as_expected ? "as expected" : "WRONG");
    }

    // The cost of a frame once everything is set up: Dawn draws, the other queue waits for the fence.
    if (frames_to_time > 0) {
        ComPtr<ID3D12Fence> seen;
        check(browser_side.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&seen)), "creating a fence");
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        started = std::chrono::steady_clock::now();
        for (int index = 0; index < frames_to_time; ++index) {
            float shade_of_frame = static_cast<float>(index % 256) / 255.0f;
            auto timed_frame = draw_frame({ shade_of_frame, 1.0f - shade_of_frame, 0.5f, 1.0f });
            if (timed_frame.fence_handle) {
                ComPtr<ID3D12Fence> drawn;
                check(browser_side.device->OpenSharedHandle(timed_frame.fence_handle, IID_PPV_ARGS(&drawn)),
                    "opening a fence");
                check(browser_side.queue->Wait(drawn.Get(), timed_frame.fence_value), "having the queue wait");
                CloseHandle(timed_frame.fence_handle);
            }
            check(browser_side.queue->Signal(seen.Get(), static_cast<UINT64>(index) + 1), "signalling");
            instance.ProcessEvents();
        }
        check(seen->SetEventOnCompletion(static_cast<UINT64>(frames_to_time), event), "waiting for the last frame");
        if (WaitForSingleObject(event, 30'000) != WAIT_OBJECT_0)
            fail("the frames did not finish in thirty seconds");
        CloseHandle(event);
        auto elapsed = milliseconds_since(started);
        std::printf("%d frames of %ux%u, each handed over with a fence: %.1f ms, %.3f ms a frame\n", frames_to_time,
            texture_width, texture_height, elapsed, elapsed / frames_to_time);
    }

    std::printf("%s\n", all_as_expected ? "PASSED: Dawn drew the triangle into the browser's kind of shared texture."
                                        : "FAILED: the pixels are not the triangle.");
    return all_as_expected ? 0 : 1;
}
