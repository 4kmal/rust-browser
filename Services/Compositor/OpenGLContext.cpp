/*
 * Copyright (c) 2024, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// Define GL_GLEXT_PROTOTYPES before OpenGLContext.h pulls in the GL headers without it.
#define GL_GLEXT_PROTOTYPES 1
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
extern "C" {
#include <GLES2/gl2ext_angle.h>
}
#include <GLES3/gl3.h>

// Define EGL_EGLEXT_PROTOTYPES before eglext.h pulls in the ANGLE extension headers without it.
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
extern "C" {
#include <EGL/eglext_angle.h>
}

#include <AK/HashMap.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <Compositor/PaintingSurface.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#ifdef USE_VULKAN_DMABUF_IMAGES
#    include <LibGfx/VulkanImage.h>
#endif
#include <Compositor/GpuDeviceLoss.h>
#include <Compositor/OpenGLContext.h>
#include <Compositor/SkiaBackendContext.h>
#include <Compositor/SkiaUtils.h>
#include <Compositor/WebGLColorBufferTurns.h>

#include <core/SkCanvas.h>
#include <core/SkImage.h>

#ifdef USE_DIRECTX
#    include <AK/Time.h>
#    include <LibCore/Environment.h>
#    include <LibGfx/D3DSharedTexture.h>
#    include <LibGfx/Direct3DContext.h>
#    include <d3d11_4.h>
#    include <d3d12.h>
#    include <wrl/client.h>
#endif

// Enable WebGL if we're on macOS and can use Metal, if Linux can use ANGLE's OpenGL backend for CPU-painting tests,
// if Windows can use ANGLE's Direct3D 11 backend, or if we can use shareable Vulkan images.
#if defined(ENABLE_WEBGL_CPU_PAINTING_SURFACE) || defined(USE_VULKAN_DMABUF_IMAGES)
#    define ENABLE_WEBGL 1
#endif

namespace Compositor {

using namespace Compositing::WebGL;

struct OpenGLContext::ColorBuffer {
    RefPtr<Gfx::PaintingSurface> painting_surface;
#ifdef AK_OS_MACOS
    OwnPtr<Gfx::SharedImageBuffer> shared_image_buffer;
#endif
#if defined(AK_OS_MACOS) || defined(USE_DIRECTX)
    RefPtr<PresentableSurface> presentable_surface;
#endif
    EGLSurface surface { EGL_NO_SURFACE };
#if defined(USE_VULKAN_DMABUF_IMAGES) || defined(USE_DIRECTX)
    EGLImage egl_image { EGL_NO_IMAGE };
#endif
    GLuint texture { 0 };
#ifdef USE_DIRECTX
    // Where Skia's queue stood after it was last given a drawing of this buffer into a 2D canvas: see
    // keep_presented_frame_until_copied_out().
    Optional<u64> mark_behind_copies_out {};
#endif

    bool is_allocated() const { return painting_surface; }
};

struct OpenGLContext::Impl {
    AK_ALLOC_WITH_KMALLOC;

    EGLDisplay display { EGL_NO_DISPLAY };
    EGLConfig config { EGL_NO_CONFIG_KHR };
    EGLContext context { EGL_NO_CONTEXT };

    GLuint framebuffer { 0 };
    GLuint depth_buffer { 0 };
    EGLint texture_target { 0 };
    bool uses_cpu_painting_surface { false };
    Optional<bool> supports_copy_texture {};

    // A shared drawing buffer is composited straight from GPU memory, so presenting moves the default framebuffer
    // to another color buffer instead of letting the page draw over the frame being composited. Besides the
    // presented buffer and the one being drawn, a third holds the frame presented before, which a raster submitted
    // before the latest present may still be reading on the GPU. A fourth is allocated only while the window server
    // shows the buffers itself and still reads the other two. The CPU painting surface is a copy made when
    // presenting, so it only uses the first.
    static constexpr size_t usual_color_buffer_count = 3;
    Array<ColorBuffer, usual_color_buffer_count + 1> color_buffers {};
    // What Skia draws for an upload into one of the page's textures, at the size of the latest upload.
    ColorBuffer upload_color_buffer {};
    Gfx::IntSize upload_color_buffer_size {};
    size_t drawing_color_buffer_index { 0 };
    Optional<size_t> presented_color_buffer_index {};

#ifdef USE_DIRECTX
    // ANGLE draws a frame with its Direct3D 11 device, and Skia composites it with its Direct3D 12 device. The two
    // devices run their work independently, so a fence that both of them know keeps Skia from reading a frame that
    // ANGLE has not finished drawing: see order_compositing_after_drawing().
    struct FrameFence {
        Microsoft::WRL::ComPtr<ID3D11DeviceContext4> d3d11_context;
        Microsoft::WRL::ComPtr<ID3D11Fence> d3d11_fence;
        Microsoft::WRL::ComPtr<ID3D12Fence> d3d12_fence;
        HANDLE reached_event { nullptr };
        u64 last_signaled_value { 0 };
    };
    enum class FrameFenceState : u8 {
        NotCreated,
        Ready,
        Unavailable,
    };
    FrameFence frame_fence {};
    FrameFenceState frame_fence_state { FrameFenceState::NotCreated };

    // ANGLE's device as the context first got it, kept to ask whether the driver has removed it: ANGLE does not hand
    // out a device that it has lost.
    Microsoft::WRL::ComPtr<ID3D11Device1> first_device {};

    // What LADYBIRD_WEBGL_SYNC_LOG reports: how long this thread stood still per frame to keep the two devices in order.
    struct {
        u64 frames { 0 };
        AK::Duration total {};
        AK::Duration longest {};
        Optional<MonotonicTime> last_report {};
    } sync_timing {};
#endif

#ifdef USE_VULKAN_DMABUF_IMAGES
    struct {
        PFNEGLQUERYDMABUFFORMATSEXTPROC query_dma_buf_formats { nullptr };
        PFNEGLQUERYDMABUFMODIFIERSEXTPROC query_dma_buf_modifiers { nullptr };
    } ext_procs;
#endif
};

OpenGLContext::OpenGLContext(RefPtr<Gfx::SkiaBackendContext> skia_backend_context, Impl impl, WebGLVersion webgl_version, DrawingBufferOptions drawing_buffer_options)
    : m_skia_backend_context(move(skia_backend_context))
    , m_impl(make<Impl>(move(impl)))
    , m_webgl_version(webgl_version)
    , m_drawing_buffer_options(drawing_buffer_options)
{
}

OpenGLContext::~OpenGLContext()
{
#ifdef ENABLE_WEBGL
    free_surface_resources();
    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(m_impl->display, m_impl->context);
#endif
#ifdef USE_DIRECTX
    if (m_impl->frame_fence.reached_event)
        CloseHandle(m_impl->frame_fence.reached_event);
#endif
}

void OpenGLContext::free_surface_resources()
{
#ifdef ENABLE_WEBGL
    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);

    if (m_impl->framebuffer) {
        glDeleteFramebuffers(1, &m_impl->framebuffer);
        m_impl->framebuffer = 0;
    }

    if (m_impl->depth_buffer) {
        glDeleteRenderbuffers(1, &m_impl->depth_buffer);
        m_impl->depth_buffer = 0;
    }

    for (auto& color_buffer : m_impl->color_buffers)
        free_color_buffer(color_buffer);
    free_color_buffer(m_impl->upload_color_buffer);
    m_impl->upload_color_buffer_size = {};
    m_impl->drawing_color_buffer_index = 0;
    m_impl->presented_color_buffer_index.clear();
#endif
}

void OpenGLContext::free_color_buffer([[maybe_unused]] ColorBuffer& color_buffer)
{
#ifdef ENABLE_WEBGL
    if (color_buffer.texture) {
        glDeleteTextures(1, &color_buffer.texture);
        color_buffer.texture = 0;
    }

#    if defined(USE_VULKAN_DMABUF_IMAGES) || defined(USE_DIRECTX)
    if (color_buffer.egl_image != EGL_NO_IMAGE) {
        eglDestroyImage(m_impl->display, color_buffer.egl_image);
        color_buffer.egl_image = EGL_NO_IMAGE;
    }
#    endif

    if (color_buffer.surface != EGL_NO_SURFACE) {
#    ifdef AK_OS_MACOS
        eglReleaseTexImage(m_impl->display, color_buffer.surface, EGL_BACK_BUFFER);
#    endif
        eglDestroySurface(m_impl->display, color_buffer.surface);
        color_buffer.surface = EGL_NO_SURFACE;
    }

    // NB: The compositor may still hold the painting surface of the presented buffer; it keeps the shared image alive.
    color_buffer.painting_surface = nullptr;
#    ifdef AK_OS_MACOS
    color_buffer.shared_image_buffer = nullptr;
#    endif
#    if defined(AK_OS_MACOS) || defined(USE_DIRECTX)
    color_buffer.presentable_surface = nullptr;
#    endif
#    ifdef USE_DIRECTX
    color_buffer.mark_behind_copies_out = {};
#    endif
#endif
}

#ifdef ENABLE_WEBGL
static EGLConfig get_egl_config(EGLDisplay display)
{
    EGLint const config_attribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_STENCIL_SIZE, 8,
        EGL_NONE
    };

    EGLint number_of_configs;
    eglChooseConfig(display, config_attribs, NULL, 0, &number_of_configs);

    Vector<EGLConfig> configs;
    configs.resize(number_of_configs);
    eglChooseConfig(display, config_attribs, configs.data(), number_of_configs, &number_of_configs);
    return number_of_configs > 0 ? configs[0] : EGL_NO_CONFIG_KHR;
}

static bool extension_list_contains(GLenum list, StringView extension)
{
    auto const* extensions = reinterpret_cast<char const*>(glGetString(list));
    return extensions && StringView { extensions, strlen(extensions) }.split_view(' ').contains_slow(extension);
}
#endif

#ifdef USE_DIRECTX
static Microsoft::WRL::ComPtr<ID3D11Device1> get_d3d11_device(EGLDisplay display)
{
    EGLAttrib device = 0;
    if (!eglQueryDisplayAttribEXT(display, EGL_DEVICE_EXT, &device))
        return {};
    EGLAttrib d3d11_device = 0;
    if (!eglQueryDeviceAttribEXT(reinterpret_cast<EGLDeviceEXT>(device), EGL_D3D11_DEVICE_ANGLE, &d3d11_device))
        return {};
    Microsoft::WRL::ComPtr<ID3D11Device1> d3d11_device1;
    if (FAILED(reinterpret_cast<ID3D11Device*>(d3d11_device)->QueryInterface(IID_PPV_ARGS(&d3d11_device1))))
        return {};
    return d3d11_device1;
}
#endif

void const* OpenGLContext::address_of_function([[maybe_unused]] char const* name)
{
#ifdef ENABLE_WEBGL
    return reinterpret_cast<void const*>(eglGetProcAddress(name));
#else
    return nullptr;
#endif
}

OwnPtr<OpenGLContext> OpenGLContext::create(RefPtr<Gfx::SkiaBackendContext> skia_backend_context, WebGLVersion webgl_version, [[maybe_unused]] DrawingBufferOptions drawing_buffer_options)
{
#ifdef ENABLE_WEBGL
#    ifdef ENABLE_WEBGL_CPU_PAINTING_SURFACE
    bool use_cpu_painting_surface = !skia_backend_context;
#    else
    if (!skia_backend_context)
        return {};
    bool use_cpu_painting_surface = false;
#    endif

#    if !defined(AK_OS_MACOS) && !defined(USE_VULKAN_DMABUF_IMAGES) && !defined(USE_DIRECTX)
    if (!use_cpu_painting_surface)
        return {};
#    endif

    Vector<EGLAttrib, 8> display_attributes {
        EGL_PLATFORM_ANGLE_TYPE_ANGLE,
#    if defined(AK_OS_MACOS)
        EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE,
#    elif defined(USE_VULKAN_DMABUF_IMAGES) || (defined(AK_OS_LINUX) && !defined(AK_OS_ANDROID))
        EGL_PLATFORM_ANGLE_TYPE_OPENGL_ANGLE,
        EGL_PLATFORM_ANGLE_NATIVE_PLATFORM_TYPE_ANGLE,
        EGL_PLATFORM_SURFACELESS_MESA,
#    elif defined(AK_OS_WINDOWS)
        EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
#    endif
    };
#    ifdef USE_DIRECTX
    // ANGLE can only open the textures that Skia composites if its device is on the same adapter as Skia's.
    if (!use_cpu_painting_surface) {
        auto adapter_luid = skia_backend_context->direct3d_context().adapter_luid();
        display_attributes.append(EGL_PLATFORM_ANGLE_D3D_LUID_HIGH_ANGLE);
        display_attributes.append(static_cast<i32>(adapter_luid >> 32));
        display_attributes.append(EGL_PLATFORM_ANGLE_D3D_LUID_LOW_ANGLE);
        display_attributes.append(static_cast<u32>(adapter_luid));
    }
#    endif
    display_attributes.append(EGL_NONE);

    auto display = eglGetPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, reinterpret_cast<void*>(EGL_DEFAULT_DISPLAY), display_attributes.data());
    if (display == EGL_NO_DISPLAY) {
        dbgln("Failed to get EGL display");
        return {};
    }

    EGLint major, minor;
    if (!eglInitialize(display, &major, &minor)) {
        dbgln("Failed to initialize EGL");
        return {};
    }

    auto* config = get_egl_config(display);
    if (config == EGL_NO_CONFIG_KHR) {
        dbgln("Failed to find EGLConfig");
        return {};
    }

    EGLint texture_target;
#    if defined(AK_OS_MACOS)
    if (use_cpu_painting_surface) {
        texture_target = EGL_TEXTURE_2D;
    } else {
        eglGetConfigAttrib(display, config, EGL_BIND_TO_TEXTURE_TARGET_ANGLE, &texture_target);
        VERIFY(texture_target == EGL_TEXTURE_RECTANGLE_ANGLE || texture_target == EGL_TEXTURE_2D);
    }
#    else
    texture_target = EGL_TEXTURE_2D;
#    endif

    EGLint context_attributes[] = {
        EGL_CONTEXT_CLIENT_VERSION,
        webgl_version == WebGLVersion::WebGL1 ? 2 : 3,
        EGL_CONTEXT_WEBGL_COMPATIBILITY_ANGLE,
        EGL_TRUE,
        EGL_ROBUST_RESOURCE_INITIALIZATION_ANGLE,
        EGL_TRUE,
        EGL_CONTEXT_OPENGL_BACKWARDS_COMPATIBLE_ANGLE,
        EGL_FALSE,
        // WebGL has no client arrays. With them, ANGLE's GL backend shares a default vertex array between contexts.
        EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE,
        EGL_FALSE,
        // NB: A WebGL context starts with its extensions disabled, and a page enables one with getExtension(). The
        //     one extension that the drawing buffers need, GL_OES_EGL_image, is asked for below.
        EGL_NONE,
        EGL_NONE,
    };
    auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
    if (context == EGL_NO_CONTEXT) {
        dbgln("Failed to create EGL context");
        return {};
    }

#    ifdef USE_VULKAN_DMABUF_IMAGES
    PFNEGLQUERYDMABUFFORMATSEXTPROC pfn_egl_query_dma_buf_formats_ext = nullptr;
    PFNEGLQUERYDMABUFMODIFIERSEXTPROC pfn_egl_query_dma_buf_modifiers_ext = nullptr;

    if (!use_cpu_painting_surface) {
        pfn_egl_query_dma_buf_formats_ext = reinterpret_cast<PFNEGLQUERYDMABUFFORMATSEXTPROC>(eglGetProcAddress("eglQueryDmaBufFormatsEXT"));
        if (!pfn_egl_query_dma_buf_formats_ext) {
            dbgln("eglQueryDmaBufFormatsEXT unavailable");
            return {};
        }

        pfn_egl_query_dma_buf_modifiers_ext = reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
        if (!pfn_egl_query_dma_buf_modifiers_ext) {
            dbgln("eglQueryDmaBufModifiersEXT unavailable");
            return {};
        }
    }
#    endif

#    if defined(USE_DIRECTX) || defined(USE_VULKAN_DMABUF_IMAGES)
    if (!use_cpu_painting_surface) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context);
        // Drawing buffers are imported as EGL images, which a WebGL context leaves disabled.
        if (extension_list_contains(GL_REQUESTABLE_EXTENSIONS_ANGLE, "GL_OES_EGL_image"sv)) {
            glRequestExtensionANGLE("GL_OES_EGL_image");
        } else {
#        ifdef USE_DIRECTX
            dbgln("Compositor: ANGLE cannot import EGL images; falling back to a CPU painting surface");
            use_cpu_painting_surface = true;
#        else
            dbgln("Compositor: ANGLE cannot import EGL images, which WebGL's drawing buffers need");
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(display, context);
            return {};
#        endif
        }
    }
#    endif

    return make<OpenGLContext>(skia_backend_context, Impl {
                                                         .display = display,
                                                         .config = config,
                                                         .context = context,
                                                         .texture_target = texture_target,
                                                         .uses_cpu_painting_surface = use_cpu_painting_surface,
#    ifdef USE_VULKAN_DMABUF_IMAGES
                                                         .ext_procs = {
                                                             .query_dma_buf_formats = pfn_egl_query_dma_buf_formats_ext,
                                                             .query_dma_buf_modifiers = pfn_egl_query_dma_buf_modifiers_ext,
                                                         },
#    endif
                                                     },
        webgl_version, drawing_buffer_options);
#else
    (void)skia_backend_context;
    (void)webgl_version;
    return {};
#endif
}

#ifdef ENABLE_WEBGL
u32 OpenGLContext::color_buffer_texture_target() const
{
    return m_impl->texture_target == EGL_TEXTURE_RECTANGLE_ANGLE ? GL_TEXTURE_RECTANGLE_ANGLE : GL_TEXTURE_2D;
}

// Color buffers are also allocated when the canvas is resized and while presenting, between the page's commands, so
// setting one up must leave the page's texture binding alone.
template<typename Callback>
static void with_texture_bound(GLenum target, GLuint texture, Callback callback)
{
    GLint original_texture = 0;
    glGetIntegerv(target == GL_TEXTURE_RECTANGLE_ANGLE ? GL_TEXTURE_BINDING_RECTANGLE_ANGLE : GL_TEXTURE_BINDING_2D, &original_texture);
    glBindTexture(target, texture);
    callback();
    glBindTexture(target, original_texture);
}
#endif

#ifdef AK_OS_MACOS
void OpenGLContext::allocate_iosurface_color_buffer(ColorBuffer& color_buffer, Gfx::IntSize size, Gfx::PaintingSurface::Origin origin)
{
    color_buffer.shared_image_buffer = make<Gfx::SharedImageBuffer>(Gfx::SharedImageBuffer::create(size));
    color_buffer.painting_surface = Gfx::PaintingSurface::create_from_shared_image_buffer(*color_buffer.shared_image_buffer, *m_skia_backend_context, origin);
    color_buffer.presentable_surface = PresentableSurface::create_over_iosurface(*color_buffer.painting_surface, origin, *color_buffer.shared_image_buffer);

    EGLint const surface_attributes[] = {
        EGL_WIDTH,
        size.width(),
        EGL_HEIGHT,
        size.height(),
        EGL_IOSURFACE_PLANE_ANGLE,
        0,
        EGL_TEXTURE_TARGET,
        m_impl->texture_target,
        EGL_TEXTURE_INTERNAL_FORMAT_ANGLE,
        GL_BGRA_EXT,
        EGL_TEXTURE_FORMAT,
        EGL_TEXTURE_RGBA,
        EGL_TEXTURE_TYPE_ANGLE,
        GL_UNSIGNED_BYTE,
        EGL_NONE,
        EGL_NONE,
    };
    color_buffer.surface = eglCreatePbufferFromClientBuffer(m_impl->display, EGL_IOSURFACE_ANGLE, color_buffer.shared_image_buffer->iosurface_handle().core_foundation_pointer(), m_impl->config, surface_attributes);

    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);

    glGenTextures(1, &color_buffer.texture);
    with_texture_bound(color_buffer_texture_target(), color_buffer.texture, [&] {
        auto result = eglBindTexImage(m_impl->display, color_buffer.surface, EGL_BACK_BUFFER);
        VERIFY(result == EGL_TRUE);
    });
}
#endif

#if defined(USE_VULKAN_DMABUF_IMAGES) || defined(USE_DIRECTX)
void OpenGLContext::create_texture_from_egl_image(ColorBuffer& color_buffer)
{
    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);

    glGenTextures(1, &color_buffer.texture);
    with_texture_bound(GL_TEXTURE_2D, color_buffer.texture, [&] {
        glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, color_buffer.egl_image);
    });
}
#endif

#ifdef USE_DIRECTX
// The driver removes a device whose work hung the GPU. ANGLE then draws nothing more in this process, for any page, so
// the browser is told, which starts a new GPU process: see GpuDeviceLoss.h.
void OpenGLContext::report_device_if_lost()
{
    if (auto const& device = m_impl->first_device) {
        if (auto reason = device->GetDeviceRemovedReason(); reason != S_OK) {
            report_gpu_device_loss(ByteString::formatted("The Direct3D 11 device that WebGL draws with ({})", Error::from_windows_error(reason)));
            return;
        }
    }
    if (presented_webgl_frame_pretends_device_loss())
        report_gpu_device_loss("The Direct3D 11 device that WebGL draws with (as LADYBIRD_GPU_DEVICE_LOSS_AFTER_WEBGL_FRAMES asks)"sv);
}

bool OpenGLContext::allocate_d3d_color_buffer(ColorBuffer& color_buffer, Gfx::IntSize size, Gfx::PaintingSurface::Origin origin, bool has_alpha)
{
    auto d3d11_device = get_d3d11_device(m_impl->display);
    if (!d3d11_device) {
        dbgln("Compositor: ANGLE's Direct3D 11 device is unavailable");
        report_device_if_lost();
        return false;
    }
    if (!m_impl->first_device)
        m_impl->first_device = d3d11_device;

    auto texture = Gfx::D3DSharedTexture::create(m_skia_backend_context->direct3d_context(), size);
    if (texture.is_error()) {
        dbgln("Compositor: Failed to allocate a shared Direct3D texture for WebGL: {}", texture.error());
        return false;
    }

    // Skia composites the texture from its Direct3D 12 device, and ANGLE draws into it from its own Direct3D 11
    // device, which opens it through its shared handle. The EGL image keeps a reference to what ANGLE opened.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d11_texture;
    auto result = d3d11_device->OpenSharedResource1(texture.value()->shared_handle(), IID_PPV_ARGS(&d3d11_texture));
    if (FAILED(result)) {
        dbgln("Compositor: ANGLE failed to open a shared Direct3D texture: {}", Error::from_windows_error(result));
        return false;
    }

    // For a buffer without alpha, ANGLE is told to take the texture as RGB. It then keeps the texture's alpha channel at
    // 1 whatever the page clears, draws or copies into it, and tells the page that the buffer has no alpha bits. So
    // Skia and the window server, which read the texture itself, find every pixel opaque.
    EGLAttrib const attributes_without_alpha[] = { EGL_TEXTURE_INTERNAL_FORMAT_ANGLE, GL_RGB, EGL_NONE };
    auto client_buffer = static_cast<EGLClientBuffer>(d3d11_texture.Get());
    color_buffer.egl_image = eglCreateImage(m_impl->display, EGL_NO_CONTEXT, EGL_D3D11_TEXTURE_ANGLE, client_buffer, has_alpha ? nullptr : attributes_without_alpha);
    if (color_buffer.egl_image == EGL_NO_IMAGE && !has_alpha) {
        dbgln("Compositor: ANGLE does not take a shared Direct3D texture as one without alpha ({:#x}), so the drawing buffer keeps its alpha", eglGetError());
        color_buffer.egl_image = eglCreateImage(m_impl->display, EGL_NO_CONTEXT, EGL_D3D11_TEXTURE_ANGLE, client_buffer, nullptr);
    }
    if (color_buffer.egl_image == EGL_NO_IMAGE) {
        dbgln("Compositor: eglCreateImage for a shared Direct3D texture failed: {:#x}", eglGetError());
        return false;
    }

    auto painting_surface = Gfx::PaintingSurface::create_from_d3d_texture(*m_skia_backend_context, texture.release_value(), origin);
    if (painting_surface.is_error()) {
        dbgln("Compositor: {}", painting_surface.error());
        free_color_buffer(color_buffer);
        return false;
    }
    color_buffer.painting_surface = painting_surface.release_value();
    color_buffer.presentable_surface = PresentableSurface::create_copied_into_swap_chain(*color_buffer.painting_surface, origin);

    create_texture_from_egl_image(color_buffer);
    return true;
}
#endif

#ifdef USE_VULKAN_DMABUF_IMAGES
bool OpenGLContext::allocate_vkimage_color_buffer(ColorBuffer& color_buffer, Gfx::IntSize size, Gfx::PaintingSurface::Origin origin)
{
    VERIFY(m_skia_backend_context);

    VkFormat vulkan_format = VK_FORMAT_B8G8R8A8_UNORM;
    uint32_t drm_format = Gfx::vk_format_to_drm_format(vulkan_format);

    // Ensure that our format is supported by the implementation.
    // FIXME: try other formats if not?
    EGLint num_formats = 0;
    m_impl->ext_procs.query_dma_buf_formats(m_impl->display, 0, nullptr, &num_formats);
    Vector<EGLint> egl_formats;
    egl_formats.resize(num_formats);
    m_impl->ext_procs.query_dma_buf_formats(m_impl->display, num_formats, egl_formats.data(), &num_formats);
    if (egl_formats.find(drm_format) == egl_formats.end()) {
        dbgln("Compositor: DMABUF format {:#x} is not supported by this driver; falling back to a CPU painting surface", drm_format);
        return false;
    }

    EGLint num_modifiers = 0;
    m_impl->ext_procs.query_dma_buf_modifiers(m_impl->display, drm_format, 0, nullptr, nullptr, &num_modifiers);
    Vector<uint64_t> egl_modifiers;
    egl_modifiers.resize(num_modifiers);
    Vector<EGLBoolean> external_only;
    external_only.resize(num_modifiers);
    m_impl->ext_procs.query_dma_buf_modifiers(m_impl->display, drm_format, num_modifiers, egl_modifiers.data(), external_only.data(), &num_modifiers);
    Vector<uint64_t> renderable_modifiers;
    for (int i = 0; i < num_modifiers; ++i) {
        if (!external_only[i]) {
            renderable_modifiers.append(egl_modifiers[i]);
        }
    }

    auto vulkan_image_or_error = Gfx::create_shared_vulkan_image(m_skia_backend_context->vulkan_context(), size.width(), size.height(), vulkan_format, renderable_modifiers);
    if (vulkan_image_or_error.is_error()) {
        dbgln("Compositor: create_shared_vulkan_image failed ({}); falling back to a CPU painting surface", vulkan_image_or_error.error());
        return false;
    }
    auto vulkan_image = vulkan_image_or_error.release_value();
    color_buffer.painting_surface = Gfx::PaintingSurface::create_from_vkimage(*m_skia_backend_context, vulkan_image, origin);

    EGLAttrib attribs[] = {
        EGL_WIDTH,
        size.width(),
        EGL_HEIGHT,
        size.height(),
        EGL_LINUX_DRM_FOURCC_EXT,
        drm_format,
        EGL_DMA_BUF_PLANE0_FD_EXT,
        vulkan_image->get_dma_buf_fd(), // EGL takes ownership of the fd
        EGL_DMA_BUF_PLANE0_OFFSET_EXT,
        0,
        EGL_DMA_BUF_PLANE0_PITCH_EXT,
        static_cast<uint32_t>(vulkan_image->info.row_pitch),
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
        static_cast<uint32_t>(vulkan_image->info.modifier & 0xffffffff),
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
        static_cast<uint32_t>(vulkan_image->info.modifier >> 32),
        EGL_NONE,
    };
    color_buffer.egl_image = eglCreateImage(m_impl->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attribs);
    if (color_buffer.egl_image == EGL_NO_IMAGE) {
        dbgln("Compositor: eglCreateImage for the DMABUF failed; falling back to a CPU painting surface");
        free_color_buffer(color_buffer);
        return false;
    }

    create_texture_from_egl_image(color_buffer);
    return true;
}
#endif

#if defined(ENABLE_WEBGL_CPU_PAINTING_SURFACE)
void OpenGLContext::allocate_cpu_painting_surface(ColorBuffer& color_buffer)
{
    // Without alpha, neither the surface that is composited has any, nor the texture that the page draws into.
    auto has_alpha = m_drawing_buffer_options.alpha;
    color_buffer.painting_surface = Gfx::PaintingSurface::create_with_size(
        m_size,
        has_alpha ? Gfx::BitmapFormat::BGRA8888 : Gfx::BitmapFormat::BGRx8888,
        Gfx::AlphaType::Premultiplied);

    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);

    glGenTextures(1, &color_buffer.texture);
    with_texture_bound(GL_TEXTURE_2D, color_buffer.texture, [&] {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    });
    specify_cpu_drawing_texture(color_buffer, has_alpha);
}

void OpenGLContext::specify_cpu_drawing_texture(ColorBuffer const& color_buffer, bool has_alpha)
{
    with_texture_bound(GL_TEXTURE_2D, color_buffer.texture, [&] {
        auto has_pixel_buffer_objects = supports_pixel_buffer_objects();
        GLint original_pixel_unpack_buffer = 0;
        if (has_pixel_buffer_objects) {
            glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &original_pixel_unpack_buffer);
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        GLenum format = has_alpha ? GL_RGBA : GL_RGB;
        glTexImage2D(GL_TEXTURE_2D, 0, format, m_size.width(), m_size.height(), 0, format, GL_UNSIGNED_BYTE, nullptr);
        if (has_pixel_buffer_objects)
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, original_pixel_unpack_buffer);
    });
}

void OpenGLContext::copy_default_framebuffer_to_cpu_painting_surface()
{
    VERIFY(m_impl->uses_cpu_painting_surface);
    auto& painting_surface = m_impl->color_buffers[m_impl->drawing_color_buffer_index].painting_surface;
    VERIFY(painting_surface);

    auto bitmap = MUST(Gfx::Bitmap::create(Gfx::BitmapFormat::RGBA8888, Gfx::AlphaType::Premultiplied, m_size));

    GLenum framebuffer_target = GL_FRAMEBUFFER;
    GLenum framebuffer_binding = GL_FRAMEBUFFER_BINDING;
    if (m_webgl_version == WebGLVersion::WebGL2) {
        framebuffer_target = GL_READ_FRAMEBUFFER;
        framebuffer_binding = GL_READ_FRAMEBUFFER_BINDING;
    }

    GLint original_framebuffer;
    glGetIntegerv(framebuffer_binding, &original_framebuffer);

    GLint original_read_buffer = GL_COLOR_ATTACHMENT0;
    if (m_webgl_version == WebGLVersion::WebGL2)
        glGetIntegerv(GL_READ_BUFFER, &original_read_buffer);

    glBindFramebuffer(framebuffer_target, default_framebuffer());
    if (m_webgl_version == WebGLVersion::WebGL2)
        glReadBuffer(GL_COLOR_ATTACHMENT0);

    GLint original_pack_alignment;
    glGetIntegerv(GL_PACK_ALIGNMENT, &original_pack_alignment);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);

    auto has_pixel_buffer_objects = supports_pixel_buffer_objects();
    GLint original_pixel_pack_buffer = 0;
    if (has_pixel_buffer_objects) {
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &original_pixel_pack_buffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }

    auto has_pack_subimage_parameters = supports_pack_subimage_parameters();
    GLint original_pack_row_length = 0;
    GLint original_pack_skip_pixels = 0;
    GLint original_pack_skip_rows = 0;
    if (has_pack_subimage_parameters) {
        glGetIntegerv(GL_PACK_ROW_LENGTH, &original_pack_row_length);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &original_pack_skip_pixels);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &original_pack_skip_rows);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    }

    // ANGLE's Direct3D 11 backend waits for the GPU on every glReadPixels(), so the frame is read with one call. The
    // page's pack state decides where in the bitmap that call writes, so ANGLE is told the size of the bitmap and
    // refuses to write past it.
    VERIFY(bitmap->pitch() == static_cast<size_t>(m_size.width()) * sizeof(Gfx::RawPixel));
    glReadPixelsRobustANGLE(0, 0, m_size.width(), m_size.height(), GL_RGBA, GL_UNSIGNED_BYTE, static_cast<GLsizei>(bitmap->size_in_bytes()), nullptr, nullptr, nullptr, bitmap->scanline_u8(0));

    // GL's rows go from the bottom of the image up, so flip them into the bitmap's top-down order.
    for (int top = 0, bottom = m_size.height() - 1; top < bottom; ++top, --bottom) {
        auto* top_row = bitmap->scanline(top);
        auto* bottom_row = bitmap->scanline(bottom);
        for (int x = 0; x < m_size.width(); ++x)
            swap(top_row[x], bottom_row[x]);
    }

    if (has_pack_subimage_parameters) {
        glPixelStorei(GL_PACK_ROW_LENGTH, original_pack_row_length);
        glPixelStorei(GL_PACK_SKIP_PIXELS, original_pack_skip_pixels);
        glPixelStorei(GL_PACK_SKIP_ROWS, original_pack_skip_rows);
    }
    if (has_pixel_buffer_objects)
        glBindBuffer(GL_PIXEL_PACK_BUFFER, original_pixel_pack_buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, original_pack_alignment);

    glBindFramebuffer(framebuffer_target, original_framebuffer);
    if (m_webgl_version == WebGLVersion::WebGL2)
        glReadBuffer(original_read_buffer);

    painting_surface->write_from_bitmap(*bitmap);
}
#endif

void OpenGLContext::allocate_painting_surface_if_needed()
{
#ifdef ENABLE_WEBGL
    if (!m_drawing_buffer_needs_allocation)
        return;
    m_drawing_buffer_needs_allocation = false;

    free_surface_resources();

    VERIFY(!m_size.is_empty());

    auto& color_buffer = m_impl->color_buffers[m_impl->drawing_color_buffer_index];
#    if defined(ENABLE_WEBGL_CPU_PAINTING_SURFACE)
    // A driver can offer to share a drawing buffer with Skia and still fail to allocate one (an unsupported format or
    // modifier, or a failed import), so the context falls back to a CPU painting surface.
    if (!m_impl->uses_cpu_painting_surface && !allocate_color_buffer(color_buffer)) {
        m_impl->uses_cpu_painting_surface = true;
        free_surface_resources();
    }
    if (m_impl->uses_cpu_painting_surface)
        allocate_cpu_painting_surface(color_buffer);
#    else
    (void)allocate_color_buffer(color_buffer);
#    endif
    VERIFY(color_buffer.is_allocated());
    VERIFY(eglGetCurrentContext() == m_impl->context);

    glViewport(0, 0, m_size.width(), m_size.height());

    glGenFramebuffers(1, &m_impl->framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_impl->framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, color_buffer_texture_target(), color_buffer.texture, 0);

    if (m_drawing_buffer_options.depth || m_drawing_buffer_options.stencil) {
        glGenRenderbuffers(1, &m_impl->depth_buffer);
        glBindRenderbuffer(GL_RENDERBUFFER, m_impl->depth_buffer);

        if (m_drawing_buffer_options.depth && m_drawing_buffer_options.stencil) {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, m_size.width(), m_size.height());
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_impl->depth_buffer);
        } else if (m_drawing_buffer_options.depth) {
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, m_size.width(), m_size.height());
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_impl->depth_buffer);
        } else {
            VERIFY(m_drawing_buffer_options.stencil);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_STENCIL_INDEX8, m_size.width(), m_size.height());
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_impl->depth_buffer);
        }
    }

#    if defined(ENABLE_WEBGL_CPU_PAINTING_SURFACE)
    // A GL that cannot draw into a texture without alpha gets one with alpha. What is composited is the painting
    // surface, which has no alpha either way.
    if (m_impl->uses_cpu_painting_surface && !m_drawing_buffer_options.alpha && glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        dbgln("Compositor: Cannot draw into a texture without alpha, so the drawing buffer keeps its alpha");
        specify_cpu_drawing_texture(color_buffer, true);
    }
#    endif
    VERIFY(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

    if (!m_drawing_buffer_options.alpha)
        clear_new_drawing_buffer_without_alpha();
#endif
}

#ifdef ENABLE_WEBGL
// A page cannot write the alpha of a drawing buffer without alpha, but the memory behind the buffer has an alpha
// channel all the same, which starts out as 0 and which whoever composites the buffer reads. A clear makes it opaque:
// the alpha that ANGLE keeps for such a buffer is cleared to 1. The buffers that presenting moves the page onto later
// are cleared before the page's next frame, or filled with a copy of the frame before, like any other.
void OpenGLContext::clear_new_drawing_buffer_without_alpha()
{
    GLfloat clear_color[4] {};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear_color);
    auto scissor_test = glIsEnabled(GL_SCISSOR_TEST);
    auto rasterizer_discard = m_webgl_version == WebGLVersion::WebGL2 && glIsEnabled(GL_RASTERIZER_DISCARD);
    // NB: With the extension for it, a page gives every draw buffer a write mask of its own, and glColorMask() would
    //     replace them all, so only the mask of the draw buffer that is cleared is changed.
    auto has_write_mask_per_draw_buffer = extension_list_contains(GL_EXTENSIONS, "GL_OES_draw_buffers_indexed"sv);
    GLboolean write_mask[4] {};
    if (has_write_mask_per_draw_buffer) {
        GLint write_mask_of_first_draw_buffer[4] {};
        glGetIntegeri_v(GL_COLOR_WRITEMASK, 0, write_mask_of_first_draw_buffer);
        for (size_t i = 0; i < 4; ++i)
            write_mask[i] = write_mask_of_first_draw_buffer[i] ? GL_TRUE : GL_FALSE;
    } else {
        glGetBooleanv(GL_COLOR_WRITEMASK, write_mask);
    }

    if (scissor_test)
        glDisable(GL_SCISSOR_TEST);
    if (rasterizer_discard)
        glDisable(GL_RASTERIZER_DISCARD);
    if (has_write_mask_per_draw_buffer)
        glColorMaskiOES(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    else
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 0);

    glClear(GL_COLOR_BUFFER_BIT);

    glClearColor(clear_color[0], clear_color[1], clear_color[2], clear_color[3]);
    if (has_write_mask_per_draw_buffer)
        glColorMaskiOES(0, write_mask[0], write_mask[1], write_mask[2], write_mask[3]);
    else
        glColorMask(write_mask[0], write_mask[1], write_mask[2], write_mask[3]);
    if (rasterizer_discard)
        glEnable(GL_RASTERIZER_DISCARD);
    if (scissor_test)
        glEnable(GL_SCISSOR_TEST);
}
#endif

void OpenGLContext::set_size(Gfx::IntSize const& size)
{
    if (m_size != size)
        m_drawing_buffer_needs_allocation = true;
    m_size = size;
}

void OpenGLContext::make_current()
{
#ifdef ENABLE_WEBGL
    allocate_painting_surface_if_needed();
    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);
#endif
}

#ifdef USE_DIRECTX
enum class DrawingSync : u8 {
    Fence,
    Finish,
    None,
};

// LADYBIRD_WEBGL_SYNC=finish brings back the wait for the GPU on every frame, to compare the two ways of doing this.
// LADYBIRD_WEBGL_SYNC=none leaves the two devices unordered, which shows unfinished frames: it is only there to prove
// that a test for unfinished frames can fail.
static DrawingSync drawing_sync()
{
    static auto const result = [] {
        auto value = Core::Environment::get("LADYBIRD_WEBGL_SYNC"sv);
        if (value.has_value() && *value == "finish"sv)
            return DrawingSync::Finish;
        if (value.has_value() && *value == "none"sv)
            return DrawingSync::None;
        return DrawingSync::Fence;
    }();
    return result;
}

static bool logs_sync_timing()
{
    static bool const result = Core::Environment::has("LADYBIRD_WEBGL_SYNC_LOG"sv);
    return result;
}

bool OpenGLContext::create_frame_fence()
{
    using Microsoft::WRL::ComPtr;
    auto& fence = m_impl->frame_fence;

    auto d3d11_device = get_d3d11_device(m_impl->display);
    ComPtr<ID3D11Device5> d3d11_device5;
    if (!d3d11_device || FAILED(d3d11_device.As(&d3d11_device5)))
        return false;
    ComPtr<ID3D11DeviceContext> immediate_context;
    d3d11_device->GetImmediateContext(&immediate_context);
    if (FAILED(immediate_context.As(&fence.d3d11_context)))
        return false;

    if (FAILED(d3d11_device5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence.d3d11_fence))))
        return false;
    HANDLE shared_handle = nullptr;
    if (FAILED(fence.d3d11_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &shared_handle)))
        return false;
    auto result = m_skia_backend_context->direct3d_context().device()->OpenSharedHandle(shared_handle, IID_PPV_ARGS(&fence.d3d12_fence));
    CloseHandle(shared_handle);
    if (FAILED(result))
        return false;

    fence.reached_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return fence.reached_event != nullptr;
}

// Makes Skia's device run what it is given from now on only after ANGLE's device has run everything the page has
// drawn so far, without this thread waiting for either. Returns false when that cannot be arranged, and the caller
// has to wait for the GPU instead.
bool OpenGLContext::order_compositing_after_drawing()
{
    using FrameFenceState = Impl::FrameFenceState;
    if (m_impl->frame_fence_state == FrameFenceState::Unavailable)
        return false;
    if (m_impl->frame_fence_state == FrameFenceState::NotCreated) {
        if (!create_frame_fence()) {
            dbgln("Compositor: ANGLE's and Skia's Direct3D devices cannot share a fence; waiting for the GPU on every WebGL frame instead");
            m_impl->frame_fence_state = FrameFenceState::Unavailable;
            return false;
        }
        m_impl->frame_fence_state = FrameFenceState::Ready;
    }
    auto& fence = m_impl->frame_fence;

    // Hand the frame's commands to ANGLE's device, and mark the end of the frame behind them.
    glFlush();
    auto value = fence.last_signaled_value + 1;
    if (FAILED(fence.d3d11_context->Signal(fence.d3d11_fence.Get(), value)))
        return false;
    fence.last_signaled_value = value;
    fence.d3d11_context->Flush();

    // Skia's queue starts nothing it is given after this before ANGLE's device has reached that mark.
    if (!m_skia_backend_context->direct3d_context().start_later_work_after(*fence.d3d12_fence.Get(), value))
        return false;

    // A page that draws faster than the GPU does would otherwise queue up frame after frame, and what is on screen
    // would fall further and further behind. So the GPU has to have finished the frame before this one. That costs
    // little: the GPU works on this frame meanwhile, and so do the page and this process on the next one.
    auto previous_value = value - 1;
    while (fence.d3d11_fence->GetCompletedValue() < previous_value) {
        if (FAILED(fence.d3d11_fence->SetEventOnCompletion(previous_value, fence.reached_event)))
            break;
        if (WaitForSingleObject(fence.reached_event, 1000) != WAIT_OBJECT_0)
            break;
    }
    return true;
}

void OpenGLContext::note_time_spent_on_sync(AK::Duration duration)
{
    auto& timing = m_impl->sync_timing;
    auto now = MonotonicTime::now();
    if (!timing.last_report.has_value())
        timing.last_report = now;
    ++timing.frames;
    timing.total += duration;
    timing.longest = max(timing.longest, duration);
    if (now - *timing.last_report < AK::Duration::from_seconds(2))
        return;

    auto name = "finish"sv;
    if (drawing_sync() == DrawingSync::None)
        name = "none"sv;
    else if (drawing_sync() == DrawingSync::Fence && m_impl->frame_fence_state == Impl::FrameFenceState::Ready)
        name = "fence"sv;
    dbgln("Compositor: WebGL sync ({}): {} frames, {:.2f} ms per frame, {:.2f} ms at most", name, timing.frames,
        static_cast<double>(timing.total.to_microseconds()) / 1000.0 / static_cast<double>(timing.frames),
        static_cast<double>(timing.longest.to_microseconds()) / 1000.0);
    timing = {};
    timing.last_report = now;
}
#endif

void OpenGLContext::flush_drawing_buffer()
{
#ifdef ENABLE_WEBGL
    make_current();

    // "Before the drawing buffer is presented for compositing the implementation shall ensure that all rendering operations have been flushed to the drawing buffer."
    // With Metal, glFlush flushes the command buffer, but without waiting for it to be scheduled or completed.
    // eglWaitUntilWorkScheduledANGLE flushes the command buffer, and waits until it has been scheduled, hence the name.
    // eglWaitUntilWorkScheduledANGLE only has an effect on CGL and Metal backends, so we only use it on macOS.
#    if defined(AK_OS_MACOS)
    if (m_impl->uses_cpu_painting_surface)
        glFinish();
    else
        eglWaitUntilWorkScheduledANGLE(m_impl->display);
#    elif defined(USE_DIRECTX)
    Optional<MonotonicTime> sync_started;
    if (logs_sync_timing())
        sync_started = MonotonicTime::now();
    if (!m_impl->uses_cpu_painting_surface && drawing_sync() == DrawingSync::None)
        glFlush();
    else if (m_impl->uses_cpu_painting_surface || drawing_sync() == DrawingSync::Finish || !order_compositing_after_drawing())
        glFinish();
    if (sync_started.has_value())
        note_time_spent_on_sync(MonotonicTime::now() - *sync_started);
#    else
    // FIXME: CPU sync for now, but it would be better to export a fence and have Skia wait for it before reading from a
    //        shared surface
    glFinish();
#    endif

#    if defined(ENABLE_WEBGL_CPU_PAINTING_SURFACE)
    if (m_impl->uses_cpu_painting_surface)
        copy_default_framebuffer_to_cpu_painting_surface();
#    endif
#endif
}

void OpenGLContext::present_drawing_buffer([[maybe_unused]] bool preserve_drawing_buffer)
{
#ifdef ENABLE_WEBGL
#    ifdef USE_DIRECTX
    if (!m_impl->uses_cpu_painting_surface)
        report_device_if_lost();
#    endif
    flush_drawing_buffer();

    auto presented_index = m_impl->drawing_color_buffer_index;
    m_impl->presented_color_buffer_index = presented_index;
    if (m_impl->uses_cpu_painting_surface)
        return;

    // The page drew into the shared image behind Skia's back, so drop any snapshot Skia cached of it.
    auto& presented_color_buffer = m_impl->color_buffers[presented_index];
    presented_color_buffer.painting_surface->notify_content_will_change();

    auto next = next_color_buffer(presented_index);
    auto next_index = next.index;
    auto& next_color_buffer = m_impl->color_buffers[next_index];
    // NB: Without a second color buffer the page keeps drawing into the presented one, which a frame composited
    //     while it draws can catch half drawn.
    if (preserve_drawing_buffer && !supports_copy_texture())
        return;
    if (!next_color_buffer.is_allocated() && !allocate_color_buffer(next_color_buffer))
        return;
#    ifdef USE_DIRECTX
    // What the page draws into the buffer from here on must not get into a 2D canvas that drew the frame before. The
    // GPU does such a drawing within a few milliseconds, unless it has stopped responding.
    static constexpr u32 longest_wait_for_copies_out_ms = 100;
    if (next.is_waited_for && next_color_buffer.mark_behind_copies_out.has_value())
        m_skia_backend_context->direct3d_context().wait_for_work_before(*next_color_buffer.mark_behind_copies_out, longest_wait_for_copies_out_ms);
    next_color_buffer.mark_behind_copies_out = {};
#    endif

    if (preserve_drawing_buffer) {
        glCopySubTextureCHROMIUM(presented_color_buffer.texture, 0, color_buffer_texture_target(), next_color_buffer.texture, 0,
            0, 0, 0, 0, m_size.width(), m_size.height(), GL_FALSE, GL_FALSE, GL_FALSE);
    }
    attach_color_buffer_to_default_framebuffer(next_color_buffer);
    m_impl->drawing_color_buffer_index = next_index;
#endif
}

#ifdef ENABLE_WEBGL
// The buffer after the presented one, unless the window server still reads it, a frame on its way there holds it, or
// the GPU has yet to draw it into a 2D canvas. Then the other usual buffer, and when that one is busy too, the spare.
NextColorBuffer OpenGLContext::next_color_buffer(size_t presented_index) const
{
    auto& color_buffers = m_impl->color_buffers;
    Array<ColorBufferUse, Impl::usual_color_buffer_count + 1> uses {};
    for (size_t index = 0; index < color_buffers.size(); ++index) {
#    if defined(AK_OS_MACOS) || defined(USE_DIRECTX)
        auto const& presentable_surface = color_buffers[index].presentable_surface;
        uses[index].is_shown = presentable_surface && presentable_surface->is_busy();
#    endif
#    ifdef USE_DIRECTX
        auto const& mark = color_buffers[index].mark_behind_copies_out;
        uses[index].is_being_copied_out = mark.has_value() && !m_skia_backend_context->direct3d_context().has_done_work_before(*mark);
#    endif
    }
    return next_color_buffer_after(presented_index, uses, color_buffers[Impl::usual_color_buffer_count].is_allocated());
}

bool OpenGLContext::allocate_color_buffer(ColorBuffer& color_buffer)
{
    return allocate_shared_color_buffer(color_buffer, m_size, Gfx::PaintingSurface::Origin::BottomLeft, m_drawing_buffer_options.alpha);
}

// FIXME: Only Direct3D makes a buffer without alpha. With IOSurface and with Vulkan, a context that asked for none
//        still gets a buffer whose alpha the page writes and the compositor reads.
bool OpenGLContext::allocate_shared_color_buffer([[maybe_unused]] ColorBuffer& color_buffer, [[maybe_unused]] Gfx::IntSize size, [[maybe_unused]] Gfx::PaintingSurface::Origin origin, [[maybe_unused]] bool has_alpha)
{
#    if defined(AK_OS_MACOS)
    allocate_iosurface_color_buffer(color_buffer, size, origin);
    return true;
#    elif defined(USE_VULKAN_DMABUF_IMAGES)
    return allocate_vkimage_color_buffer(color_buffer, size, origin);
#    elif defined(USE_DIRECTX)
    return allocate_d3d_color_buffer(color_buffer, size, origin, has_alpha);
#    else
    return false;
#    endif
}

void OpenGLContext::attach_color_buffer_to_default_framebuffer(ColorBuffer const& color_buffer)
{
    GLenum framebuffer_target = GL_FRAMEBUFFER;
    GLenum framebuffer_binding = GL_FRAMEBUFFER_BINDING;
    if (m_webgl_version == WebGLVersion::WebGL2) {
        framebuffer_target = GL_DRAW_FRAMEBUFFER;
        framebuffer_binding = GL_DRAW_FRAMEBUFFER_BINDING;
    }
    GLint original_framebuffer;
    glGetIntegerv(framebuffer_binding, &original_framebuffer);

    glBindFramebuffer(framebuffer_target, default_framebuffer());
    glFramebufferTexture2D(framebuffer_target, GL_COLOR_ATTACHMENT0, color_buffer_texture_target(), color_buffer.texture, 0);

    glBindFramebuffer(framebuffer_target, original_framebuffer);
}

bool OpenGLContext::supports_copy_texture()
{
    if (!m_impl->supports_copy_texture.has_value())
        m_impl->supports_copy_texture = extension_list_contains(GL_EXTENSIONS, "GL_CHROMIUM_copy_texture"sv);
    return *m_impl->supports_copy_texture;
}
#endif

// A 2D canvas that draws this canvas draws the presented buffer, and Skia hands that drawing to the GPU without
// waiting for it. Three presents later the page draws into the same buffer again, and a page that draws one canvas
// into many others, as a page does that draws its glass with one WebGL canvas, presents that often within a
// millisecond. So a buffer that a 2D canvas drew is left alone until the GPU has done that drawing.
//
// Answers false where no mark can be set on Skia's queue. The caller then waits for the GPU itself.
bool OpenGLContext::keep_presented_frame_until_copied_out()
{
    // The CPU painting surface is a copy made when presenting, which Skia copies in turn before a present writes it.
    if (m_impl->uses_cpu_painting_surface)
        return true;
#ifdef USE_DIRECTX
    if (!m_impl->presented_color_buffer_index.has_value())
        return true;
    auto mark = m_skia_backend_context->direct3d_context().mark_end_of_queued_work();
    if (!mark.has_value())
        return false;
    m_impl->color_buffers[*m_impl->presented_color_buffer_index].mark_behind_copies_out = mark;
    return true;
#else
    return false;
#endif
}

// WebGL 2 runs on OpenGL ES 3, where this pixel store state is core. WebGL 1 runs on OpenGL ES 2, which only holds it
// while ANGLE has the extension for it enabled.
bool OpenGLContext::is_webgl2_or_has_enabled_extension([[maybe_unused]] StringView extension) const
{
#ifdef ENABLE_WEBGL
    return m_webgl_version == WebGLVersion::WebGL2 || extension_list_contains(GL_EXTENSIONS, extension);
#else
    return false;
#endif
}

bool OpenGLContext::supports_pixel_buffer_objects() const
{
    return is_webgl2_or_has_enabled_extension("GL_NV_pixel_buffer_object"sv);
}

bool OpenGLContext::supports_pack_subimage_parameters() const
{
    return is_webgl2_or_has_enabled_extension("GL_NV_pack_subimage"sv);
}

bool OpenGLContext::can_copy_images_into_textures()
{
#if defined(AK_OS_MACOS) || defined(USE_VULKAN_DMABUF_IMAGES)
    return m_skia_backend_context && !m_impl->uses_cpu_painting_surface && supports_copy_texture();
#else
    // FIXME: Windows shares color buffers too, but ANGLE's Direct3D 11 device may not have run a copy out of the upload
    //        buffer yet when Skia's Direct3D 12 device draws the next upload into it.
    return false;
#endif
}

#ifdef ENABLE_WEBGL
static Optional<GLenum> texture_binding_for_copy_destination(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_2D:
        return GL_TEXTURE_BINDING_2D;
    case GL_TEXTURE_CUBE_MAP_POSITIVE_X:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_X:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_Y:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_Y:
    case GL_TEXTURE_CUBE_MAP_POSITIVE_Z:
    case GL_TEXTURE_CUBE_MAP_NEGATIVE_Z:
        return GL_TEXTURE_BINDING_CUBE_MAP;
    default:
        return {};
    }
}
#endif

bool OpenGLContext::copy_image_into_bound_texture([[maybe_unused]] SkImage const& image, [[maybe_unused]] Gfx::IntSize source_size, [[maybe_unused]] Gfx::IntSize size, [[maybe_unused]] u32 target, [[maybe_unused]] i32 level, [[maybe_unused]] i32 xoffset, [[maybe_unused]] i32 yoffset, [[maybe_unused]] bool flip_y, [[maybe_unused]] bool premultiply_alpha)
{
#ifdef ENABLE_WEBGL
    auto destination_binding = texture_binding_for_copy_destination(target);
    if (!destination_binding.has_value() || size.is_empty() || !can_copy_images_into_textures())
        return false;

    auto& upload_color_buffer = m_impl->upload_color_buffer;
    if (m_impl->upload_color_buffer_size != size) {
        free_color_buffer(upload_color_buffer);
        m_impl->upload_color_buffer_size = {};
        // NB: An upload keeps the alpha of the image that Skia draws for it.
        if (!allocate_shared_color_buffer(upload_color_buffer, size, Gfx::PaintingSurface::Origin::TopLeft, true))
            return false;
        m_impl->upload_color_buffer_size = size;
    }

    auto& canvas = upload_color_buffer.painting_surface->canvas();
    canvas.clear(SK_ColorTRANSPARENT);
    canvas.drawImageRect(&image, SkRect::MakeIWH(source_size.width(), source_size.height()), SkRect::MakeIWH(size.width(), size.height()), Gfx::to_skia_sampling_options(Gfx::ScalingMode::Bilinear), nullptr, SkCanvas::kStrict_SrcRectConstraint);
    m_skia_backend_context->flush_and_submit(*upload_color_buffer.painting_surface);

    eglMakeCurrent(m_impl->display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_impl->context);
    GLint destination_texture = 0;
    glGetIntegerv(destination_binding.value(), &destination_texture);
    glCopySubTextureCHROMIUM(upload_color_buffer.texture, 0, target, destination_texture, level, xoffset, yoffset, 0, 0, size.width(), size.height(), flip_y, premultiply_alpha, GL_FALSE);
    return true;
#else
    return false;
#endif
}

RefPtr<Gfx::PaintingSurface> OpenGLContext::drawing_buffer_surface()
{
    return m_impl->color_buffers[m_impl->drawing_color_buffer_index].painting_surface;
}

RefPtr<Gfx::PaintingSurface> OpenGLContext::presented_surface()
{
    if (!m_impl->presented_color_buffer_index.has_value())
        return nullptr;
    return m_impl->color_buffers[*m_impl->presented_color_buffer_index].painting_surface;
}

RefPtr<PresentableSurface> OpenGLContext::presented_presentable_surface()
{
#if defined(AK_OS_MACOS) || defined(USE_DIRECTX)
    if (!m_impl->presented_color_buffer_index.has_value() || m_impl->uses_cpu_painting_surface)
        return nullptr;
    // When presenting could not move the page onto another buffer, it goes on drawing into the presented one, which
    // the window server would then show half drawn.
    if (*m_impl->presented_color_buffer_index == m_impl->drawing_color_buffer_index)
        return nullptr;
    return m_impl->color_buffers[*m_impl->presented_color_buffer_index].presentable_surface;
#else
    return nullptr;
#endif
}

u32 OpenGLContext::default_renderbuffer() const
{
    return m_impl->depth_buffer;
}

u32 OpenGLContext::default_framebuffer() const
{
    return m_impl->framebuffer;
}

}
