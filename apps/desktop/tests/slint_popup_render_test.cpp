#include "crossdesk_ui.h"
#include "slint_render_test_platform.h"
#include "ui/model_update.h"
#include "ui/ui_localization.h"

#include <algorithm>
#include <iostream>
#include <fstream>
#include <cstdlib>
#include <string>

using namespace std::chrono_literals;

namespace {
bool Check(bool value, const char* message) {
  if (!value) std::cerr << message << '\n';
  return value;
}

auto CreateMainWindow() {
  auto main = crossdesk::ui::MainWindow::create();
  // Text and language options now come from the application. Load them before
  // measuring or clicking layouts whose geometry depends on their labels.
  crossdesk::ui_localization::ApplyMainWindowStrings(main, 0);
  main->set_language_index(0);
  return main;
}

bool VerifyStreamPopups(RenderTestPlatform& platform) {
  auto stream = crossdesk::ui::StreamWindow::create();
  auto& screen = *platform.adapter;
  stream->window().set_size(slint::LogicalSize({1280, 720}));
  stream->set_video_settings_enabled(true);
  // Exercise the Windows toolbar, including shortcuts and privacy controls.
  stream->set_secure_attention_supported(true);
  stream->set_privacy_visible(true);
  stream->show();
  const int top = int(stream->get_video_area_top());
  auto displays = std::make_shared<slint::VectorModel<slint::SharedString>>();
  auto transfers = std::make_shared<slint::VectorModel<crossdesk::ui::FileTransferEntry>>();
  stream->set_displays(displays);
  stream->set_file_transfers(transfers);
  bool file_visible = false;
  unsigned ticks = 0;
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    // Match the live session's model synchronization, including long clicks.
    crossdesk::ui::UpdateModelRows(*displays,
        std::vector<slint::SharedString>{"Display 1", "Display 2", "Display 3"});
    crossdesk::ui::FileTransferEntry entry{};
    entry.name = "test.txt"; entry.progress = (++ticks % 100) / 100.f;
    crossdesk::ui::UpdateModelRows(*transfers, std::vector(8, entry));
    stream->set_file_transfer_visible(file_visible);
  });
  int remote_presses = 0, remote_releases = 0, remote_scrolls = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++remote_presses;
    if (kind == slint::PointerEventKind::Up) ++remote_releases;
  });
  stream->on_scroll_input([&](float, float, float, float) { ++remote_scrolls; });
  int selected_display = -1;
  stream->on_switch_display([&](int index) { selected_display = index; });
  std::string shortcut;
  stream->on_send_shortcut([&](slint::SharedString text) { shortcut = text; });
  int video_changes = 0;
  stream->on_change_video_settings([&](int quality, int rate, int policy) {
    stream->set_video_quality_index(quality);
    stream->set_frame_rate_index(rate);
    stream->set_adaptation_policy_index(policy);
    ++video_changes;
  });
  stream->on_select_file([&] { file_visible = true; });
  bool close_synchronously = false;
  stream->on_close_file_transfer([&] {
    // The real application hides this on its next synchronization tick.
    file_visible = false;
    if (close_synchronously) stream->set_file_transfer_visible(false);
  });
  screen.Settle();
  // New sessions start with only the logo. Reveal the toolbar through its
  // normal gesture before testing the buttons to the right of the logo.
  screen.Click(19, top + 19);
  constexpr int display_x = 43, shortcut_x = 75, file_x = 203, video_x = 235;
  for (int repeat = 0; repeat < 2; ++repeat) {
    screen.Click(display_x + 14, top + 19);
    if (!Check(screen.Light(display_x + 5, top + 128), "Display menu must fully open without pointer movement")) return false;
    screen.Click(display_x + 53, top + 94, 4);
    if (!Check(selected_display == 1 && screen.Black(display_x + 5, top + 128),
               "Display selection must survive live refresh and close the menu")) return false;
    screen.Click(shortcut_x + 14, top + 19);
    if (!Check(screen.Light(shortcut_x + 5, top + 102), "Shortcut menu must open without pointer movement")) return false;
    screen.Click(shortcut_x + 31, top + 94, 4);
    if (!Check(shortcut == "Win+L" && screen.Black(shortcut_x + 5, top + 102),
               "Shortcut selection must close the menu immediately")) return false;
    screen.Click(video_x + 14, top + 19);
    if (!Check(stream->get_video_menu_open() && screen.Light(video_x + 4, top + 210),
               "Video settings menu must fully open without pointer movement")) return false;
    screen.Click(video_x + 41, top + 80, 4);
    screen.Click(900, top + 300);
    if (!Check(!stream->get_video_menu_open() && video_changes == repeat + 1,
               "Video selection and outside dismissal must respond immediately")) return false;
  }
  int level = 100, remembered = 100, toggles = 0, audio_changes = 0;
  const auto publish_volume = [&](int percent) {
    level = percent;
    if (level > 0) remembered = level;
    stream->set_audio_enabled(level > 0);
    stream->set_audio_volume(level);
  };
  stream->on_change_audio_volume([&](int percent) { ++audio_changes; publish_volume(percent); });
  stream->on_toggle_audio([&] { ++toggles; publish_volume(level ? 0 : remembered); });
  int remote_keys = 0;
  stream->on_key_input([&](auto, bool, bool, bool, bool, bool) { ++remote_keys; });
  constexpr int audio_x = 171, popup_x = audio_x + 15 - 156;
  const int center_y = top + 65;
  screen.Click(audio_x + 15, top + 19);
  if (!Check(stream->get_local_input_active() && stream->invoke_is_local_control_area(popup_x + 10, 65)
             && screen.Light(popup_x + 4, center_y) && !toggles && !audio_changes,
             "Opening the volume panel must leave playback unchanged")) return false;
  const slint::LogicalPosition middle({popup_x + 150.f, float(center_y)});
  const slint::LogicalPosition left({popup_x + 41.f, float(center_y)});
  const slint::LogicalPosition right({popup_x + 259.f, float(center_y)});
  screen.Click(popup_x + 150, center_y);
  if (!Check(level >= 49 && level <= 51 && audio_changes > 0,
             "A track click must set the session volume to the chosen level")) return false;
  const int half = level;
  screen.Click(popup_x + 20, center_y);
  if (!Check(!level && !stream->get_audio_enabled(), "Mute must show zero")) return false;
  screen.Click(popup_x + 20, center_y);
  if (!Check(level == half && toggles == 2, "Unmuting must restore the last audible volume")) return false;
  stream->window().dispatch_pointer_press_event(middle, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_move_event(left);
  screen.Settle(2);
  if (!Check(!level && !stream->get_audio_enabled(), "Dragging down to zero must mute immediately")) return false;
  stream->window().dispatch_pointer_move_event(right);
  screen.Settle(2);
  if (!Check(level == 100 && stream->get_audio_enabled(), "Dragging up must restore playback before release")) return false;
  stream->window().dispatch_pointer_release_event(right, slint::PointerEventButton::Left);
  stream->window().dispatch_pointer_scroll_event(middle, 0, -60);
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!stream->get_local_input_active() && screen.Black(popup_x + 4, center_y) && !remote_keys,
             "Escape must dismiss the volume panel locally")) return false;
  screen.Click(audio_x + 15, top + 19);
  screen.Click(900, top + 300);
  if (!Check(!stream->get_local_input_active() && !remote_presses && !remote_releases && !remote_scrolls,
             "Volume drags, scrolling and dismissal must stay local")) return false;
  // The mode chooser must release the local menu before capture can start.
  int mode = -1, selections = 0, synthetic_moves = 0;
  stream->on_pointer_input([&](auto, auto kind, float, float) {
    if (kind == slint::PointerEventKind::Down) ++remote_presses;
    if (kind == slint::PointerEventKind::Up) ++remote_releases;
    if (kind == slint::PointerEventKind::Move) ++synthetic_moves;
  });
  stream->on_choose_cursor_mode([&](int selected) {
    ++selections;
    if (!stream->get_local_input_active()) mode = selected;
  });
  screen.Click(video_x + 14, top + 19);
  screen.Click(video_x + 224, top + 294);
  if (!Check(mode == -1 && stream->get_video_menu_open(),
             "Game mouse must stay disabled without relative input support")) return false;
  stream->set_game_mouse_supported(true);
  for (int expected : {3, 0, 1, 2}) {
    if (!stream->get_video_menu_open()) screen.Click(video_x + 14, top + 19);
    const auto before = selections;
    synthetic_moves = 0;
    screen.Click(video_x + (expected % 2 ? 224 : 75), top + (expected >= 2 ? 294 : 263));
    if (!Check(mode == expected && selections == before + 1 && !synthetic_moves && !stream->get_video_menu_open(),
               "Each mouse mode must close the settings panel and activate exactly once")) {
      std::cerr << "Expected mode " << expected << ", got " << mode << '\n';
      return false;
    }
  }
  int multi_opened = 0;
  stream->on_open_display_windows([&] { ++multi_opened; });
  stream->set_multiple_displays_supported(true);
  screen.Click(display_x + 14, top + 19);
  screen.Click(display_x + 85, top + 160);
  if (!Check(multi_opened == 1 && selected_display == 1,
             "Independent windows action must not switch the primary display")) return false;
  stream->set_multiple_displays_supported(false);
  screen.Click(display_x + 14, top + 19);
  if (!Check(screen.Black(display_x + 5, top + 170),
             "Legacy hosts must not show independent display action")) return false;
  screen.Click(display_x + 14, top + 19);
  stream->set_display_switch_enabled(false);
  screen.Click(display_x + 14, top + 19);
  if (!Check(screen.Black(display_x + 5, top + 128) && multi_opened == 1,
             "Fixed display window must not change the primary screen")) return false;
  stream->set_display_switch_enabled(true);
  if (!Check(remote_presses == 0 && remote_releases == 0 && remote_scrolls == 0,
             "Menu gestures must not be forwarded to the peer")) return false;
  screen.Click(file_x + 14, top + 19);
  const int panel_y = top + int(stream->get_video_area_height()) - 210;
  if (!Check(file_visible && screen.Light(20, panel_y + 25),
             "File progress must appear without pointer movement")) return false;
  // Header/padding is outside the list's own input handler.
  screen.Click(25, panel_y + 20, 4);
  stream->window().dispatch_pointer_scroll_event(
      slint::LogicalPosition({25, float(panel_y + 20)}), 0, -60);
  screen.Settle();
  if (!Check(remote_presses == 0 && remote_releases == 0 && remote_scrolls == 0,
             "File progress header and padding must consume input locally")) return false;
  const slint::LogicalPosition panel_point({25, float(panel_y + 20)});
  const slint::LogicalPosition outside({900, float(top + 300)});
  stream->window().dispatch_pointer_press_event(panel_point, slint::PointerEventButton::Left);
  screen.Settle(4);
  stream->window().dispatch_pointer_move_event(outside);
  stream->window().dispatch_pointer_release_event(outside, slint::PointerEventButton::Left);
  screen.Settle();
  if (!Check(remote_presses == 0 && remote_releases == 0,
             "Dragging out of the file panel must not release a button on the peer")) return false;
  screen.Click(430, panel_y + 16, 4);
  if (!Check(!file_visible && screen.Black(20, panel_y + 25),
             "File progress close must clear its pixels without pointer movement")) return false;
  if (!Check(remote_presses == 0 && remote_releases == 0,
             "Closing file progress must not send an orphan pointer release")) return false;
  close_synchronously = true;
  screen.Click(file_x + 14, top + 19);
  screen.Click(430, panel_y + 16, 4);
  if (!Check(!file_visible && screen.Black(20, panel_y + 25) && remote_releases == 0,
             "Synchronous file panel dismissal must consume its closing release")) return false;
  screen.Click(900, top + 300);
  return Check(remote_presses == 1 && remote_releases == 1,
               "Closing local menus must restore remote input");
}

bool VerifyWorkbenchPopups(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  const float width = main->get_minimum_window_width();
  const float height = main->get_minimum_window_height();
  main->window().set_size(slint::LogicalSize({width, height}));
  main->show();
  auto groups = std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"All", "Ungrouped", "Lab"});
  main->set_recent_groups(groups);
  int selected_group = -1;
  main->on_recent_group_selected([&](int index) { selected_group = index; });
  screen.Settle();
  const auto filter_closed = screen.Region(width - 170, 302, 140, 70);
  screen.Click(width - 90, 276);
  if (!Check(screen.Region(width - 170, 302, 140, 70) != filter_closed,
             "Group filter must reveal its contents while the pointer stays on the trigger")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(screen.Region(width - 170, 302, 140, 70) == filter_closed,
             "Escape must dismiss the group filter")) return false;
  screen.Click(width - 90, 276);
  screen.Click(width - 90, 371, 4);
  if (!Check(selected_group == 2 && main->get_recent_group_index() == 2,
             "Group selection must survive a held click")) return false;
  screen.Click(width - 38, 20);
  screen.Click(width - 78, 56, 4);
  if (!Check(main->get_settings_open(), "Application menu must open settings on click")) return false;
  const float settings_y = (height - 446) / 2;
  // The workbench now has five sections; the old two-tab coordinates hit
  // Access security instead of the Gallery tab even on the baseline UI.
  screen.Click(width / 2 - 98, settings_y + 76, 4);
  if (!Check(main->get_settings_tab() == 1, "Settings tabs must switch without pointer movement")) return false;
  screen.Click(width / 2 - 197, settings_y + 76, 4);
  if (!Check(main->get_settings_tab() == 0, "Settings tabs must switch back immediately")) return false;
  // The first row uses the same CompactComboBox as codec/capture settings.
  const int combo_x = int(width / 2 + 100);
  const int combo_y = int(settings_y + 150);
  const int popup_y = int(settings_y + 164);
  const auto combo_closed = screen.Region(combo_x - 35, popup_y + 2, 60, 60);
  screen.Click(combo_x, combo_y);
  if (!Check(screen.Region(combo_x - 35, popup_y + 2, 60, 60) != combo_closed,
             "Settings dropdown must animate open without pointer movement")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(screen.Region(combo_x - 35, popup_y + 2, 60, 60) == combo_closed,
             "Escape must dismiss the settings dropdown")) return false;
  screen.Click(combo_x, combo_y);
  screen.Click(combo_x, popup_y + 34, 4);
  if (!Check(main->get_language_index() == 1, "Settings dropdown must apply a selected row")) return false;
  // A session starting while a codec menu is open disables the setting.
  // Existing popup rows must not remain actionable after that transition.
  const int codec_y = int(settings_y + 224);
  screen.Click(combo_x, codec_y);
  main->set_settings_session_active(true);
  screen.Settle();
  screen.Click(combo_x, codec_y + 48, 4);
  if (!Check(main->get_codec_index() == 0,
             "A disabled codec dropdown must close and reject its stale options")) return false;
  main->set_settings_session_active(false);
  screen.Click(width / 2 + 106, settings_y + 412);
  if (!Check(!main->get_settings_open(), "Settings Cancel must close the dialog immediately")) return false;
  screen.Click(width - 38, 20);
  screen.Click(width - 78, 86, 4);
  if (!Check(main->get_messages_open(), "Messages must open directly from the application menu")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_messages_open(), "Escape must dismiss Messages")) return false;
  screen.Click(width - 38, 20);
  screen.Click(width - 78, 132, 4);
  if (!Check(main->get_about_open(), "About must open directly from the application menu")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_about_open(), "Escape must dismiss About");
}

bool VerifyAutostartSettings(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  using Status = crossdesk::ui::AutostartStatus;
  const float width = main->get_minimum_window_width();
  const float height = main->get_minimum_window_height();
  main->window().set_size(slint::LogicalSize({width, height}));
  main->set_autostart_system_managed(true);
  main->set_autostart_enabled(true); // Stale app preference must not label system state.
  main->set_autostart_status(Status::Disabled);
  int refreshes = 0;
  main->on_refresh_autostart_status([&] { ++refreshes; });
  main->show(); main->set_settings_open(true); screen.Settle();
  if (!Check(refreshes == 1, "Opening managed autostart settings must query the system")) return false;
  const float top = (height - 446) / 2;
  main->window().dispatch_pointer_scroll_event(slint::LogicalPosition({width / 2, top + 260}), 0, -1200);
  screen.Settle();
  const float toggle_x = width / 2 + 218, toggle_y = top + 322;
  const auto toggle_pixels = [&] {
    // Compare both thumb positions and the track. The antialiased outer
    // corners can differ between a partial repaint and a full dialog redraw.
    return screen.Region(int(toggle_x - 14), int(toggle_y - 6), 28, 12);
  };
  const auto save_snapshot = [&](const std::string& suffix) {
    if (const char* snapshot = std::getenv("CROSSDESK_AUTOSTART_UI_SNAPSHOT")) {
      std::ofstream out(std::string(snapshot) + suffix, std::ios::binary);
      out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
      for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
    }
  };
  const auto disabled = toggle_pixels();
  save_snapshot(".settings.ppm");
  if (!Check(screen.Light(toggle_x - 8, toggle_y) && !screen.Light(toggle_x + 8, toggle_y),
             "The disabled system switch must show its thumb on the left")) return false;
  main->set_autostart_status(Status::Enabled); screen.Settle();
  const auto enabled = toggle_pixels();
  save_snapshot(".enabled.ppm");
  if (!Check(enabled != disabled && !screen.Light(toggle_x - 8, toggle_y) && screen.Light(toggle_x + 8, toggle_y),
             "The autostart switch must reflect system changes while settings stay open")) return false;
  main->set_autostart_status(Status::Disabled); screen.Settle();
  screen.Click(toggle_x, toggle_y);
  if (!Check(main->get_autostart_guide_open() && main->get_autostart_status() == Status::Disabled &&
                 main->get_autostart_enabled(),
             "Clicking the disabled system switch opens guidance without changing state or preference")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(toggle_pixels() == disabled, "The system switch must not flip when guidance closes")) return false;
  screen.Click(toggle_x, toggle_y);
  // Both actions stay below the scrollable instructions at minimum size.
  const auto button_y = [&]() {
    const int x = int(width / 2 + 120), y = int(height / 2 + 158);
    const auto p = screen.pixels.at(y * screen.extent.width + x);
    return p.b > 180 && p.r < 90 && p.g > 80 && p.g < 160 ? y : -1;
  };
  int refresh_y = button_y();
  if (!Check(refresh_y > 0, "Autostart guide buttons must fit inside the minimum window")) return false;
  save_snapshot("");
  screen.Click(width / 2 - 145, refresh_y);
  if (!Check(refreshes == 2, "Autostart guide Refresh must query the actual system")) return false;
  main->set_autostart_status(Status::Checking); screen.Settle();
  screen.Click(width / 2 - 145, button_y());
  if (!Check(refreshes == 2, "Refresh is disabled while the system query is pending")) return false;
  for (const auto status : {Status::Failed, Status::Unsupported, Status::Enabled}) {
    main->set_autostart_status(status); screen.Settle();
    if (!Check(button_y() > 0, "Error and unsupported states must remain readable and dismissible")) return false;
  }
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_autostart_guide_open() && main->get_settings_open(),
             "Escape closes the guide without cancelling other settings")) return false;
  save_snapshot(".after-guide.ppm");
  if (!Check(toggle_pixels() == enabled, "The switch must still follow system state after opening guidance")) return false;
  screen.Click(toggle_x, toggle_y);
  if (!Check(main->get_autostart_guide_open() && main->get_autostart_status() == Status::Enabled,
             "Clicking the enabled system switch must also open guidance without changing state")) return false;
  screen.Click(width / 2 + 160, button_y());
  if (!Check(!main->get_autostart_guide_open(), "The guide confirmation must close immediately")) return false;
  if (!Check(toggle_pixels() == enabled, "Dismissing guidance must keep the system switch enabled")) return false;
  main->set_autostart_guide_open(true); main->set_settings_open(false); screen.Settle();
  if (!Check(!main->get_autostart_guide_open(), "Closing settings must also dismiss its guide")) return false;
  main->set_autostart_system_managed(false);
  main->set_settings_open(true); screen.Settle();
  main->window().dispatch_pointer_scroll_event(slint::LogicalPosition({width / 2, top + 260}), 0, -1200);
  screen.Settle();
  screen.Click(toggle_x, toggle_y);
  return Check(refreshes == 2 && !main->get_autostart_enabled() && !main->get_autostart_guide_open(),
               "Other platforms toggle their autostart preference directly without querying Harmony or opening guidance");
}

bool VerifyGalleryPopups(RenderTestPlatform& platform) {
  auto wall = CreateMainWindow();
  auto& screen = *platform.adapter;
  wall->set_gallery_mode(true);
  wall->window().set_size(slint::LogicalSize({900, 600}));
  wall->set_gallery_count(8);
  wall->set_gallery_connected(8);
  wall->set_gallery_groups(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"All", "Lab"}));
  bool direct = false;
  auto network = std::make_shared<slint::VectorModel<crossdesk::ui::GalleryNetworkDevice>>();
  wall->set_gallery_network_devices(network);
  wall->show();
  unsigned ticks = 0;
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    crossdesk::ui::GalleryNetworkDevice row{};
    row.id = "123456789"; row.name = "Test device";
    if (direct) {
      row.local_endpoint = "192.0.2.20:12345";
      row.remote_endpoint = "[2001:db8::21]:23456";
    }
    row.inbound = slint::SharedString(std::to_string(++ticks) + " kbps");
    crossdesk::ui::UpdateModelRows(*network, std::vector(8, row));
  });
  screen.Settle();
  const auto baseline = screen.Region(75, 100, 740, 400);
  for (int repeat = 0; repeat < 2; ++repeat) {
    screen.Click(160, 578);
    if (!Check(wall->get_gallery_network_open() && screen.Region(75, 100, 740, 400) != baseline,
               "DeskHub network dialog must paint immediately during live refresh")) return false;
    const auto local = screen.Region(94, 176, 340, 20);
    const auto remote = screen.Region(455, 176, 340, 20);
    direct = !direct;
    screen.Settle(3);
    if (!Check(screen.Region(94, 176, 340, 20) != local && screen.Region(455, 176, 340, 20) != remote,
               "Both gallery endpoints must refresh without hovering over the device")) return false;
    // Eight rows fill the available height, placing the dialog 16 px from the top.
    if (repeat == 0) screen.Click(780, 46, 4);
    else screen.Key(slint::platform::key_codes::Escape);
    if (!Check(!wall->get_gallery_network_open() && screen.Region(75, 100, 740, 400) == baseline,
               "DeskHub network dialog must close completely without pointer movement")) return false;
  }
  // Open the add menu, leave the pointer on it, then select its first row.
  const auto menu_closed = screen.Region(490, 42, 220, 60);
  screen.Click(680, 24);
  if (!Check(screen.Region(490, 42, 220, 60) != menu_closed,
             "DeskHub add menu must appear without pointer movement")) return false;
  screen.Click(600, 55, 4);
  if (!Check(wall->get_gallery_adding(), "Add menu must open the device dialog")) return false;
  screen.Click(422, 421, 4);
  return Check(!wall->get_gallery_adding(), "Add dialog Cancel must respond immediately");
}

bool VerifyUpdateRecovery(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  const float width = main->get_minimum_window_width();
  const float height = main->get_minimum_window_height();
  main->window().set_size(slint::LogicalSize({width, height}));
  main->set_update_available(true);
  main->set_update_install_available(true);
  main->set_latest_version("v2.0.0");
  int install_requests = 0, manual_downloads = 0, confirmations = 0, cancellations = 0;
  main->on_cancel_update([&] { ++cancellations; });
  main->on_open_download([&] { ++install_requests; main->set_update_confirm_open(true); });
  main->on_confirm_update([&] { ++confirmations; main->set_update_confirm_open(false); });
  main->on_open_manual_download([&] { ++manual_downloads; });
  main->show();
  screen.Settle();
  const float button_y = height / 2 + std::min(488.f, height - 32) / 2 - 41;
  const float action_x = width / 2 + 161;
  const float manual_x = action_x - 118;
  const auto action_pixels = [&] {
    return screen.Region(int(action_x - 40), int(button_y - 12), 80, 24);
  };
  const auto install_label = action_pixels();
  if (!Check(install_requests == 0 && manual_downloads == 0 && confirmations == 0,
             "Discovering an update must not start a download")) return false;
  screen.Click(action_x, button_y);
  if (!Check(main->get_update_confirm_open() && confirmations == 0,
             "Install must ask before downloading")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_update_confirm_open() && confirmations == 0,
             "Dismissing the prompt must not confirm a download")) return false;
  screen.Click(action_x, button_y);
  screen.Key(slint::platform::key_codes::Tab);
  screen.Key(slint::platform::key_codes::Return);
  if (!Check(confirmations == 1 && !main->get_update_confirm_open(),
             "Explicit confirmation must start exactly one update")) return false;
  install_requests = 0;
  main->set_update_install_failed(true);
  main->set_update_install_status(crossdesk::ui_localization::Text(
      crossdesk::localization::update_install_failed[0] + "\nDownload failed"));
  screen.Settle();
  if (!Check(action_pixels() != install_label,
             "A failed update must visibly replace Install update with Retry update")) return false;
  screen.Click(manual_x, button_y);
  if (!Check(manual_downloads == 1 && install_requests == 0 && !main->get_update_confirm_open(),
             "Manual download must remain reachable after failure without starting automatic installation")) return false;
  screen.Click(action_x, button_y);
  if (!Check(install_requests == 1 && main->get_update_confirm_open(),
             "Retry must open the installation confirmation")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_update_confirm_open() && confirmations == 1,
             "Cancelling a retry must not start another update")) return false;
  main->set_update_install_busy(true);
  screen.Settle();
  screen.Click(manual_x, button_y);
  if (!Check(main->get_update_open() && manual_downloads == 1,
             "Manual download must be disabled while an update is running")) return false;
  main->set_update_install_failed(false);
  main->set_update_install_status(crossdesk::ui_localization::Text(
      crossdesk::localization::update_waiting_for_idle[0]));
  for (int attempt = 0; attempt < 2; ++attempt) {
    screen.Settle();
    screen.Click(action_x, button_y);
    if (!Check(!main->get_update_open() && !main->get_update_confirm_open() &&
               main->get_update_install_busy() && cancellations == 0 &&
               confirmations == 1 && install_requests == 1 && manual_downloads == 1,
               "Background must hide the dialog without cancelling or duplicating the update")) return false;
    main->set_update_open(true);
  }
  screen.Settle();
  screen.Click(manual_x, button_y);  // Cancel is now next to Background.
  if (!Check(!main->get_update_open() && cancellations == 1 && confirmations == 1,
             "Only explicit Cancel may stop the waiting update")) return false;
  main->set_update_open(true);
  main->set_update_install_busy(false);
  main->set_update_install_failed(true);
  main->set_update_install_available(false);
  main->set_update_install_status(crossdesk::ui_localization::Text(
      crossdesk::localization::update_install_failed_manual[0]));
  // The application's primary action falls back to manual download when the
  // current installation or signed manifest no longer supports automatic updates.
  main->on_open_download([&] { ++manual_downloads; });
  screen.Settle();
  screen.Click(action_x, button_y);
  return Check(manual_downloads == 2 && !main->get_update_confirm_open(),
               "An unavailable automatic retry must retain the primary manual download action");
}

bool VerifyServerPanel(RenderTestPlatform& platform) {
  auto panel = crossdesk::ui::ServerWindow::create();
  auto& screen = *platform.adapter;
  panel->set_controllers(std::make_shared<slint::VectorModel<crossdesk::ui::ControllerEntry>>(
      std::vector<crossdesk::ui::ControllerEntry>{{"1", "First"}, {"2", "Second"}}));
  panel->window().set_size(slint::LogicalSize({225, panel->get_content_height()}));
  panel->show();
  int selected = -1, disconnected = 0, picked = 0;
  panel->on_controller_selected([&](int index) { selected = index; });
  panel->on_disconnect_all([&] { ++disconnected; });
  panel->on_select_file([&] { ++picked; panel->set_file_transfer_visible(true); });
  slint::Timer sync;
  sync.start(slint::TimerMode::Repeated, 16ms, [&] {
    const auto height = unsigned(panel->get_content_height());
    if (screen.extent.height != height)
      panel->window().set_size(slint::LogicalSize({225, float(height)}));
    panel->set_file_progress(0.5);
  });
  screen.Settle();
  screen.Click(50, 84, 4);
  if (!Check(selected == 1, "Controlled-side controller selection must respond to a held click")) return false;
  const auto normal_height = screen.extent.height;
  screen.Click(180, 123, 4);
  if (!Check(panel->get_confirming_disconnect() && screen.extent.height == normal_height,
             "Disconnect confirmation must use the space reserved below the buttons")) return false;
  screen.Click(110, 123, 4);
  if (!Check(!panel->get_confirming_disconnect() && disconnected == 0 && screen.extent.height == normal_height,
             "Cancel must clear the confirmation and preserve the panel height")) return false;
  screen.Click(180, 123, 4);
  screen.Click(180, 123, 4);
  if (!Check(disconnected == 1 && !panel->get_confirming_disconnect(),
             "Disconnect all must require and accept confirmation")) return false;
  screen.Click(110, 123, 4);
  return Check(picked == 1 && screen.extent.height == normal_height + 58,
               "Controlled-side file progress must resize the panel immediately");
}

bool VerifyToolAccessPopup(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  main->window().set_size(slint::LogicalSize({640, 600}));
  main->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"正在控制本机的设备"}));
  main->set_tool_access_selected(0); main->set_tool_access_hosting(true);
  main->set_tool_access_summary("管理员终端：已允许\n电源控制：已允许\n唤醒代发：未允许\n麦克风输入：已允许\n游戏手柄：未允许\n端口共享：2 条");
  main->set_tool_access_status("将在 15 分钟内撤销上述权限");
  main->set_tool_access_limited(true);
  int revokes = 0, limits = 0, clears = 0, choice = -1;
  main->on_tool_access_revoke([&] { ++revokes; });
  main->on_tool_access_limit([&](int value) { ++limits; choice = value; });
  main->on_tool_access_clear([&] { ++clears; });
  main->show(); main->set_tool_access_open(true); screen.Settle();
  if (const char* path = std::getenv("CROSSDESK_ACCESS_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  if (!Check(revokes == 0 && limits == 0 && clears == 0, "Opening tool permissions must not change any grant")) return false;
  screen.Click(490, 300);
  if (!Check(limits == 1 && choice == 0, "Setting a deadline must require an explicit click")) return false;
  main->set_tool_access_duration(2); screen.Settle(); screen.Click(490, 300);
  if (!Check(limits == 2 && choice == 2, "The selected permission duration must reach the application")) return false;
  screen.Click(300, 342); screen.Click(300, 384);
  if (!Check(revokes == 1 && clears == 1, "Revoke and clear must be separate explicit actions")) return false;
  main->set_tool_access_limited(false); screen.Settle(); screen.Click(300, 384);
  if (!Check(clears == 1, "An unlimited session must not offer a clear action")) return false;
  main->set_tool_access_hosting(false); screen.Settle();
  // Check every possible button location after the shorter explanation reflows.
  for (int y = 180; y <= 420; y += 10) screen.Click(490, float(y), 0);
  if (!Check(revokes == 1 && clears == 1 && limits == 2, "An outgoing connection must not change local host permissions")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_tool_access_open(), "Tool permission panel must close on Escape");
}

bool VerifyWakePopup(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  main->window().set_size(slint::LogicalSize({640, 600}));
  main->set_wake_mac("02:11:22:33:44:55");
  main->set_wake_broadcast("192.168.1.255");
  main->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Online proxy"}));
  int sends = 0, grants = 0;
  main->on_wake_send([&] { ++sends; });
  main->on_wake_grant([&](bool allowed) { ++grants; main->set_wake_allowed(allowed); });
  main->show(); main->set_wake_open(true); screen.Settle();
  if (const char* path = std::getenv("CROSSDESK_WAKE_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  if (!Check(sends == 0 && grants == 0, "Opening WoL must not send or grant anything")) return false;
  screen.Click(110, 322);
  if (!Check(sends == 1 && grants == 0, "Local wake must require one explicit send click")) return false;
  screen.Click(300, 220);  // Include a child control in the Escape focus path.
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!main->get_wake_open(), "Wake popup must close on Escape with child focus")) return false;
  main->set_wake_proxy(true); main->set_wake_selected(0); main->set_wake_supported(true);
  main->set_wake_allowed(false); main->set_wake_status("Proxy permission required");
  main->set_wake_open(true); screen.Settle();
  if (const char* path = std::getenv("CROSSDESK_WAKE_UI_SNAPSHOT")) {
    std::ofstream out(std::string(path) + ".proxy.ppm", std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Click(110, 252);
  if (!Check(sends == 1 && grants == 0, "A proxy without permission must not send")) return false;
  main->set_wake_allowed(true); screen.Settle();
  screen.Click(110, 252);
  if (!Check(sends == 2, "An authorized proxy must accept a send click")) return false;
  main->set_wake_waiting(true); screen.Settle(); screen.Click(110, 252);
  if (!Check(sends == 2, "A pending request must disable repeated send clicks")) return false;
  main->set_wake_waiting(false); main->set_wake_hosting(true); main->set_wake_allowed(false);
  screen.Settle();
  screen.Click(300, 375);
  if (!Check(grants == 1 && main->get_wake_allowed() && sends == 2, "Grant must be explicit and must not send a wake packet")) return false;
  screen.Click(300, 375);
  if (!Check(grants == 2 && !main->get_wake_allowed(), "Proxy authorization must be revocable")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_wake_open(), "Proxy popup must close on Escape");
}

bool VerifyPowerPopup(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  main->window().set_size(slint::LogicalSize({640, 472}));
  main->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test host"}));
  main->set_power_supported(true);
  main->set_power_allowed(true);
  main->set_power_status("Permission granted for this session");
  int requests = 0;
  main->on_power_action([&](auto, auto) { ++requests; });
  main->show();
  main->set_power_open(true);
  screen.Settle();
  if (const char* path = std::getenv("CROSSDESK_POWER_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  main->set_power_allowed(false);
  screen.Settle();
  screen.Click(217, 218);
  if (!Check(main->get_power_confirm().empty() && requests == 0,
             "Power buttons must reject actions without host permission")) return false;
  main->set_power_allowed(true);
  screen.Settle();
  screen.Click(217, 218);
  if (!Check(main->get_power_confirm() == "restart" && requests == 0,
             "Power actions must ask for confirmation before sending")) return false;
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(main->get_power_open() && main->get_power_confirm().empty() && requests == 0,
             "Escape must dismiss power confirmation without sending a request")) return false;
  screen.Click(300, 176); // Escape must work while the delay editor owns focus.
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_power_open(), "Power popup must be dismissible without executing an action");
}

bool VerifyFileMutationPopup(RenderTestPlatform& platform) {
  auto browser = crossdesk::ui::FileBrowserWindow::create();
  auto& screen = *platform.adapter;
  browser->window().set_size(slint::LogicalSize({760, 500}));
  browser->set_edit_title("New folder");
  browser->set_edit_detail("Remote host / test folder");
  browser->set_edit_needs_name(true);
  browser->set_edit_name("new-name");
  browser->set_edit_visible(true);
  int submissions = 0;
  browser->on_submit_mutation([&] { ++submissions; });
  browser->show(); screen.Settle();
  screen.Key(slint::platform::key_codes::Escape);
  if (!Check(!browser->get_edit_visible() && submissions == 0,
             "File dialog Escape must cancel without a filesystem request")) return false;
  browser->set_edit_visible(true); screen.Settle();
  screen.Click(380, 265); // Focus the name editor rather than the window below it.
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!browser->get_edit_visible() && submissions == 0,
               "Escape must cancel file edits while the editor has focus");
}

bool VerifyMicrophonePopup(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  main->window().set_size(slint::LogicalSize({640, 472}));
  main->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test host"}));
  main->set_mic_inputs(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test microphone"}));
  main->set_mic_status("Microphone permission required");
  int refreshes = 0, requests = 0;
  main->on_mic_refresh([&] { ++refreshes; });
  main->on_mic_toggle([&] { ++requests; });
  main->show(); screen.Settle();
  screen.Click(397, 20);
  screen.Click(400, 132);
  if (!Check(main->get_mic_open() && refreshes == 1 && requests == 0,
             "Tools menu must open microphone settings without capturing audio")) return false;
  if (const char* path = std::getenv("CROSSDESK_MIC_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_mic_open() && requests == 0,
               "Microphone settings must close without starting audio");
}
bool VerifyGamepadPopup(RenderTestPlatform& platform) {
  auto main = CreateMainWindow();
  auto& screen = *platform.adapter;
  main->window().set_size(slint::LogicalSize({640, 472}));
  main->set_power_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test host"}));
  main->set_gamepad_inputs(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test gamepad"}));
  main->set_gamepad_status("Gamepad permission required");
  int refreshes = 0, starts = 0;
  main->on_gamepad_refresh([&] { ++refreshes; });
  main->on_gamepad_toggle([&] { ++starts; });
  main->show(); screen.Settle();
  screen.Click(397, 20); screen.Click(400, 168);
  if (!Check(main->get_gamepad_open() && refreshes == 1 && starts == 0,
             "Opening the gamepad menu must not start input")) return false;
  screen.Click(320, 284);
  if (!Check(starts == 0, "An unapproved gamepad must not be enabled")) return false;
  if (const char* path = std::getenv("CROSSDESK_GAMEPAD_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Key(slint::platform::key_codes::Escape);
  return Check(!main->get_gamepad_open() && starts == 0, "Gamepad Escape must close without sending input");
}
}  // namespace

bool VerifyFileFlowControls(RenderTestPlatform& platform) {
  auto window = crossdesk::ui::FileBrowserWindow::create();
  auto& screen = *platform.adapter;
  window->window().set_size(slint::LogicalSize({900, 620}));
  window->set_connected(true); window->set_tasks_expanded(true);
  auto tasks = std::make_shared<slint::VectorModel<crossdesk::ui::BrowserTask>>();
  crossdesk::ui::BrowserTask task{};
  task.id = 99; task.name = "transfer.bin"; task.active = true; task.can_cancel = true; task.can_control = true;
  tasks->push_back(task); window->set_tasks(tasks);
  int calls = 0, rate = 0; bool paused = false;
  window->on_control_task([&](int id, bool pause, int limit) {
    if (id != task.id) return;
    ++calls; paused = pause; rate = limit;
    task.paused = pause; task.rate_limit = limit; tasks->set_row_data(0, task);
  });
  window->show(); screen.Settle();
  if (const char* path = std::getenv("CROSSDESK_FILE_FLOW_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Click(687, 576);
  if (!Check(calls == 1 && paused, "File pause must dispatch the selected task")) return false;
  screen.Click(687, 576);
  if (!Check(calls == 2 && !paused, "File resume must preserve the selected task")) return false;
  screen.Click(765, 576);
  if (!Check(calls == 3 && rate == 1048576 && !paused, "File limit must preserve pause state")) return false;
  task.id = 100; task.receiving = true; task.name = "download.bin";
  tasks->set_row_data(0, task); screen.Settle();
  screen.Click(687, 576);
  if (!Check(calls == 4 && paused && rate == 1048576, "Receive pause must preserve its rate and target")) return false;
  screen.Click(765, 576);
  if (!Check(calls == 5 && paused && rate == 5242880, "Receive limit must preserve paused state")) return false;
  screen.Click(687, 576);
  if (!Check(calls == 6 && !paused && rate == 5242880, "Receive resume must preserve its rate")) return false;
  task.can_control = false; tasks->set_row_data(0, task); screen.Settle();
  screen.Click(687, 576); screen.Click(765, 576);
  return Check(calls == 6, "Legacy or completed receive tasks must not dispatch flow commands");
}

bool VerifyTerminalWindow(RenderTestPlatform& platform) {
  {
    auto main = CreateMainWindow();
    auto& screen = *platform.adapter;
    main->window().set_size(slint::LogicalSize({640, 472}));
    int opened = 0;
    main->on_open_terminal([&] { ++opened; });
    main->show(); screen.Settle();
    screen.Click(397, 20); screen.Click(400, 204);
    if (!Check(opened == 1, "Tools menu must open the terminal window")) return false;
  }
  auto terminal = crossdesk::ui::TerminalWindow::create();
  auto& screen = *platform.adapter;
  terminal->window().set_size(slint::LogicalSize({940, 620}));
  terminal->set_peers(std::make_shared<slint::VectorModel<slint::SharedString>>(
      std::vector<slint::SharedString>{"Test host"}));
  terminal->set_status("Permission required");
  terminal->set_supported(true);
  int opens = 0, keys = 0, special = 0;
  terminal->on_new_session([&](auto) { ++opens; });
  terminal->on_key_input([&](auto, int key, bool, bool, bool) { ++keys; special = key; });
  terminal->show(); screen.Settle();
  if (!Check(terminal->get_columns() >= 20 && terminal->get_columns() <= 240 &&
             terminal->get_rows() >= 5 && terminal->get_rows() <= 100,
             "Terminal dimensions must track the rendered cell grid")) return false;
  screen.Click(290, 28);
  if (!Check(opens == 0, "Unapproved terminal must not create a shell")) return false;
  terminal->set_allowed(true); screen.Settle(); screen.Click(290, 28);
  if (!Check(opens == 1, "Approved terminal new-session button must respond")) return false;
  terminal->set_session_open(true); terminal->invoke_focus_terminal();
  screen.Key(slint::platform::key_codes::UpArrow);
  if (!Check(keys == 1 && special == 5, "Terminal arrows must reach the VT key encoder")) return false;
  terminal->set_history_open(true); screen.Settle(); screen.Key("x");
  if (!Check(keys == 1, "History view must not forward keyboard input")) return false;
  terminal->set_history_open(false); terminal->set_session_open(false); terminal->invoke_focus_terminal();
  screen.Key("x");
  return Check(keys == 1, "Closed terminal must not forward keyboard input");
}

bool VerifyVideoBitrateControls(RenderTestPlatform& platform) {
  auto window = crossdesk::ui::StreamWindow::create();
  crossdesk::ui_localization::ApplyStreamWindowStrings(window, 0);
  if (!Check(!window->global<crossdesk::ui::StreamStrings>().get_game_low_latency().empty() &&
             !window->global<crossdesk::ui::StreamStrings>().get_office_high_quality().empty() &&
             !window->global<crossdesk::ui::StreamStrings>().get_apply().empty(),
             "Video setting labels must be present in the generated catalog")) return false;
  auto& screen = *platform.adapter;
  window->window().set_size(slint::LogicalSize({1280, 900}));
  window->set_secure_attention_supported(true);
  window->set_video_settings_enabled(true);
  window->set_video_bitrate_supported(true);
  window->set_video_bitrate_enabled(true);
  window->set_video_bitrate_mbps(15);
  int calls = 0, remote_keys = 0;
  std::string requested;
  window->on_change_video_bitrate([&](slint::SharedString value) { ++calls; requested = std::string(value); });
  window->on_pointer_input([&](auto, auto, float, float) { ++remote_keys; });
  window->show(); screen.Settle();
  const int top = int(window->get_video_area_top());
  screen.Click(19, top + 19); screen.Click(249, top + 19);
  if (!Check(window->get_video_menu_open() && calls == 0 && window->get_video_bitrate_input() == "15" &&
             screen.Light(245, top + 64),
             "Opening bitrate controls must not send or lose the saved ceiling")) return false;
  if (const char* path = std::getenv("CROSSDESK_BITRATE_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  window->set_video_bitrate_input("25");
  screen.Click(510, top + 260);
  if (!Check(calls == 1 && requested == "25" && remote_keys == 0,
             "Apply must send the edited ceiling and consume its input locally")) return false;
  window->set_video_bitrate_enabled(false); screen.Settle();
  screen.Click(510, top + 260);
  if (!Check(calls == 1, "Pending settings must disable bitrate edits")) return false;
  window->set_video_bitrate_supported(false); screen.Settle();
  screen.Click(510, top + 260);
  return Check(calls == 1 && remote_keys == 0, "Legacy peers must not expose bitrate actions");
}

bool VerifyVideoChromaControls(RenderTestPlatform& platform) {
  auto window = crossdesk::ui::StreamWindow::create();
  crossdesk::ui_localization::ApplyStreamWindowStrings(window, 0);
  auto& screen = *platform.adapter;
  window->window().set_size(slint::LogicalSize({1280, 900}));
  window->set_secure_attention_supported(true);
  window->set_video_settings_enabled(true);
  window->set_video_chroma_supported(true);
  window->set_video_chroma_enabled(true);
  int changes = 0, remote_inputs = 0;
  bool requested = false;
  window->on_change_video_chroma([&](bool enabled) { ++changes; requested = enabled; });
  window->on_pointer_input([&](auto, auto, float, float) { ++remote_inputs; });
  window->show(); screen.Settle();
  const int top = int(window->get_video_area_top());
  screen.Click(19, top + 19); screen.Click(249, top + 19);
  if (!Check(window->get_video_menu_open(), "Full-color menu must open") ||
      !Check(changes == 0, "Opening full-color settings must not change the stream") ||
      !Check(!window->global<crossdesk::ui::StreamStrings>().get_video_chroma().empty(),
             "Full-color label must be present in the generated catalog")) return false;
  if (const char* path = std::getenv("CROSSDESK_CHROMA_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Click(475, top + 262);
  if (!Check(changes == 1 && requested && remote_inputs == 0,
      "4:4:4 click must request full chroma without remote input")) return false;
  window->set_video_full_chroma(true);
  window->set_video_chroma_enabled(false); screen.Settle();
  screen.Click(325, top + 262);
  if (!Check(changes == 1, "Pending color settings must disable repeated requests")) return false;
  window->set_video_chroma_enabled(true); screen.Settle();
  screen.Click(325, top + 262);
  if (!Check(changes == 2 && !requested, "4:2:0 click must restore standard color")) return false;
  window->set_video_chroma_supported(false); screen.Settle();
  screen.Click(475, top + 262);
  return Check(changes == 2 && remote_inputs == 0, "Unsupported peers must hide full-chroma actions");
}

bool VerifyVideoHdrControls(RenderTestPlatform& platform) {
  auto window = crossdesk::ui::StreamWindow::create();
  crossdesk::ui_localization::ApplyStreamWindowStrings(window, 0);
  auto& screen = *platform.adapter;
  window->window().set_size(slint::LogicalSize({1280, 900}));
  window->set_secure_attention_supported(true);
  window->set_video_settings_enabled(true);
  window->set_video_hdr_supported(true);
  window->set_video_chroma_enabled(true);
  int changes = 0, remote_inputs = 0;
  bool requested = false;
  window->on_change_video_hdr([&](bool enabled) { ++changes; requested = enabled; });
  window->on_pointer_input([&](auto, auto, float, float) { ++remote_inputs; });
  window->show(); screen.Settle();
  const int top = int(window->get_video_area_top());
  screen.Click(19, top + 19); screen.Click(249, top + 19);
  if (!Check(window->get_video_menu_open(), "HDR menu must open") ||
      !Check(changes == 0, "Opening HDR settings must not change the stream") ||
      !Check(!window->global<crossdesk::ui::StreamStrings>().get_video_hdr_hint().empty(),
             "HDR label must be present in the generated catalog")) return false;
  if (const char* path = std::getenv("CROSSDESK_HDR_UI_SNAPSHOT")) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << screen.extent.width << ' ' << screen.extent.height << "\n255\n";
    for (const auto pixel : screen.pixels) { out.put(pixel.r); out.put(pixel.g); out.put(pixel.b); }
  }
  screen.Click(475, top + 262);
  if (!Check(changes == 1 && requested && remote_inputs == 0,
      "HDR click must request HDR without remote input")) return false;
  window->set_video_hdr_enabled(true);
  window->set_video_chroma_enabled(false); screen.Settle();
  screen.Click(325, top + 262);
  if (!Check(changes == 1, "Pending color settings must disable repeated requests")) return false;
  window->set_video_chroma_enabled(true); screen.Settle();
  screen.Click(325, top + 262);
  if (!Check(changes == 2 && !requested, "SDR click must restore standard color")) return false;
  window->set_video_hdr_supported(false); screen.Settle();
  screen.Click(475, top + 262);
  return Check(changes == 2 && remote_inputs == 0, "Unsupported peers must hide HDR actions");
}

int main() {
  auto platform = std::make_unique<RenderTestPlatform>();
  auto* backend = platform.get();
  slint::platform::set_platform(std::move(platform));
  if (const char* only = std::getenv("CROSSDESK_POPUP_TEST")) {
    if (std::string_view(only) == "stream") return VerifyStreamPopups(*backend) ? 0 : 1;
    if (std::string_view(only) == "autostart") return VerifyAutostartSettings(*backend) ? 0 : 5;
    if (std::string_view(only) == "update") return VerifyUpdateRecovery(*backend) ? 0 : 6;
    if (std::string_view(only) == "power") return VerifyPowerPopup(*backend) ? 0 : 7;
    if (std::string_view(only) == "wake") return VerifyWakePopup(*backend) ? 0 : 13;
    if (std::string_view(only) == "tool-access") return VerifyToolAccessPopup(*backend) ? 0 : 14;
    if (std::string_view(only) == "file-mutation") return VerifyFileMutationPopup(*backend) ? 0 : 8;
    if (std::string_view(only) == "gamepad") return VerifyGamepadPopup(*backend) ? 0 : 10;
    if (std::string_view(only) == "microphone") return VerifyMicrophonePopup(*backend) ? 0 : 9;
    if (std::string_view(only) == "terminal") return VerifyTerminalWindow(*backend) ? 0 : 11;
    if (std::string_view(only) == "file-flow") return VerifyFileFlowControls(*backend) ? 0 : 12;
    if (std::string_view(only) == "hdr") return VerifyVideoHdrControls(*backend) ? 0 : 17;
    if (std::string_view(only) == "chroma") return VerifyVideoChromaControls(*backend) ? 0 : 16;
    if (std::string_view(only) == "bitrate") return VerifyVideoBitrateControls(*backend) ? 0 : 15;
  }
  if (!VerifyStreamPopups(*backend)) return 1;
  if (!VerifyWorkbenchPopups(*backend)) return 2;
  if (!VerifyGalleryPopups(*backend)) return 3;
  if (!VerifyServerPanel(*backend)) return 4;
  if (!VerifyAutostartSettings(*backend)) return 5;
  if (!VerifyUpdateRecovery(*backend)) return 6;
  if (!VerifyPowerPopup(*backend)) return 7;
  if (!VerifyWakePopup(*backend)) return 13;
  if (!VerifyToolAccessPopup(*backend)) return 14;
  if (!VerifyFileMutationPopup(*backend)) return 8;
  if (!VerifyMicrophonePopup(*backend)) return 9;
  if (!VerifyGamepadPopup(*backend)) return 10;
  if (!VerifyTerminalWindow(*backend)) return 11;
  if (!VerifyFileFlowControls(*backend)) return 12;
  if (!VerifyVideoBitrateControls(*backend)) return 15;
  if (!VerifyVideoHdrControls(*backend)) return 17;
  if (!VerifyVideoChromaControls(*backend)) return 16;
  std::cout << "Slint popup rendering and local input passed.\n";
}
