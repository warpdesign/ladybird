/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

// OpenGLContext where there is no OpenGL ES to give WebGL: no ANGLE, so neither its headers nor its libraries (PowerOS,
// for now). No context is ever made, so canvases have no WebGL context, and nothing that needs one is called.

#include <AK/Assertions.h>
#include <Compositor/OpenGLContext.h>
#include <Compositor/SkiaBackendContext.h>

#ifdef ENABLE_WEBGL
#    error "OpenGLContextNone.cpp is for builds without WebGL"
#endif

namespace Compositor {

struct OpenGLContext::Impl { };

OpenGLContext::~OpenGLContext() = default;

void const* OpenGLContext::address_of_function(char const*)
{
    return nullptr;
}

OwnPtr<OpenGLContext> OpenGLContext::create(RefPtr<Gfx::SkiaBackendContext>, WebGLVersion, DrawingBufferOptions)
{
    return {};
}

void OpenGLContext::allocate_painting_surface_if_needed() { VERIFY_NOT_REACHED(); }
void OpenGLContext::make_current() { VERIFY_NOT_REACHED(); }
void OpenGLContext::flush_drawing_buffer() { VERIFY_NOT_REACHED(); }
void OpenGLContext::present_drawing_buffer(bool) { VERIFY_NOT_REACHED(); }
void OpenGLContext::set_size(Gfx::IntSize const&) { VERIFY_NOT_REACHED(); }
RefPtr<Gfx::PaintingSurface> OpenGLContext::drawing_buffer_surface() { VERIFY_NOT_REACHED(); }
RefPtr<Gfx::PaintingSurface> OpenGLContext::presented_surface() { VERIFY_NOT_REACHED(); }
RefPtr<PresentableSurface> OpenGLContext::presented_presentable_surface() { VERIFY_NOT_REACHED(); }
u32 OpenGLContext::default_framebuffer() const { VERIFY_NOT_REACHED(); }
u32 OpenGLContext::default_renderbuffer() const { VERIFY_NOT_REACHED(); }
u32 OpenGLContext::resolve_framebuffer() const { VERIFY_NOT_REACHED(); }
void OpenGLContext::resolve_drawing_buffer() { VERIFY_NOT_REACHED(); }
bool OpenGLContext::supports_pixel_buffer_objects() const { VERIFY_NOT_REACHED(); }
bool OpenGLContext::supports_pack_subimage_parameters() const { VERIFY_NOT_REACHED(); }
bool OpenGLContext::can_copy_images_into_textures() { VERIFY_NOT_REACHED(); }
bool OpenGLContext::copy_image_into_bound_texture(SkImage const&, Gfx::IntSize, Gfx::IntSize, u32, i32, i32, i32, bool, bool) { VERIFY_NOT_REACHED(); }

}
