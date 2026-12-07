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
#include <cstdint>
#include <utility>
#include <vector>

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

  using CueIdentity = std::vector<std::pair<std::int64_t, unsigned>>;

  void RefreshCueState(bool cue_open, bool quiet, bool has_sit = false,
                       bool has_micro = false, CueIdentity identity = {}) {
    if (cue_open_ == cue_open && quiet_ == quiet && cue_has_sit_ == has_sit &&
        cue_has_micro_ == has_micro && cue_identity_ == identity) {
      return;
    }
    cue_open_ = cue_open;
    quiet_ = quiet;
    cue_has_sit_ = has_sit;
    cue_has_micro_ = has_micro;
    cue_identity_ = std::move(identity);
    // Rivet resolves WM_COMMAND against its current menu, not the original
    // open popup. Give response commands a new identifier range whenever
    // the invitation or suppression state changes; stale commands then
    // have no matching current response action. The four slots are disjoint
    // from fixed utility commands and remain in Win32's 16-bit range.
    cue_command_base_ = cue_command_base_ >= 65528u ? 16u : cue_command_base_ + 4u;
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
  CueIdentity cue_identity_;
  UINT cue_command_base_ = 16;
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
    // Keep the same groups as the macOS companion/tray menu.
    std::vector<TrayMenuItem> items = {
        TrayMenuItem(kMenuOpen, tray_wide(l10n::t("tray.open")), bind(on_open)),
    };
    auto separator = [&] { items.emplace_back(TrayMenuItem::Type::separator); };
    if (cue_open_) {
      separator();
      items.emplace_back(cue_command_base_ + 0u, tray_wide(l10n::t("tray.cueDone")), bind(on_cue_done));
      items.emplace_back(cue_command_base_ + 1u, tray_wide(l10n::t("tray.confirmIndividually")), bind(on_cue_confirm));
      items.emplace_back(cue_command_base_ + 2u, tray_wide(l10n::t("tray.cueLater")), bind(on_cue_later));
      items.emplace_back(cue_command_base_ + 3u, tray_wide(l10n::t("tray.cueHide")), bind(on_cue_hide));
    }
    separator();
    items.emplace_back(kMenuEyeRest, tray_wide(l10n::t("tray.eyeRest")), bind(on_eye_rest));
    items.emplace_back(kMenuStretch, tray_wide(l10n::t("tray.stretch")), bind(on_stretch));
    separator();
    items.emplace_back(kMenuPauseToggle, tray_wide(l10n::t(paused_ ? "tray.resume" : "tray.pause")), bind(on_pause_toggle));
    items.emplace_back(kMenuFocusToggle, tray_wide(l10n::t(quiet_ ? "tray.focusOff" : "tray.focusOn")), bind(on_focus_toggle));
    items.emplace_back(kMenuMubiReset, tray_wide(l10n::t("tray.resetMubi")), bind(on_mubi_reset));
    separator();
    items.emplace_back(kMenuCheckUpdates, tray_wide(l10n::t("tray.checkUpdate")), bind(on_check_updates));
    separator();
    items.emplace_back(kMenuExit, tray_wide(l10n::t("tray.exit")), bind(on_exit));
    return items;
  }
};

}  // namespace winrt::RivetHost::implementation
