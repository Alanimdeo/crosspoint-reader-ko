#include "BleSettingsActivity.h"

#include <BlePageTurner.h>
#include <GfxRenderer.h>
#include <I18n.h>

#include <cstring>
#include <iterator>

#include "CrossPointSettings.h"
#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
enum class MenuAction : int16_t { Enable, Keyboard, Scan, Paired, Mapping };

// Either the page turner or the keyboard wants the radio; the settings screen starts it for
// pairing, and the reader/text policies decide where it actually runs.
bool anyModeEnabled() { return bleturner::anyFeatureEnabled(SETTINGS.ble); }

// The three keyboard modes, in the order the row cycles them.
const char* keyboardModeLabel(const uint8_t mode) {
  switch (mode) {
    case bleturner::kKeyboardAi:
      return tr(STR_BT_KEYBOARD_AI);
    case bleturner::kKeyboardAll:
      return tr(STR_BT_KEYBOARD_ALL);
    default:
      return tr(STR_BT_KEYBOARD_OFF);
  }
}
constexpr bleturner::Action MAP_ACTIONS[] = {bleturner::Action::NextPage,    bleturner::Action::PrevPage,
                                             bleturner::Action::NextChapter, bleturner::Action::PrevChapter,
                                             bleturner::Action::Confirm,     bleturner::Action::Back,
                                             bleturner::Action::ReaderMenu,  bleturner::Action::SaveQuote};
constexpr StrId MAP_LABELS[] = {StrId::STR_NEXT_PAGE,       StrId::STR_PREV_PAGE,    StrId::STR_BT_NEXT_CHAPTER,
                                StrId::STR_BT_PREV_CHAPTER, StrId::STR_CONFIRM,      StrId::STR_BACK,
                                StrId::STR_READER_MENU,     StrId::STR_SAVE_CLIPPING};
static_assert(std::size(MAP_ACTIONS) == std::size(MAP_LABELS));
constexpr uint32_t SCAN_MS = 15000;
constexpr unsigned long CLEAR_HOLD_MS = 700;
}  // namespace

void BleSettingsActivity::onEnter() {
  UiListActivity::onEnter();
  radioVisit = activityManager.visit();
  // A saved opt-in brings the radio up here, so scanning and pairing work at once.
  if (anyModeEnabled()) bleturner::switchOn();
  pairingPasskeyValid = false;
  refresh();
  requestUpdate();
}

void BleSettingsActivity::loop() {
  // Pushed panels stop the radio; returning here does not call onEnter().
  const uint32_t currentVisit = activityManager.visit();
  if (radioVisit != currentVisit) {
    radioVisit = currentVisit;
    if (anyModeEnabled()) bleturner::switchOn();
  }
  // Holding Confirm on an action clears it (touch: a long press on the row, onRowLongPress).
  if (view == View::Mapping && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, CLEAR_HOLD_MS)) {
    clearMapping(nav.selected);
  }
  UiListActivity::loop();
  if (millis() - lastPollMs < 250) return;
  lastPollMs = millis();
  // A remote being paired that links becomes the chosen one: save it.
  if (anyModeEnabled() && bleturner::service()) SETTINGS.saveToFile();
  // Keyboards may ask the host to show a code during pairing. The SDK's one-shot can also
  // arrive after the attempt ended, so keep it only while the link attempt is live.
  const auto bt = bleturner::status();
  uint32_t passkey = 0;
  bool passkeyChanged = false;
  if (bleturner::takePairingPasskey(passkey) && bt.connecting) {
    pairingPasskey = passkey;
    pairingPasskeyValid = true;
    passkeyChanged = true;
  }
  if (pairingPasskeyValid && !bt.connecting) {
    pairingPasskeyValid = false;
    passkeyChanged = true;
  }
  if (learnAction != bleturner::Action::None) stepLearning();
  // A new code keeps the signature's single "valid" bit set: repaint on the change itself.
  if (!passkeyChanged && signature() == shownSignature) return;
  refresh();
  requestUpdate();
}

const char* BleSettingsActivity::headerTitle() const {
  switch (view) {
    case View::Menu:
      return tr(STR_BT_SETTINGS_TITLE);
    case View::Scan:
      return tr(STR_BT_SCAN);
    case View::Paired:
      return tr(STR_BT_PAIRED_REMOTES);
    case View::Mapping:
      return tr(STR_BT_MAP_BUTTONS);
  }
  return tr(STR_BT_SETTINGS_TITLE);
}

void BleSettingsActivity::showView(const View target) {
  {
    RenderLock lock(*this);
    view = target;
    learnAction = bleturner::Action::None;
    learnNote = nullptr;
    nav.reset();
  }
  refresh();
  requestUpdate();
}

void BleSettingsActivity::onBackButton() {
  if (learnAction != bleturner::Action::None) {
    learnAction = bleturner::Action::None;
    learnNote = nullptr;
    refresh();
    requestUpdate();
    return;
  }
  if (view == View::Menu) {
    finish();
    return;
  }
  if (view == View::Scan) bleturner::scan(0);
  showView(View::Menu);
}

uint32_t BleSettingsActivity::signature() const {
  const auto st = bleturner::status();
  return (st.running ? 1u : 0u) | (st.scanning ? 2u : 0u) | (st.connected ? 4u : 0u) | (st.connecting ? 8u : 0u) |
         (st.stopping ? 16u : 0u) | (SETTINGS.ble.enabled ? 32u : 0u) | (st.starting ? 64u : 0u) |
         (pairingPasskeyValid ? 128u : 0u) | static_cast<uint32_t>(bleturner::bondCount()) << 8 |
         static_cast<uint32_t>(bleturner::foundCount()) << 16 |
         (static_cast<uint32_t>(SETTINGS.ble.keyboard) & 0x3u) << 24;
}

void BleSettingsActivity::refresh() {
  RenderLock lock(*this);
  const auto st = bleturner::status();
  // A code belongs to a live attempt. Clear it before the status branches, so the stored
  // signature below describes what is actually rendered.
  if (!st.connecting) pairingPasskeyValid = false;
  char failure[48];
  char passkey[40];
  if (!anyModeEnabled() || st.stopping) {
    status = tr(STR_STATE_OFF);
  } else if (bleturner::takeConnectFailure(failure, sizeof(failure))) {
    pairingPasskeyValid = false;
    status = failure;
  } else if (pairingPasskeyValid) {
    snprintf(passkey, sizeof(passkey), tr(STR_BT_PASSKEY), static_cast<unsigned>(pairingPasskey));
    status = passkey;
  } else if (!st.running && st.starting) {
    status = tr(STR_BT_STARTING);
  } else if (!st.running) {
    status = tr(STR_BT_START_FAILED);
  } else if (st.connected) {
    status = bleturner::linked().name;
  } else if (st.connecting) {
    status = tr(STR_CONNECTING);
  } else if (st.scanning) {
    status = tr(STR_SCANNING);
  } else {
    status = tr(STR_STATE_ON);
  }

  // Labels first: the rows point into them.
  const uint8_t found = st.running ? bleturner::foundCount() : 0;
  const uint8_t bonds = st.running ? bleturner::bondCount() : 0;
  labels.clear();
  for (uint8_t i = 0; i < found; ++i) labels.emplace_back(bleturner::found(i).name);
  for (uint8_t i = 0; i < bonds; ++i) {
    const auto peer = bleturner::bond(i);
    labels.emplace_back(peer.name[0] != '\0' ? peer.name : peer.addr);
  }

  rows.clear();
  const auto add = [this](const char* label, const int16_t code, const bool enabled = true) -> fui::ListItem& {
    fui::ListItem row;
    row.label = label;
    row.actionValue = code;
    row.enabled = enabled;
    rows.push_back(row);
    return rows.back();
  };
  switch (view) {
    case View::Menu: {
      auto& enable = add(tr(STR_BT_PAGE_TURNER), static_cast<int16_t>(MenuAction::Enable));
      enable.subtitle = status.c_str();
      enable.toggle = true;
      enable.toggleChecked = SETTINGS.ble.enabled != 0;
      auto& keyboard = add(tr(STR_BT_KEYBOARD), static_cast<int16_t>(MenuAction::Keyboard));
      keyboard.value = keyboardModeLabel(SETTINGS.ble.keyboard);
      if (SETTINGS.ble.keyboard == bleturner::kKeyboardAi) keyboard.subtitle = tr(STR_BT_KEYBOARD_AI_HINT);
      add(tr(STR_BT_SCAN), static_cast<int16_t>(MenuAction::Scan), st.running);
      add(tr(STR_BT_PAIRED_REMOTES), static_cast<int16_t>(MenuAction::Paired), st.running);
      auto& mapping = add(tr(STR_BT_MAP_BUTTONS), static_cast<int16_t>(MenuAction::Mapping), st.connected);
      if (!st.connected) mapping.subtitle = tr(STR_BT_CONNECT_REMOTE);
      break;
    }
    case View::Scan:
      add(st.scanning ? tr(STR_BT_STOP_SCAN) : tr(STR_BT_SCAN), -1, st.running);
      for (uint8_t i = 0; i < found; ++i) add(labels[i].c_str(), i);
      if (found == 0) add(st.scanning ? tr(STR_SCANNING) : tr(STR_BT_NO_DEVICES), -1, false);
      break;
    case View::Paired:
      for (uint8_t i = 0; i < bonds; ++i) {
        auto& row = add(labels[found + i].c_str(), i);
        row.value = tr(STR_FORGET_BUTTON);
      }
      if (bonds == 0) add(tr(STR_BT_NO_REMOTES), -1, false);
      break;
    case View::Mapping: {
      const auto peer = bleturner::linked();
      const auto* table = bleturner::tableFor(SETTINGS.ble.remotes, SETTINGS.ble.remoteCount, peer.addr, peer.name);
      for (uint8_t i = 0; i < std::size(MAP_ACTIONS); ++i) {
        auto& row = add(I18N.get(MAP_LABELS[i]), i, st.connected && learnAction == bleturner::Action::None);
        bleturner::Binding binding;
        if (table && bleturner::find(*table, MAP_ACTIONS[i], binding)) {
          bleturner::formatCode(mappingValues[i], sizeof(mappingValues[i]), binding);
          if (binding & bleturner::kHoldBit) {
            const size_t used = strlen(mappingValues[i]);
            snprintf(mappingValues[i] + used, sizeof(mappingValues[i]) - used, " %s", tr(STR_BT_HOLD));
          }
          row.value = mappingValues[i];
        } else {
          row.value = tr(STR_NOT_SET);
        }
        if (!st.connected)
          row.subtitle = tr(STR_BT_CONNECT_REMOTE);
        else if (MAP_ACTIONS[i] == learnAction)
          row.subtitle = tr(STR_BT_PRESS_REMOTE);
        else if (i == 0)
          row.subtitle = learnNote;
      }
      break;
    }
  }
  if (nav.selected >= static_cast<int>(rows.size())) nav.selected = static_cast<int>(rows.size()) - 1;
  shownSignature = signature();
}

void BleSettingsActivity::activateIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(rows.size()) || !rows[index].enabled) return;
  nav.selected = index;
  app.clearTapFlash();
  const int16_t code = rows[index].actionValue;
  switch (view) {
    case View::Menu:
      switch (static_cast<MenuAction>(code)) {
        case MenuAction::Enable:
          pairingPasskeyValid = false;
          SETTINGS.ble.enabled = SETTINGS.ble.enabled ? 0 : 1;
          if (anyModeEnabled())
            bleturner::switchOn();
          else
            bleturner::switchOff();
          SETTINGS.saveToFile();
          break;
        case MenuAction::Keyboard:
          pairingPasskeyValid = false;
          SETTINGS.ble.keyboard = static_cast<uint8_t>((SETTINGS.ble.keyboard + 1) % 3);
          if (anyModeEnabled())
            bleturner::switchOn();
          else
            bleturner::switchOff();
          SETTINGS.saveToFile();
          requestUpdate();
          break;
        case MenuAction::Scan:
          bleturner::scan(SCAN_MS);
          showView(View::Scan);
          return;
        case MenuAction::Paired:
          showView(View::Paired);
          return;
        case MenuAction::Mapping:
          showView(View::Mapping);
          return;
      }
      break;
    case View::Scan:
      if (code < 0) {
        bleturner::scan(bleturner::status().scanning ? 0 : SCAN_MS);
      } else {
        const auto peer = bleturner::found(static_cast<uint8_t>(code));
        const std::string addr = peer.addr;
        const std::string name = peer.name;
        pairingPasskeyValid = false;
        bleturner::scan(0);
        bleturner::pair(addr.c_str(), name.c_str());
        showView(View::Menu);
        return;
      }
      break;
    case View::Paired: {
      const std::string addr = bleturner::bond(static_cast<uint8_t>(code)).addr;
      if (bleturner::forget(addr.c_str())) SETTINGS.saveToFile();
      break;
    }
    case View::Mapping:
      startLearning(code);
      break;
  }
  refresh();
  requestUpdate();
}

void BleSettingsActivity::startLearning(const int index) {
  if (index < 0 || index >= static_cast<int>(std::size(MAP_ACTIONS)) || !bleturner::status().connected) return;
  bleturner::Event ev;
  while (bleturner::pollEvent(ev)) {
  }  // presses from before the row was chosen are not the answer
  learnAction = MAP_ACTIONS[index];
  const auto peer = bleturner::linked();
  strncpy(learnAddr, peer.addr, sizeof(learnAddr) - 1);
  learnCode = 0;
  learnSinceMs = millis();
  learnNote = nullptr;
}

void BleSettingsActivity::stepLearning() {
  const auto peer = bleturner::linked();
  if (!bleturner::status().connected || strcmp(peer.addr, learnAddr) != 0) {
    learnAction = bleturner::Action::None;
    learnNote = tr(STR_BT_CONNECT_REMOTE);
    refresh();
    requestUpdate();
    return;
  }
  const auto action = learnAction;
  bleturner::Event ev;
  while (learnAction == action && bleturner::pollEvent(ev)) {
    if (ev.pressed) {
      learnCode = ev.code;
      learnPressMs = ev.atMs;
      learnSinceMs = millis();
    } else if (learnCode != 0 && ev.code == learnCode) {
      if (ev.wasRest) {
        learnCode = 0;  // the remote idling on a non-zero byte, not a button
      } else {
        // A button held past the reader's hold threshold is mapped as a hold, apart from its tap.
        keepLearned(ev.atMs - learnPressMs >= bleturner::kHoldMs);
      }
    }
  }
  if (learnAction == action) {
    // Allow the full learning window for a hold before falling back to a no-release tap.
    if (learnCode != 0 && millis() - learnSinceMs >= bleturner::kWaitMs) {
      keepLearned(false);
    } else if (learnCode == 0 && millis() - learnSinceMs >= bleturner::kWaitMs) {
      learnAction = bleturner::Action::None;
      learnNote = tr(STR_BT_NO_KEY);
    }
  }
  if (learnAction != action) {
    refresh();
    requestUpdate();
  }
}

void BleSettingsActivity::keepLearned(const bool hold) {
  // Preserve the remote's other bindings when changing the selected action.
  const auto peer = bleturner::linked();
  if (!bleturner::status().connected || strcmp(peer.addr, learnAddr) != 0) {
    learnAction = bleturner::Action::None;
    learnNote = tr(STR_BT_CONNECT_REMOTE);
    return;
  }
  bleturner::RemoteTable* table =
      bleturner::editableTable(SETTINGS.ble.remotes, SETTINGS.ble.remoteCount, peer.addr, peer.name);
  if (table == nullptr || !bleturner::learn(*table, learnAction, learnCode, hold)) {
    learnAction = bleturner::Action::None;
    learnNote = tr(STR_BT_KEYS_NOT_SAVED);
    return;
  }
  SETTINGS.saveToFile();
  learnCode = 0;
  learnSinceMs = millis();
  learnAction = bleturner::Action::None;
  learnNote = tr(STR_BT_MAPPING_SAVED);
}

void BleSettingsActivity::onRowLongPress(const int index) {
  if (view == View::Mapping) clearMapping(index);
}

void BleSettingsActivity::clearMapping(const int index) {
  if (index < 0 || index >= static_cast<int>(std::size(MAP_ACTIONS)) || learnAction != bleturner::Action::None) return;
  const auto action = MAP_ACTIONS[index];
  // The linked remote's slot for this action goes; a built-in default is copied out first, so it
  // does not come back. The page rows also drop the usage code learned before per-remote tables.
  if (bleturner::status().connected) {
    const auto peer = bleturner::linked();
    auto* table = bleturner::editableTable(SETTINGS.ble.remotes, SETTINGS.ble.remoteCount, peer.addr, peer.name);
    if (table != nullptr) bleturner::clearAction(*table, action);
  }
  if (action == bleturner::Action::NextPage) SETTINGS.ble.nextKeyUsage = bleturner::kUsageNone;
  if (action == bleturner::Action::PrevPage) SETTINGS.ble.prevKeyUsage = bleturner::kUsageNone;
  SETTINGS.saveToFile();
  learnNote = tr(STR_BT_MAPPING_CLEARED);
  refresh();
  requestUpdate();
}

void BleSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.rowProvider = [](void* ctx, const uint16_t index, fui::ListItem& item) {
    item = static_cast<BleSettingsActivity*>(ctx)->rows[index];
    // UiListActivity dispatches row indices; keep Bluetooth action codes in rows.
    item.actionValue = static_cast<int16_t>(index);
  };
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;  // physical buttons stay in loop()
  syncListViewport(screen, props);
  screen.list(props);
}
