#pragma once

// One-screen first run (issue #90): meet Mubi, read one sentence, press Start.
// The v1 reboot (issue #55) removed the strictness pact and the cadence/sound
// wizard: the shipped balanced rhythm and silent-by-default sound need no
// confirmation. Closing the window any other way still counts as seen, so the
// screen cannot nag on every launch.

#include "pch.h"
#include "Glyphs.h"
#include "MoveBitModel.h"
#include "Overlays.h"

#include <functional>
#include <string>

namespace winrt::RivetHost::implementation {

using namespace winrt::Microsoft::UI::Xaml;

struct OnboardingWizard {
  Window window{nullptr};
  std::function<void()> on_finish;
  std::function<void()> on_cancel;
  bool finished_ = false;

  void Show() {
    if (window) {
      window.Activate();
      return;
    }
    window = Window{};
    window.Title(winrt::to_hstring(l10n::t("ob.title")));
    apply_window_icon(window);
    // AppWindow sizing takes PHYSICAL pixels: scale the 460x700 DIP intent
    // by the window's DPI. Found in the 2026-11-29 hands-on pass on a 200%
    // display — the fixed pixel size halved the window and clipped the
    // start button below the fold (the e2e suite never clicks onboarding).
    // The hello stack (glyph, hello, wrapped line, pat hint, privacy, start
    // button) needs ~660 DIP.
    double ob_dp = 1.0;
    try {
      // AppWindow.Id().Value IS the top-level HWND (WinUI WindowId contract).
      auto hwnd = reinterpret_cast<HWND>(window.AppWindow().Id().Value);
      ob_dp = static_cast<double>(::GetDpiForWindow(hwnd)) / 96.0;
    } catch (...) {
    }
    int const ob_w = static_cast<int>(460 * ob_dp);
    int const ob_h = static_cast<int>(700 * ob_dp);
    window.AppWindow().Resize({ob_w, ob_h});
    try {
      auto const area = Microsoft::UI::Windowing::DisplayArea::GetFromWindowId(
          window.AppWindow().Id(),
          Microsoft::UI::Windowing::DisplayAreaFallback::Nearest);
      auto const wa = area.WorkArea();
      window.AppWindow().Move({wa.X + std::max(0, (wa.Width - ob_w) / 2),
                               wa.Y + std::max(0, (wa.Height - ob_h) / 3)});
    } catch (...) {
    }

    Controls::StackPanel root;
    root.Orientation(Controls::Orientation::Vertical);
    root.Padding(Thickness{32, 28, 32, 28});
    root.Spacing(12);
    root.HorizontalAlignment(HorizontalAlignment::Center);
    root.VerticalAlignment(VerticalAlignment::Center);

    // A static vector Mubi in the hello pose (prototype pet geometry and
    // palette). The layered live character surface still cannot be embedded
    // in a WinUI view and the real Mubi idles on screen behind this window;
    // the welcome art now matches that character instead of an emoji
    // stand-in (#167).
    auto glyph = make_mubi_welcome();
    glyph.HorizontalAlignment(HorizontalAlignment::Center);
    root.Children().Append(glyph);

    auto hello = make_text(winrt::to_hstring(l10n::t("ob.hello")), 26, true,
                           "#26241F");
    hello.HorizontalAlignment(HorizontalAlignment::Center);
    root.Children().Append(hello);

    auto line = make_text(winrt::to_hstring(l10n::t("ob.line")), 14.5, false,
                          "#6E6A5E");
    line.TextAlignment(TextAlignment::Center);
    line.TextWrapping(TextWrapping::Wrap);
    line.MaxWidth(380);
    line.HorizontalAlignment(HorizontalAlignment::Center);
    root.Children().Append(line);

    auto pat_hint = make_text(winrt::to_hstring(l10n::t("ob.patHint")), 12,
                              false, "#655F55");
    pat_hint.TextWrapping(TextWrapping::Wrap);
    pat_hint.HorizontalAlignment(HorizontalAlignment::Center);
    root.Children().Append(pat_hint);
    auto privacy = make_text(winrt::to_hstring(l10n::t("ob.privacy")), 12,
                             false, "#A39B8D");
    privacy.HorizontalAlignment(HorizontalAlignment::Center);
    root.Children().Append(privacy);

    auto start = make_button(winrt::to_hstring(l10n::t("ob.launch")), "#A7472C",
                             "#FFFFFF", false);
    start.CornerRadius(CornerRadius{8, 8, 8, 8});
    start.Padding(Thickness{18, 9, 18, 9});
    start.HorizontalAlignment(HorizontalAlignment::Stretch);
    start.Click([this](IInspectable const&, RoutedEventArgs const&) {
      Finish();
    });
    root.Children().Append(start);

    Controls::ScrollViewer scroll;
    scroll.Content(root);
    window.Content(scroll);
    window.Closed([this](IInspectable const&, WindowEventArgs const&) {
      window = {nullptr};
      if (!finished_ && on_cancel) on_cancel();
    });
    window.Activate();
  }

  bool IsOpen() const { return window != nullptr; }

  void Finish() {
    finished_ = true;
    if (on_finish) on_finish();
    Close();
  }

  void Close() {
    if (window) {
      window.Close();
      window = {nullptr};
    }
  }
};

}  // namespace winrt::RivetHost::implementation
