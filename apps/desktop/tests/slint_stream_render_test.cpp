#include "crossdesk_ui.h"
#include "features/input/pointer_motion.h"
#include "ui/model_update.h"

#include <slint-platform.h>

#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {
// Match the retained software buffer used by the Harmony desktop adapter.
// A full window snapshot would conceal missing damage/redraw notifications.
class TestWindow : public slint::platform::WindowAdapter {
 public:
  slint::platform::SoftwareRenderer software{
      slint::platform::SoftwareRenderer::RepaintBufferType::ReusedBuffer};
  std::vector<slint::Rgb8Pixel> pixels = std::vector<slint::Rgb8Pixel>(1280 * 720);
  bool dirty = true;
  slint::PhysicalSize size() override { return slint::PhysicalSize({1280, 720}); }
  slint::platform::AbstractRenderer& renderer() override { return software; }
  void request_redraw() override { dirty = true; }
  void Render() {
    if (!dirty && !window().has_active_animations()) return;
    dirty = false;
    software.render(pixels, 1280);
  }
};

class TestPlatform : public slint::platform::Platform {
 public:
  TestWindow* adapter = nullptr;
  std::unique_ptr<slint::platform::WindowAdapter> create_window_adapter() override {
    auto result = std::make_unique<TestWindow>();
    adapter = result.get();
    return result;
  }
};

// Feed actual stream and gallery events to the same targeting policy as the
// application, including the extra hover Slint may synthesize on release.
struct PointerProbe {
  using Point = crossdesk::VideoPoint;
  using Kind = slint::PointerEventKind;
  crossdesk::PointerMotion motion;
  Point host{.5f, .5f};
  std::optional<Point> held;
  std::vector<Point> sent;
  int buttons = 0;

  void Input(Kind kind, float x, float y) {
    const auto target = motion.Target({x, y}, kind == Kind::Move, held, host);
    if (!target) return;
    sent.push_back(*target);
    if (kind == Kind::Down) ++buttons;
    if (kind == Kind::Up) --buttons;
    held = buttons ? target : std::nullopt;
  }

  bool Verify(slint::Window& window) {
    using Button = slint::PointerEventButton;
    const slint::LogicalPosition a({770, 400}), b({795, 415});
    window.dispatch_pointer_move_event(a);
    if (sent.empty()) return false;
    sent.clear();
    window.dispatch_pointer_press_event(a, Button::Left);
    window.dispatch_pointer_press_event(a, Button::Right);
    window.dispatch_pointer_move_event(a);
    window.dispatch_pointer_release_event(a, Button::Right);
    window.dispatch_pointer_release_event(a, Button::Left);
    window.dispatch_pointer_move_event(a);
    window.dispatch_pointer_scroll_event(a, 0, 60);
    window.dispatch_pointer_move_event(a);
    if (sent.size() != 5 || buttons != 0) return false;
    for (const auto& point : sent)
      if (point.x != host.x || point.y != host.y) return false;
    window.dispatch_pointer_press_event(a, Button::Left);
    window.dispatch_pointer_move_event(b);
    host = {.1f, .2f};  // Delayed feedback cannot change the drag endpoint.
    window.dispatch_pointer_release_event(b, Button::Left);
    window.dispatch_pointer_move_event(b);
    if (sent.size() != 8 || sent[6].x == sent[5].x || sent[6].x != sent[7].x ||
        sent[6].y != sent[7].y || buttons != 0) return false;
    motion = {};
    window.dispatch_pointer_move_event(b);
    return sent.size() == 9 && sent[8].x == sent[6].x && sent[8].y == sent[6].y;
  }
};
}  // namespace

int main() {
  auto platform = std::make_unique<TestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& adapter = *backend->adapter;
  stream->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  stream->show();
  stream->set_secure_attention_supported(false);
  stream->set_privacy_visible(true);
  auto rows = std::make_shared<slint::VectorModel<crossdesk::ui::NetworkStatsRow>>();
  stream->set_stats_rows(rows);
  std::vector<crossdesk::ui::NetworkStatsRow> stats(4);
  unsigned samples = 0;
  bool stats_visible = false;
  stream->on_toggle_stats([&] { stats_visible = !stats_visible; });
  // Synchronize inside a Slint timer, exactly as GuiApplication does. Updating
  // before update_timers_and_animations would use the previous animation tick.
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, std::chrono::milliseconds(16), [&] {
    stream->set_stats_visible(stats_visible);
    // Keep values changing while the panel animates, as during a live session.
    stats[0].inbound = slint::SharedString(std::to_string(++samples) + " kbps");
    crossdesk::ui::UpdateModelRows(*rows, stats);
  });
  const auto tick = [&] {
    slint::platform::update_timers_and_animations();
    adapter.Render();
  };
  const auto settle = [&](int frames = 12) {
    for (int i = 0; i < frames; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      tick();
    }
  };
  settle();
  const float top = stream->get_video_area_top();
  // The initial control is only the logo. Wait for the toolbar reveal before
  // clicking network status, just as a user does in a new session.
  const slint::LogicalPosition logo({19, top + 19});
  stream->window().dispatch_pointer_move_event(logo);
  stream->window().dispatch_pointer_press_event(logo, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_release_event(logo, slint::PointerEventButton::Left);
  settle(20);
  for (bool dock_right : {false, true}) {
    if (dock_right) {
      stream->invoke_begin_control_drag(5, 20);
      stream->invoke_move_control_drag(1275, 20);
      stream->invoke_end_control_drag();
      settle();
    }
    // With privacy visible and no Windows shortcuts, the toolbar is 344 px.
    // Its logo moves to the trailing edge when docked on the right.
    const int control_x = dock_right ? int(stream->get_video_area_width()) - 344 : 0;
    const slint::LogicalPosition button({float(control_x + (dock_right ? 214 : 250)), top + 19});
    stream->window().dispatch_pointer_move_event(button);
    settle(35); // Include the tooltip that appears before the click.
    for (bool expanded : {true, false, true, false}) {
      stream->window().dispatch_pointer_press_event(button, slint::PointerEventButton::Left);
      stream->window().dispatch_pointer_release_event(button, slint::PointerEventButton::Left);
      settle(); // No pointer movement: animation must finish on its own.
      if (stats_visible != expanded) {
        std::cerr << "Network status button did not toggle the panel; dock_right="
                  << dock_right << '\n';
        return 1;
      }
      if (expanded) {
        // The two endpoint values must repaint without hovering over the mode badge.
        const auto ink = [&](int row) {
          int count = 0;
          const int start = int(top) + 236 + row * 21;
          for (int y = start; y < start + 19; ++y)
            for (int x = control_x + 170; x < control_x + 328; ++x)
              if (adapter.pixels[y * 1280 + x].r < 180) ++count;
          return count;
        };
        const int local_empty = ink(0), remote_empty = ink(1);
        stream->set_stats_local_endpoint("192.0.2.21:59876");
        stream->set_stats_remote_endpoint("[2001:db8:1234:5678:abcd:ef01:2345:6789]:45678");
        stream->set_stats_encryption_known(true);
        stream->set_stats_encryption_enabled(true);
        settle(2);
        if (ink(0) < local_empty + 50 || ink(1) < remote_empty + 50) {
          std::cerr << "IPv4 and IPv6 endpoints must be visible in separate rows\n";
          return 1;
        }
        stream->set_stats_local_endpoint("");
        stream->set_stats_remote_endpoint("");
        stream->set_stats_encryption_known(false);
        stream->set_stats_encryption_enabled(false);
        settle(2);
        if (ink(0) != local_empty || ink(1) != remote_empty) {
          std::cerr << "Stale endpoint text must clear when the path changes\n";
          return 1;
        }
      }
      for (int y : {65, 195, 315}) {
        const auto pixel = adapter.pixels[(int(top) + y) * 1280 + control_x + 4];
        const bool painted = pixel.r >= 240 && pixel.g >= 240 && pixel.b >= 240;
        const bool cleared = pixel.r == 0 && pixel.g == 0 && pixel.b == 0;
        if (expanded ? !painted : !cleared) {
          std::cerr << "Stats must fully " << (expanded ? "expand" : "collapse")
                    << " without pointer movement; dock_right=" << dock_right
                    << ", y=" << y << ", pixel=" << int(pixel.r) << ','
                    << int(pixel.g) << ',' << int(pixel.b) << '\n';
          return 1;
        }
        if (stream->invoke_is_local_control_area(control_x + 4, y) != expanded) {
          std::cerr << "Stats input area must match the rendered panel\n";
          return 1;
        }
      }
    }
  }
  std::cout << "Stream stats retained-buffer rendering passed.\n";

  // A square video in the wide window has black bars on both sides. Draw a
  // synthetic cursor with an off-centre hotspot without moving the local mouse.
  stream->set_has_frame(true);
  stream->set_remote_cursor_active(true);
  stream->set_remote_cursor_shape(0);
  stream->set_mouse_control_enabled(false);
  const auto& cursor = stream->global<crossdesk::ui::RemoteCursor>();
  const float side = stream->get_video_area_height();
  const int left = int((stream->get_video_area_width() - side) / 2);
  const int mid = int(top + side / 2);
  slint::SharedPixelBuffer<slint::Rgba8Pixel> bitmap(12, 10);
  for (auto& pixel : bitmap) pixel = {0x20, 0xe0, 0x60, 255};
  cursor.set_aspect(1);
  cursor.set_bitmap(slint::Image(std::move(bitmap)));
  cursor.set_has_bitmap(true);
  cursor.set_image_width(12 / side);
  cursor.set_image_height(10 / side);
  cursor.set_hotspot_x(7 / side);
  cursor.set_hotspot_y(3 / side);
  cursor.set_host_x(0.5f);
  cursor.set_host_y(0.5f);
  cursor.set_follow(true);
  settle(2);
  const auto green = [&](int x, int y) {
    const auto pixel = adapter.pixels.at(y * 1280 + x);
    return pixel.r == 0x20 && pixel.g == 0xe0 && pixel.b == 0x60;
  };
  if (!green(634, mid - 2) || !green(643, mid + 5) || green(631, mid) || green(646, mid)) {
    std::cerr << "Remote bitmap colour, placement or hotspot is incorrect\n";
    return 1;
  }
  cursor.set_host_x(0);
  settle(2);
  if (!green(left + 2, mid) || green(left - 2, mid) || green(640, mid)) {
    std::cerr << "Cursor must clear the previous frame and clip at the video edge\n";
    return 1;
  }
  stream->set_remote_cursor_shape(1);
  settle(2);
  if (green(left + 2, mid)) {
    std::cerr << "A hidden cursor left a stale bitmap on the video\n";
    return 1;
  }
  stream->set_remote_cursor_shape(0);
  cursor.set_host_x(0.5f);
  cursor.set_follow(false);
  settle(2);
  if (green(640, mid)) {
    std::cerr << "A missing host position cannot leave a cursor in view-only mode\n";
    return 1;
  }
  std::cout << "Remote cursor pixels, hotspot, clipping and redraw passed.\n";

  PointerProbe input;
  const auto pointer = [&](auto, auto kind, float x, float y) { input.Input(kind, x, y); };
  const auto wheel = [&](float, float, float x, float y) {
    const auto target = input.motion.Target({x, y}, false, input.held, input.host);
    if (target) input.sent.push_back(*target);
  };
  stream->set_mouse_control_enabled(true);
  stream->on_pointer_input(pointer);
  stream->on_scroll_input(wheel);
  cursor.set_follow(true);
  settle(2);
  if (!input.Verify(stream->window())) {
    std::cerr << "Stream click, wheel or drag replayed a stale position\n";
    return 1;
  }
  // Press through the banner and clear it while a key and button are held.
  int keys = 0;
  stream->on_key_input([&](auto, bool, bool, bool, bool, bool) { ++keys; });
  stream->set_service_warning("Remote Windows service unavailable");
  settle(2);
  const slint::LogicalPosition banner({640, top + 25});
  stream->window().dispatch_pointer_move_event(banner);
  stream->window().dispatch_pointer_press_event(banner, slint::PointerEventButton::Left);
  stream->window().dispatch_key_press_event("a");
  if (stream->get_local_input_active() || stream->invoke_is_local_control_area(640, 25) ||
      input.buttons != 1 || keys != 1) {
    std::cerr << "Service warning intercepted remote input\n";
    return 1;
  }
  stream->set_service_warning("");
  settle(2);
  stream->window().dispatch_key_release_event("a");
  stream->window().dispatch_pointer_release_event(banner, slint::PointerEventButton::Left);
  if (input.buttons != 0 || keys != 2) {
    std::cerr << "Service warning interrupted a held key or drag\n";
    return 1;
  }
  sync.stop();
  stream->hide();
  input = {};
  auto wall = crossdesk::ui::MainWindow::create();
  wall->window().dispatch_resize_event(slint::LogicalSize({1280, 720}));
  crossdesk::ui::GalleryTile tile{};
  tile.id = "test";
  tile.online = tile.connected = tile.has_frame = true;
  wall->set_gallery_mode(true);
  wall->set_gallery_focused(tile);
  wall->set_gallery_controlling(true);
  wall->on_gallery_pointer(pointer);
  wall->on_gallery_scroll(wheel);
  wall->show();
  backend->adapter->Render();
  if (!input.Verify(wall->window())) {
    std::cerr << "Gallery click, wheel or drag replayed a stale position\n";
    return 1;
  }
  std::cout << "Stream and gallery stationary clicks, chords, wheel, drag and reset passed.\n";
}
