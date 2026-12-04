// Offscreen software GL exercises the production upload and shader paths.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include "cpu_bgra_frame.h"
#include "cpu_p010_frame.h"
#include "platform/common/gui/opengl_video_renderer.h"
#include <iostream>
#include <stdexcept>

namespace {
int hdr_cpu_reads = 0;
void Check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
class Context {
 public:
  Context() {
    auto get_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    Check(get_display, "EGL platform display unavailable");
    display = get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    Check(display != EGL_NO_DISPLAY && eglInitialize(display, nullptr, nullptr), "EGL initialize");
    Check(eglBindAPI(EGL_OPENGL_API), "EGL OpenGL API");
    const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
        EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config{}; EGLint count = 0;
    Check(eglChooseConfig(display, attributes, &config, 1, &count) && count == 1, "EGL config");
    const EGLint size[] = {EGL_WIDTH, 128, EGL_HEIGHT, 64, EGL_NONE};
    surface = eglCreatePbufferSurface(display, config, size);
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, nullptr);
    Check(surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
          eglMakeCurrent(display, surface, surface, context), "EGL current context");
  }
  ~Context() {
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context); eglDestroySurface(display, surface); eglTerminate(display);
  }
 private:
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLSurface surface = EGL_NO_SURFACE;
  EGLContext context = EGL_NO_CONTEXT;
};
}
int main() {
  try {
    Context context;
    crossdesk::OpenGlVideoRenderer renderer;
    Check(renderer.Setup(), "production GL setup");
    renderer.SetSelectedStream("test");
    using Result = crossdesk::VideoRenderer::SubmitResult;
    for (int round = 0; round < 4; ++round) {
      auto* frame = minirtc::CpuBgraFrame::Create(128, 64);
      Check(frame, "BGRA allocation");
      for (int y = 0; y < 64; ++y) for (int x = 0; x < 128; ++x) {
        auto* p = frame->Pixels() + (y * 128 + x) * 4;
        p[0] = (x % 2) ? 255 : 0; p[1] = y < 32 ? 0 : 255;
        p[2] = (x % 2) ? 0 : 255; p[3] = 255;
      }
      Check(renderer.SubmitNativeFrame("test", *frame->Descriptor()) == Result::submitted, "RGB submission");
      frame->Release();
      Check(renderer.RenderLatest("test", 128, 64, 0, 0).result ==
            crossdesk::VideoRenderer::RenderResult::rendered, "RGB rendering");
      uint8_t pixels[128 * 64 * 4]{};
      glReadPixels(0, 0, 128, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      for (int y : {10, 50}) for (int x = 10; x < 118; ++x) {
        const auto* p = pixels + ((63 - y) * 128 + x) * 4;
        Check(p[(x % 2) ? 2 : 0] > 245 && p[(x % 2) ? 0 : 2] < 10 &&
              (y < 32 ? p[1] < 10 : p[1] > 245), "RGB channel order, orientation or fine chroma changed");
      }
      // Equal dimensions exercise texture format reset when going back to NV12.
      std::vector<uint8_t> nv12(128 * 64 * 3 / 2, 128);
      std::fill(nv12.begin(), nv12.begin() + 128 * 64, 235);
      Check(renderer.SubmitNv12("test", nv12.data(), nv12.size(), 128, 64) == Result::submitted, "NV12 submission");
      renderer.RenderLatest("test", 128, 64, 0, 0);
      glReadPixels(64, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
      Check(pixels[0] > 245 && pixels[1] > 245 && pixels[2] > 245, "RGB to NV12 texture switch lost neutral white");
      Check(glGetError() == GL_NO_ERROR, "GL error during format switch");
    }
    auto* hdr = minirtc::CpuP010Frame::Create(128, 64);
    Check(hdr, "HDR frame allocation");
    std::fill_n(hdr->Pixels(), 128 * 64, uint16_t(501 << 6));
    std::fill_n(hdr->Pixels() + 128 * 64, 128 * 32, uint16_t(512 << 6));
    auto counted = *hdr->Descriptor();
    counted.copy_to_nv12 = [](void* owner, uint8_t* output, size_t size) {
      ++hdr_cpu_reads;
      const auto* frame = static_cast<minirtc::CpuP010Frame*>(owner)->Descriptor();
      return frame->copy_to_nv12(owner, output, size);
    };
    Check(renderer.SubmitNativeFrame("test", counted) == Result::submitted, "HDR queue submission");
    hdr->Release();
    Check(renderer.LatestNativeFrame("test").Get()->type == MiniRtcNativeVideoFrameCpuP010, "HDR queue lost bit depth");
    auto outcome = renderer.RenderLatest("test", 128, 64, 0, 0, true);
    Check(outcome.result == crossdesk::VideoRenderer::RenderResult::rendered &&
          renderer.CurrentHdrPresentation().frame.Get()->payload.cpu_p010.pixels[0] == (501 << 6),
          "HDR compositor frame changed");
    uint8_t sample[4]{};
    glReadPixels(64, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, sample);
    Check(sample[0] == 0 && sample[3] == 0, "HDR UI underlay must be transparent");
    const auto sequence = outcome.sequence;
    // Moving the same window onto SDR must redisplay even without a new frame.
    outcome = renderer.RenderLatest("test", 128, 64, 0, 0, false);
    glReadPixels(64, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, sample);
    Check(outcome.sequence == sequence && sample[0] > 100 && sample[0] < 255 &&
          sample[0] == sample[1] && sample[1] == sample[2] && sample[3] == 255 &&
          !renderer.CurrentHdrPresentation().frame, "HDR to SDR fallback lost image or changed neutral color");
    renderer.RenderLatest("test", 128, 64, 0, 0, true);
    Check(renderer.CurrentHdrPresentation().sequence == sequence, "SDR to HDR restore required an extra network frame");
    // Production P010 upload uses GPU tone mapping, with no full-resolution
    // CPU conversion. Exercise HDR -> SDR redraw and padded UV row pitches.
    Check(hdr_cpu_reads == 0, "HDR display fell back to CPU tone mapping");
    for (unsigned padding : {0U, 2U, 8U}) {
      constexpr unsigned w = 128, h = 64;
      const unsigned stride = w * 2 + padding;
      std::vector<float> colors(w * h * 4, 1);
      for (unsigned y = 0; y < h; ++y) for (unsigned x = 0; x < w; ++x) {
        auto* rgb = &colors[(y * w + x) * 4];
        const float nits = float(x / 16) * 200;
        rgb[0] = nits / 80; rgb[1] = y < h / 2 ? nits / 80 : 0;
        rgb[2] = y < h / 2 ? nits / 80 : nits / 160;
      }
      std::vector<uint16_t> padded(size_t(stride / 2) * h * 3 / 2, 0xffff);
      auto* uv = padded.data() + size_t(stride / 2) * h;
      Check(minirtc::hdr::ScRgbToP010(colors.data(), w * 4, padded.data(), uv, stride, w, h), "HDR sample pattern");
      auto* lifetime = minirtc::CpuP010Frame::Create(w, h);
      auto input = *lifetime->Descriptor(); input.payload.cpu_p010.pixels = padded.data(); input.payload.cpu_p010.stride = stride;
      input.copy_to_nv12 = counted.copy_to_nv12;
      Check(renderer.SubmitNativeFrame("test", input) == Result::submitted, "Padded HDR submission");
      lifetime->Release();
      std::vector<uint8_t> expected(w * h * 4), actual(w * h * 4);
      Check(minirtc::hdr::P010ToSdrBgra(padded.data(), uv, stride, expected.data(), w * 4, w, h), "HDR tone map reference");
      renderer.RenderLatest("test", w, h, 0, 0, false);
      glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
      for (unsigned y : {12U, 50U}) for (unsigned x = 8; x < w; x += 16) {
        const auto* pixel = actual.data() + ((h - 1 - y) * w + x) * 4;
        const auto* reference = expected.data() + (y * w + x) * 4;
        for (unsigned c = 0; c < 3; ++c)
          Check(std::abs(int(pixel[c]) - int(reference[2 - c])) <= 2, "GPU HDR tone mapping differs from luminance/gamut reference");
      }
      renderer.RenderLatest("test", 64, 32, 0, 0, false);
      Check(hdr_cpu_reads == 0 && glGetError() == GL_NO_ERROR, "HDR scaling used CPU conversion or failed upload");
      // Retire the synthetic padded descriptor before its local storage dies.
      std::vector<uint8_t> nv12(w * h * 3 / 2, 128);
      std::fill_n(nv12.data(), w * h, 235);
      renderer.SubmitNv12("test", nv12.data(), nv12.size(), w, h);
      renderer.RenderLatest("test", w, h, 0, 0, false);
      glReadPixels(64, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, sample);
      Check(sample[0] > 245 && sample[1] > 245 && sample[2] > 245, "P010 to NV12 reused a 16-bit texture format");
    }
    renderer.Teardown();
    std::cout << "OpenGL full-color pixels, RGB/NV12 switching and HDR transparent/GPU SDR tone mapping passed\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
