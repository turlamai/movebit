#pragma once

// App-side tray bindings. Everything mechanical — HWND subclassing, the
// activation callback, TaskbarCreated recovery, the popup menu, WM_COMMAND
// routing — is rivet's first-party rivet::system::TrayController. What stays
// here is the application layer: menu labels from the i18n single source and
// the action callbacks (open / pause toggle / check updates / exit).
//
// Left click  -> on_open (show/focus the main window)
// Right click -> the menu below

#include "pch.h"
#include "I18n.h"
#include "system_services.hpp"
// NativeWindowHandle lives outside system_services.hpp in rivet 0.11: the
// platform library stays WinUI-free, WinUI hosts include this header directly.
#include "winui_window.hpp"

#include <functional>
#include <memory>

namespace winrt::RivetHost::implementation {

inline std::wstring tray_wide(std::string const& utf8) {
  auto const wide = winrt::to_hstring(utf8);
  return std::wstring{wide.c_str()};
}

struct TrayUi {
  std::function<void()> on_open;
  std::function<void()> on_pause_toggle;
  std::function<void()> on_check_updates;
  std::function<void()> on_exit;
  // Mandatory reminder controls (#54): the companion is pointer-through, so
  // Done / confirm / Later / Hide / Focus live here. Actions act on the
  // newest open cue; they are only meaningful while a cue exists but stay
  // enabled for simplicity — an action on no cue is a backend no-op.
  std::function<void()> on_cue_done;
  std::function<void()> on_cue_confirm;
  std::function<void()> on_cue_later;
  std::function<void()> on_cue_hide;
  std::function<void()> on_focus_toggle;
  std::function<void()> on_mubi_reset;
  std::function<void()> on_eye_rest;
  std::function<void()> on_stretch;
  bool cue_open = false;
  bool quiet = false;
  bool cue_has_sit = false;
  bool cue_has_micro = false;

  void Attach(winrt::Microsoft::UI::Xaml::Window const& window) {
    paused_ = false;
    controller_ = std::make_unique<rivet::system::TrayController>(
        rivet::system::NativeWindowHandle(window), kIconId, kCallbackMessage,
        L"MoveBit", LoadAppIcon(), BuildMenu(),
        [this] {
          if (on_open) on_open();
        });
  }

  void Detach() { controller_.reset(); }

  void SetPaused(bool paused) {
    if (paused_ == paused) return;
    paused_ = paused;
    if (controller_) controller_->SetMenu(BuildMenu());
  }

  void RefreshCueState(bool cue_open, bool quiet, bool has_sit = false,
                       bool has_micro = false) {
    if (cue_open_ == cue_open && quiet_ == quiet && cue_has_sit_ == has_sit &&
        cue_has_micro_ == has_micro) {
      return;
    }
    cue_open_ = cue_open;
    quiet_ = quiet;
    cue_has_sit_ = has_sit;
    cue_has_micro_ = has_micro;
    if (controller_) controller_->SetMenu(BuildMenu());
  }

  void SetTooltip(std::wstring const& tooltip) {
    if (controller_) controller_->SetTooltip(tooltip);
  }

  void ShowInfo(std::string const& title, std::string const& body) {
    if (controller_) controller_->Notify(tray_wide(title), tray_wide(body));
  }

 private:
  static constexpr UINT kIconId = 1;
  static constexpr UINT kCallbackMessage = WM_APP + 7;
  enum MenuId {
    kMenuOpen = 1,
    kMenuCueDone = 2,
    kMenuCueConfirm = 3,
    kMenuCueLater = 4,
    kMenuCueHide = 5,
    kMenuFocusToggle = 6,
    kMenuPauseToggle = 7,
    kMenuEyeRest = 8,
    kMenuStretch = 9,
    kMenuMubiReset = 10,
    kMenuCheckUpdates = 11,
    kMenuExit = 12
  };

  bool paused_ = false;
  bool cue_open_ = false;
  bool quiet_ = false;
  bool cue_has_sit_ = false;
  bool cue_has_micro_ = false;
  std::unique_ptr<rivet::system::TrayController> controller_;

  static HICON LoadAppIcon() {
    HICON icon = static_cast<HICON>(::LoadImageW(
        ::GetModuleHandleW(nullptr), L"IDI_RIVET_APP_ICON", IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR));
    if (!icon) {
      icon = static_cast<HICON>(::LoadImageW(
          ::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
          ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
          LR_DEFAULTCOLOR));
    }
    return icon;
  }

  std::vector<rivet::system::TrayMenuItem> BuildMenu() const {
    using rivet::system::TrayMenuItem;
    auto bind = [this](std::function<void()> const& action) {
      return [this, action] {
        if (action) action();
      };
    };
    // Order follows the prototype's tray() (2026-11-26 contract): open,
    // the response items, focus, pause, the standing manual breaks, reset,
    // check updates, exit.
    std::vector<TrayMenuItem> items = {
        TrayMenuItem(kMenuOpen, tray_wide(l10n::t("tray.open")),
                     bind(on_open)),
    };
    if (cue_open_) {
      items.push_back(TrayMenuItem(
          kMenuCueDone, tray_wide(l10n::t("tray.cueDone")), bind(on_cue_done)));
      items.push_back(TrayMenuItem(
          kMenuCueConfirm, tray_wide(l10n::t("tray.confirmIndividually")),
          bind(on_cue_confirm)));
      items.push_back(TrayMenuItem(
          kMenuCueLater, tray_wide(l10n::t("tray.cueLater")),
          bind(on_cue_later)));
      items.push_back(TrayMenuItem(
          kMenuCueHide, tray_wide(l10n::t("tray.cueHide")), bind(on_cue_hide)));
    }
    items.push_back(TrayMenuItem(
        kMenuFocusToggle,
        tray_wide(l10n::t(quiet_ ? "tray.focusOff" : "tray.focusOn")),
        bind(on_focus_toggle)));
    items.push_back(TrayMenuItem(
        kMenuPauseToggle,
        tray_wide(l10n::t(paused_ ? "tray.resume" : "tray.pause")),
        bind(on_pause_toggle)));
    // Manual breaks are a standing entry (contract 微休息: user-initiated),
    // not gated on a pending cue; with no open cue 做好了 records nothing.
    items.push_back(TrayMenuItem(
        kMenuEyeRest, tray_wide(l10n::t("tray.eyeRest")), bind(on_eye_rest)));
    items.push_back(TrayMenuItem(
        kMenuStretch, tray_wide(l10n::t("tray.stretch")), bind(on_stretch)));
    items.push_back(TrayMenuItem(
        kMenuMubiReset, tray_wide(l10n::t("tray.resetMubi")),
        bind(on_mubi_reset)));
    items.push_back(TrayMenuItem(TrayMenuItem::Type::separator));
    items.push_back(TrayMenuItem(
        kMenuCheckUpdates, tray_wide(l10n::t("tray.checkUpdate")),
        bind(on_check_updates)));
    items.push_back(TrayMenuItem(kMenuExit, tray_wide(l10n::t("tray.exit")),
                                 bind(on_exit)));
    return items;
  }
};

}  // namespace winrt::RivetHost::implementation
