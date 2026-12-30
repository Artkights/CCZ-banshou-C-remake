#pragma once

#include "game.hpp"
#include "win32_mainwindow.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace banshou {

// Business orchestration shared by the native window and its tests.
class Win32Business {
public:
  explicit Win32Business(Win32MainWindow &window) : window_(window) {}

  std::shared_ptr<MemorySession> session() const { return window_.session(); }
  EngineProfile profile() const { return window_.profile(); }

  void populateCatalogs();
  void refreshPeople();
  void loadPerson();
  void savePerson();
  void recalculatePerson();
  void connectBattlePerson();

  void refreshBattle(bool full = false);
  void loadBattle();
  void saveBattle();
  void reviveBattleUnit();
  void killBattleArea();
  void addBattleLock();
  void removeBattleLock();
  void runBattleLocks();
  void runAutoRevive();
  void applyGroupBuffs();
  void resetRuntimeState();
  void refreshBattleStrategy();

  void refreshWarehouse();
  void refreshWarehouseDetails();
  void loadWarehouseRecord();
  void loadConsumable();
  void saveWarehouse();
  void warehouseBulk(int action);
  // 保存后延迟复核：游戏可能在下一帧把 HP/状态写回。
  void verifyBattleAfterSave();

  void refreshEffects();
  void updateEffectLayout();
  void loadEffect();
  void saveEffect();

  void refreshVariables(int kind = -1);
  void saveVariable(int kind);
  void saveBooleanPage();
  void exportBooleanArchive();
  void importBooleanArchive();
  void showBooleanMenu(HWND controlWindow, POINT screenPoint);

  void loadDiy();
  void refreshDiy();
  void saveDiyValue();
  void openDiy();
  void saveDiy();
  void advanceDiyWindow();

  void refreshFatal();
  void loadFatal();
  void saveFatal();

  void refreshCurrentPage(int page);

private:
  struct LockedBattleUnit {
    size_t slot = 0;
    uint16_t dataId = 0xffff;
    uint32_t hp = 0, mp = 0;
  };
  Win32MainWindow &window_;
  mutable std::unordered_map<uint16_t, std::wstring> personNameCache_;
  mutable std::unordered_map<uint16_t, std::wstring> itemNameCache_;
  mutable std::vector<std::wstring> jobNameCache_;
  mutable bool jobNamesLoaded_ = false;
  // 必杀页原始人物字：Python 会保留未编辑的“空/非常规”编号，避免保存时
  // 把上一行残留的人物写进当前行。
  std::array<uint16_t, 5> fatalRaw_{};
  std::array<uint16_t, 5> fatalShown_{};
  bool fatalLoaded_ = false;
  bool battleVerifyPending_ = false;
  int battleVerifyPass_ = 0;
  size_t battleVerifySlot_ = 0;
  BattleRecord battleVerifyRecord_{};
  BattleState battleVerifyState_{};
  std::vector<LockedBattleUnit> locked_;
  std::map<std::pair<size_t, uint16_t>, std::chrono::steady_clock::time_point>
      autoReviveAttempts_;

  void loadPersonNames() const;
  void loadItemNames() const;
  std::vector<std::wstring> jobNames() const;
  void loadWarehouseGlobals();
  std::wstring personName(uint16_t id) const;
  std::wstring itemName(uint16_t id) const;
  std::wstring consumableName(uint16_t id) const;
  std::wstring nativeItemName(uint16_t id) const;
  std::wstring nativePersonName(uint16_t id) const;
};

std::wstring warehouseRowText(uint16_t item, uint32_t itemCount,
                              const std::wstring &name);

}  // namespace banshou
