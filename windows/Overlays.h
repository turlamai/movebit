#pragma once

// Code-built transient windows for the WinUI MoveBit host: the reminder
// toast and the micro eye-rest card. Built in code (no XAML/idl) so each is
// one header; all methods must be called on the UI thread, and all of them
// are owned by MainWindow (which outlives them), so handlers capture `this`
// directly. Mirrors the SwiftUI Overlays.swift behavior. The v1 reboot
// (issue #55) removed the forced-break fullscreen overlay from this file.

#include "pch.h"
#include "Glyphs.h"
#include "MoveBitModel.h"

#include <functional>
#include <string>
#include <vector>

namespace winrt::RivetHost::implementation {

using namespace winrt::Microsoft::UI::Xaml;

namespace {

inline Windows::UI::Color color_from(char const* hex) {
  int r = 0, g = 0, b = 0;
  sscanf_s(hex, "#%02x%02x%02x", &r, &g, &b);
  Windows::UI::Color color;
  color.R = static_cast<BYTE>(r);
  color.G = static_cast<BYTE>(g);
  color.B = static_cast<BYTE>(b);
  color.A = 255;
  return color;
}

inline Media::SolidColorBrush brush_from(char const* hex) {
  Media::SolidColorBrush brush;
  brush.Color(color_from(hex));
  return brush;
}

inline Controls::TextBlock make_text(winrt::hstring const& text, double size,
                                     bool bold, char const* hex_color) {
  Controls::TextBlock block;
  block.Text(text);
  block.FontSize(size);
  if (bold) block.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
  block.Foreground(brush_from(hex_color));
  block.TextWrapping(TextWrapping::Wrap);
  block.HorizontalAlignment(HorizontalAlignment::Center);
  return block;
}

inline winrt::hstring wide(std::string const& utf8) {
  return winrt::to_hstring(utf8);
}

inline Controls::Button make_button(winrt::hstring const& content,
                                    char const* background_hex,
                                    char const* foreground_hex,
                                    bool bordered) {
  Controls::Button button;
  button.Content(winrt::box_value(winrt::hstring(content)));
  button.Background(brush_from(background_hex));
  button.Foreground(brush_from(foreground_hex));
  if (!bordered) {
    button.BorderThickness(Thickness{0, 0, 0, 0});
  }
  button.CornerRadius(CornerRadius{7, 7, 7, 7});
  button.Padding(Thickness{10, 5, 10, 5});
  return button;
}

inline Microsoft::UI::Dispatching::DispatcherQueue ui_queue() {
  return Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
}

inline Microsoft::UI::Dispatching::DispatcherQueueTimer make_timer(
    std::chrono::milliseconds interval, bool repeating,
    std::function<void()> tick) {
  auto timer = ui_queue().CreateTimer();
  timer.Interval(interval);
  timer.IsRepeating(repeating);
  timer.Tick([tick = std::move(tick)](IInspectable const&, IInspectable const&) {
    tick();
  });
  return timer;
}

/// Move a frameless card to the bottom-right (toast) or top-center (micro)
/// of the display that hosts the window.
inline void position_card(Window const& window, int width, bool bottom_right) {
  try {
    auto app_window = window.AppWindow();
    auto const area = Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
        app_window.Id(),
        Microsoft::UI::Windowing::DisplayAreaFallback::Nearest);
    auto const wa = area.WorkArea();
    if (bottom_right) {
      app_window.Move({wa.X + wa.Width - width - 16,
                       wa.Y + std::max(0, wa.Height - 220)});
    } else {
      // Micro: top-center, in the sight line (28% from the top).
      app_window.Move({wa.X + std::max(0, (wa.Width - width) / 2),
                       wa.Y + static_cast<int>(wa.Height * 0.28)});
    }
  } catch (...) {
  }
}

inline void strip_chrome(Window const& window) {
  try {
    if (auto presenter = window.AppWindow().Presenter()
                             .try_as<Microsoft::UI::Windowing::OverlappedPresenter>()) {
      presenter.SetBorderAndTitleBar(false, false);
      presenter.IsAlwaysOnTop(true);
    }
  } catch (...) {
  }
}

/// The DPI scale of the window's monitor. AppWindow sizing takes PHYSICAL
/// pixels while the XAML content below is laid out in DIPs, so every fixed
/// card size must go through this (at 200% a raw pixel size halves the
/// window and clips the card — found in the 2026-11-29 hands-on pass).
inline double window_dpi_scale(Window const& window) {
  try {
    // AppWindow.Id().Value IS the top-level HWND (WinUI WindowId contract).
    auto hwnd = reinterpret_cast<HWND>(window.AppWindow().Id().Value);
    return static_cast<double>(::GetDpiForWindow(hwnd)) / 96.0;
  } catch (...) {
    return 1.0;
  }
}

// WinUI desktop windows render a placeholder glyph in the title bar/taskbar
// until SetIcon is called; the icon resource compiled into the exe (rivet's
// windows-icon) does not flow through automatically. The resource carries the
// string name the generated .rc assigns; try ordinal 1 as a fallback.
inline void apply_window_icon(Window const& window) {
  try {
    auto const size = ::GetSystemMetrics(SM_CXICON);
    HANDLE icon = ::LoadImageW(::GetModuleHandleW(nullptr),
                               L"IDI_RIVET_APP_ICON", IMAGE_ICON, size, size,
                               LR_DEFAULTCOLOR);
    if (!icon) {
      icon = ::LoadImageW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1),
                          IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
    }
    if (icon) {
      window.AppWindow().SetIcon(winrt::Microsoft::UI::IconId{
          static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(icon))});
    }
  } catch (...) {
  }
}

}  // namespace
// ---- reminder toast -----------------------------------------------------------
// One card stands in for every kind due this tick. The buttons map to the v1
// cue lifecycle: Done acknowledges (self-reported), Later snoozes every
// merged kind, Hide removes the card without claiming completion; the 9 s
// auto-close is a Hide. Transitional presentation (issue #55 R1): the R2
// character replaces this card on macOS first.

struct ToastCard {
  Window window{nullptr};
  Controls::TextBlock title_text{nullptr};
  Controls::StackPanel lines_panel{nullptr};
  std::int64_t cue_id = 0;
  std::function<void(std::int64_t)> on_done;
  std::function<void(std::int64_t)> on_snooze;
  std::function<void(std::int64_t)> on_hide;
  Microsoft::UI::Dispatching::DispatcherQueueTimer timer{nullptr};

  void Show(std::string const& title, std::vector<std::string> const& lines,
            rivet_app::ReminderKind accent, std::int64_t id,
            std::int64_t snooze_minutes) {
    Dismiss();
    cue_id = id;

    window = Window{};
    strip_chrome(window);

    Controls::Grid root;
    root.Background(brush_from("#FFFDFB"));
    root.BorderBrush(brush_from("#E2DCCC"));
    root.BorderThickness(Thickness{1, 1, 1, 1});
    root.CornerRadius(CornerRadius{14, 14, 14, 14});
    root.Width(380);
    Controls::StackPanel body;
    body.Orientation(Controls::Orientation::Vertical);
    body.Padding(Thickness{24, 16, 20, 14});
    body.Spacing(10);

    title_text = make_text(wide(title), 17, true, "#26241F");
    title_text.HorizontalAlignment(HorizontalAlignment::Left);
    body.Children().Append(title_text);

    lines_panel = Controls::StackPanel{};
    lines_panel.Spacing(3);
    for (auto const& line : lines) {
      auto block = make_text(wide(line), 13.5, false, "#6E6A5E");
      block.HorizontalAlignment(HorizontalAlignment::Left);
      lines_panel.Children().Append(block);
    }
    body.Children().Append(lines_panel);

    Controls::StackPanel buttons;
    buttons.Orientation(Controls::Orientation::Horizontal);
    buttons.HorizontalAlignment(HorizontalAlignment::Right);
    buttons.Spacing(10);
    if (cue_id != 0) {
      auto hide_button =
          make_button(winrt::to_hstring(l10n::t("notif.hide")), "#FFFDFB",
                      "#A39E8C", false);
      hide_button.Click([this](IInspectable const&, RoutedEventArgs const&) {
        HideTapped();
      });
      buttons.Children().Append(hide_button);
      auto snooze_button = make_button(
          wide(l10n::t("notif.snooze", {l10n::A(snooze_minutes)})), "#FFFDFB",
          "#6E6A5E", true);
      snooze_button.BorderBrush(brush_from("#E2DCCC"));
      snooze_button.Click([this](IInspectable const&, RoutedEventArgs const&) {
        SnoozeTapped();
      });
      buttons.Children().Append(snooze_button);
      auto done_button =
          make_button(winrt::to_hstring(l10n::t("notif.done")), "#F3EEE3",
                      "#26241F", false);
      done_button.Click([this](IInspectable const&, RoutedEventArgs const&) {
        DoneTapped();
      });
      buttons.Children().Append(done_button);
    } else {
      auto got_it =
          make_button(winrt::to_hstring(l10n::t("notif.gotIt")), "#F3EEE3",
                      "#26241F", false);
      got_it.Click([this](IInspectable const&, RoutedEventArgs const&) {
        Dismiss();
      });
      buttons.Children().Append(got_it);
    }
    body.Children().Append(buttons);

    // Accent bar on the left edge.
    auto accent_bar = Controls::Grid{};
    accent_bar.Width(5);
    accent_bar.HorizontalAlignment(HorizontalAlignment::Left);
    accent_bar.VerticalAlignment(VerticalAlignment::Stretch);
    accent_bar.Background(brush_from(
        accent == rivet_app::ReminderKind::water
            ? "#3E7EC2"
            : accent == rivet_app::ReminderKind::micro ? "#8A849E" : "#EA580C"));

    Controls::Grid content;
    content.Children().Append(accent_bar);
    content.Children().Append(body);
    window.Content(content);

    // Card body is ~190 DIP tall; scale the physical window to it (window_dpi_scale).
    int const toast_w = static_cast<int>(380 * window_dpi_scale(window));
    window.AppWindow().Resize({toast_w, static_cast<int>(240 * window_dpi_scale(window))});
    position_card(window, toast_w, true);
    window.Activate();

    if (!timer) {
      timer = make_timer(std::chrono::milliseconds(9000), false,
                         [this] { HideTapped(); });
    }
    timer.Stop();
    timer.Start();
  }

  void DoneTapped() {
    auto id = cue_id;
    Dismiss();
    if (id != 0 && on_done) on_done(id);
  }

  void SnoozeTapped() {
    auto id = cue_id;
    Dismiss();
    if (id != 0 && on_snooze) on_snooze(id);
  }

  void HideTapped() {
    auto id = cue_id;
    Dismiss();
    if (id != 0 && on_hide) on_hide(id);
  }

  void Dismiss() {
    cue_id = 0;
    if (timer) timer.Stop();
    if (window) {
      window.Close();
      window = {nullptr};
      title_text = {nullptr};
      lines_panel = {nullptr};
    }
  }
};

// ---- micro break window -------------------------------------------------------
// Three real states per the 2026-11-15/26 contract, mirroring SwiftUI
// MicroPanelController: invite (开始), running (deadline-based countdown
// ring), ended (in-place 做好了). Starting is explicit opt-in (#94);
// stopping, tucking away and window close never record completion; the
// countdown ending keeps the card open for the explicit confirm instead of
// auto-hiding. Never fullscreen, never locks, silent by design.

struct MicroCard {
  enum class Phase { invite, running, ended };

  Window window{nullptr};
  Controls::StackPanel body{nullptr};
  Shapes::Path ring_arc{nullptr};
  Controls::TextBlock countdown{nullptr};
  Phase phase = Phase::invite;
  bool eyes = true;
  std::int64_t seconds = 20;
  std::int64_t remaining = 20;
  std::int64_t eyes_cue_id = 0;
  std::int64_t stretch_cue_id = 0;
  std::string title;
  std::string invite_hint;
  std::chrono::steady_clock::time_point deadline{};
  std::function<void(std::int64_t, bool)> on_done;
  Microsoft::UI::Dispatching::DispatcherQueueTimer timer{nullptr};

  void Show(std::int64_t duration_seconds, std::string const& title_text,
            std::string const& hint_text, std::int64_t eye_id,
            std::int64_t stretch_id) {
    Dismiss();
    eyes_cue_id = eye_id;
    stretch_cue_id = stretch_id;
    title = title_text;
    invite_hint = hint_text;
    eyes = duration_seconds < 120;
    seconds = eyes ? 20 : 120;
    remaining = seconds;
    phase = Phase::invite;
    window = Window{};
    strip_chrome(window);

    Controls::Grid root;
    root.Background(brush_from("#FFFDFB"));
    root.BorderBrush(brush_from("#EAE2D6"));
    root.BorderThickness(Thickness{1, 1, 1, 1});
    root.CornerRadius(CornerRadius{14, 14, 14, 14});
    root.Width(400);

    body = Controls::StackPanel{};
    body.Orientation(Controls::Orientation::Vertical);
    body.Padding(Thickness{24, 18, 24, 18});
    body.Spacing(8);
    build_body();

    root.Children().Append(body);
    window.Content(root);

    // Three states rebuild in place; the tallest (running: heading, body,
    // 144 DIP ring, button row) needs ~420 DIP. Scale the physical window
    // to the DIP intent (window_dpi_scale).
    double const micro_dp = window_dpi_scale(window);
    int const micro_w = static_cast<int>(400 * micro_dp);
    window.AppWindow().Resize({micro_w, static_cast<int>(460 * micro_dp)});
    position_card(window, micro_w, false);
    window.Activate();
  }

  /// 开始: the countdown runs by deadline, not by decrement (contract
  /// 倒计时按截止时间计算).
  void StartTapped() {
    if (phase != Phase::invite && phase != Phase::ended) return;
    phase = Phase::running;
    remaining = seconds;
    deadline = std::chrono::steady_clock::now() +
               std::chrono::seconds(seconds);
    build_body();
    if (timer) timer.Stop();
    timer = make_timer(std::chrono::milliseconds(250), true, [this] {
      if (phase != Phase::running) return;
      auto left = std::chrono::ceil<std::chrono::seconds>(
                      deadline - std::chrono::steady_clock::now())
                      .count();
      remaining = std::max<std::int64_t>(0, left);
      if (countdown)
        countdown.Text(winrt::to_hstring(static_cast<std::int32_t>(remaining)));
      if (ring_arc)
        ring_arc.Data(arc_geometry(
            static_cast<double>(remaining) / static_cast<double>(seconds)));
      if (remaining <= 0) {
        // In-place confirm (contract: 结束后保留原地确认，不自动算完成、
        // 不要求去托盘). No auto-close, no completion claim.
        timer.Stop();
        phase = Phase::ended;
        build_body();
      }
    });
    timer.Start();
  }

  /// 停止计时: back to the invite, nothing recorded.
  void StopTapped() {
    if (timer) timer.Stop();
    phase = Phase::invite;
    remaining = seconds;
    build_body();
  }

  /// 改为 20 秒护眼 / 改为 2 分钟拉伸: invite-state kind switch.
  void SwitchTapped() {
    if (phase != Phase::invite) return;
    eyes = !eyes;
    seconds = eyes ? 20 : 120;
    remaining = seconds;
    build_body();
  }

  void DoneTapped() {
    auto id = eyes ? eyes_cue_id : stretch_cue_id;
    bool const completed_eyes = eyes;
    Dismiss();
    if (id != 0 && on_done) on_done(id, completed_eyes);
  }

  void HideTapped() {
    // Closing a voluntary session must not abandon a merged invitation.
    Dismiss();
  }

  void Dismiss() {
    phase = Phase::invite;
    eyes_cue_id = 0;
    stretch_cue_id = 0;
    if (timer) timer.Stop();
    if (window) {
      window.Close();
      window = {nullptr};
      body = {nullptr};
      ring_arc = {nullptr};
      countdown = {nullptr};
    }
  }

private:
  Controls::StackPanel button_row(std::initializer_list<Controls::Button> buttons) {
    Controls::StackPanel row;
    row.Orientation(Controls::Orientation::Horizontal);
    row.HorizontalAlignment(HorizontalAlignment::Left);
    row.Spacing(8);
    for (auto const& button : buttons) row.Children().Append(button);
    return row;
  }

  Controls::Button primary_button(char const* key,
                                  void (MicroCard::*handler)()) {
    auto button = make_button(winrt::to_hstring(l10n::t(key)),
                              "#C25E3E", "#FFFFFF", false);
    button.HorizontalAlignment(HorizontalAlignment::Left);
    button.Click([this, handler](IInspectable const&, RoutedEventArgs const&) {
      (this->*handler)();
    });
    return button;
  }

  Controls::Button quiet_button(char const* key,
                                void (MicroCard::*handler)()) {
    auto button = make_button(winrt::to_hstring(l10n::t(key)),
                              "#F3EEE3", "#26241F", false);
    button.HorizontalAlignment(HorizontalAlignment::Left);
    button.Click([this, handler](IInspectable const&, RoutedEventArgs const&) {
      (this->*handler)();
    });
    return button;
  }

  /// Rebuilds the card content for the current phase (prototype micro()).
  void build_body() {
    if (!body) return;
    body.Children().Clear();

    Controls::StackPanel head;
    head.Orientation(Controls::Orientation::Horizontal);
    head.Spacing(10);
    head.Children().Append(make_health_glyph(HealthGlyph::eyes, 20,
                                             L"#26241F", 1.5));
    head.Children().Append(
        make_text(wide(title), 18, true, "#26241F"));
    body.Children().Append(head);

    auto heading = make_text(winrt::to_hstring(l10n::t(heading_key())), 16,
                             true, "#26241F");
    heading.HorizontalAlignment(HorizontalAlignment::Left);
    body.Children().Append(heading);

    auto body_text = make_text(winrt::to_hstring(l10n::t(body_key())), 12,
                               false, "#6E6A5E");
    body_text.HorizontalAlignment(HorizontalAlignment::Left);
    body.Children().Append(body_text);

    if (phase == Phase::running) {
      body.Children().Append(ring());
    }
    if (phase == Phase::invite) {
      auto hint = make_text(winrt::to_hstring(invite_hint), 12, false,
                            "#6E6A5E");
      hint.HorizontalAlignment(HorizontalAlignment::Left);
      body.Children().Append(hint);
      body.Children().Append(button_row({
          primary_button("micro.start", &MicroCard::StartTapped),
          quiet_button("micro.tuckAway", &MicroCard::HideTapped),
      }));
      Controls::StackPanel switch_row;
      switch_row.Orientation(Controls::Orientation::Horizontal);
      switch_row.HorizontalAlignment(HorizontalAlignment::Left);
      switch_row.Margin(Thickness{0, 4, 0, 0});
      switch_row.Children().Append(quiet_button(
          eyes ? "micro.switchStretch" : "micro.switchEyes",
          &MicroCard::SwitchTapped));
      body.Children().Append(switch_row);
      return;
    }
    if (phase == Phase::running) {
      body.Children().Append(button_row({
          primary_button("micro.done", &MicroCard::DoneTapped),
          quiet_button("micro.stop", &MicroCard::StopTapped),
          quiet_button("micro.tuckAway", &MicroCard::HideTapped),
      }));
      return;
    }
    body.Children().Append(button_row({
        primary_button("micro.done", &MicroCard::DoneTapped),
        quiet_button("micro.restart", &MicroCard::StartTapped),
        quiet_button("micro.tuckAway", &MicroCard::HideTapped),
    }));
  }

  char const* heading_key() const {
    switch (phase) {
    case Phase::ended: return "micro.endedTitle";
    default: return eyes ? "micro.eyesTitle" : "micro.stretchTitle";
    }
  }

  char const* body_key() const {
    switch (phase) {
    case Phase::ended: return "micro.endedHint";
    case Phase::running:
    case Phase::invite:
    default: return eyes ? "micro.eyesBody" : "micro.stretchBody";
    }
  }

  /// The countdown ring (prototype .break-clock, #182): track circle, accent
  /// arc of the remaining share starting at 12 o'clock going clockwise, and
  /// tabular seconds centered inside. The arc is recomputed per tick instead
  /// of animated, so reduced-motion is honored by construction.
  Controls::Grid ring() {
    Controls::Grid clock;
    clock.Width(144);
    clock.Height(144);
    clock.HorizontalAlignment(HorizontalAlignment::Center);
    clock.Margin(Thickness{0, 12, 0, 4});

    auto track = Shapes::Path{};
    track.Stroke(brush_from("#EAE6DC"));
    track.StrokeThickness(6);
    track.StrokeStartLineCap(Media::PenLineCap::Round);
    track.StrokeEndLineCap(Media::PenLineCap::Round);
    track.Data(arc_geometry(1.0));
    clock.Children().Append(track);

    ring_arc = Shapes::Path{};
    ring_arc.Stroke(brush_from("#C25E3E"));
    ring_arc.StrokeThickness(6);
    ring_arc.StrokeStartLineCap(Media::PenLineCap::Round);
    ring_arc.StrokeEndLineCap(Media::PenLineCap::Round);
    ring_arc.Data(arc_geometry(1.0));
    clock.Children().Append(ring_arc);

    Controls::Grid center;
    center.HorizontalAlignment(HorizontalAlignment::Center);
    center.VerticalAlignment(VerticalAlignment::Center);
    countdown = make_text(
        winrt::to_hstring(static_cast<std::int32_t>(remaining)), 36,
        true, "#26241F");
    countdown.HorizontalAlignment(HorizontalAlignment::Center);
    center.Children().Append(countdown);
    auto unit = make_text(winrt::to_hstring(l10n::t("micro.seconds")), 12,
                          false, "#8B857A");
    unit.HorizontalAlignment(HorizontalAlignment::Center);
    center.Children().Append(unit);
    clock.Children().Append(center);
    return clock;
  }

  /// Full-circle (1.0) or partial clockwise arc (0..1 from 12 o'clock) as
  /// Path geometry; the track and the progress arc share the builder.
  Media::Geometry arc_geometry(double share) {
    float const cx = 72.0f, cy = 72.0f, r = 63.0f;
    Windows::Foundation::Point top{cx, cy - r};
    Windows::Foundation::Point bottom{cx, cy + r};

    auto figure = Media::PathFigure{};
    figure.StartPoint(top);
    figure.IsClosed(false);
    auto segments = Media::PathSegmentCollection{};
    if (share >= 1.0) {
      auto half = Media::ArcSegment{};
      half.Point(bottom);
      half.Size(Windows::Foundation::Size{r, r});
      half.SweepDirection(Media::SweepDirection::Clockwise);
      half.IsLargeArc(true);
      segments.Append(half);
      auto back = Media::ArcSegment{};
      back.Point(top);
      back.Size(Windows::Foundation::Size{r, r});
      back.SweepDirection(Media::SweepDirection::Clockwise);
      back.IsLargeArc(true);
      segments.Append(back);
    } else if (share > 0.0) {
      double const angle = 2.0 * 3.14159265358979323 * share;
      auto end = Windows::Foundation::Point{
          static_cast<float>(cx + r * std::sin(angle)),
          static_cast<float>(cy - r * std::cos(angle))};
      auto arc = Media::ArcSegment{};
      arc.Point(end);
      arc.Size(Windows::Foundation::Size{r, r});
      arc.SweepDirection(Media::SweepDirection::Clockwise);
      arc.IsLargeArc(share > 0.5);
      segments.Append(arc);
    }
    figure.Segments(segments);

    auto geometry = Media::PathGeometry{};
    auto figures = Media::PathFigureCollection{};
    figures.Append(figure);
    geometry.Figures(figures);
    return geometry;
  }
};

}  // namespace winrt::RivetHost::implementation
