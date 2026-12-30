#include "win32_business.hpp"

#include <commctrl.h>
#include "diy.hpp"
#include "image.hpp"
#include "platform.hpp"
#include "remote.hpp"
#include "variables.hpp"

#include <commdlg.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace banshou {
namespace {

constexpr size_t kPersonCount = 1024;
constexpr size_t kBattleCount = 250;

std::wstring fromUtf8(const std::string &value) { return wide(value); }

std::wstring gameText(const std::shared_ptr<MemorySession> &session,
                      uint32_t address, size_t width,
                      bool actualAddress = false) {
  return decodeGameText(actualAddress ? session->readActual(address, width)
                                      : session->read(address, width));
}

std::wstring legacyTableText(const Bytes &data, size_t offset, size_t width) {
  if (offset >= data.size())
    return {};
  const size_t count = std::min(width, data.size() - offset);
  const auto end = std::find(data.begin() + offset, data.begin() + offset + count,
                             uint8_t(0));
  const int length = int(end - (data.begin() + offset));
  if (length <= 0)
    return {};
  for (UINT codePage : {UINT(54936), UINT(936), UINT(CP_UTF8)}) {
    const int needed = MultiByteToWideChar(
        codePage, MB_ERR_INVALID_CHARS,
        reinterpret_cast<LPCCH>(data.data() + offset), length, nullptr, 0);
    if (!needed)
      continue;
    std::wstring out(size_t(needed), L'\0');
    MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS,
                        reinterpret_cast<LPCCH>(data.data() + offset), length,
                        out.data(), needed);
    return out;
  }
  return {};
}

std::wstring hexAddress(uint32_t value) {
  std::wostringstream stream;
  stream << L"0x" << std::hex << std::uppercase << value;
  return stream.str();
}

std::wstring hex6(uint32_t value) {
  std::wostringstream stream;
  stream << std::hex << std::uppercase << std::setw(6) << std::setfill(L'0')
         << value;
  return stream.str();
}

const char *const kPatchKeys[] = {
    "control_friendly", "control_all_factions", "control_no_ai",
    "control_move_after_wait", "control_move_255", "control_pass_through",
    "control_auto_return"};

}  // namespace

std::wstring warehouseRowText(uint16_t item, uint32_t itemCount,
                              const std::wstring &name) {
  if (item == 0xff)
    return L"空";
  if (item >= itemCount)
    return L"无效编号：" + std::to_wstring(item);
  return std::to_wstring(item) + L"：" + name;
}

std::wstring Win32Business::nativePersonName(uint16_t id) const {
  return personName(id);
}

std::wstring Win32Business::nativeItemName(uint16_t id) const {
  return itemName(id);
}

std::wstring Win32Business::personName(uint16_t id) const {
  if (personNameCache_.empty())
    loadPersonNames();
  const auto found = personNameCache_.find(id);
  return found == personNameCache_.end()
             ? L"人物" + std::to_wstring(id)
             : found->second;
}

std::wstring Win32Business::itemName(uint16_t id) const {
  if (itemNameCache_.empty())
    loadItemNames();
  const auto found = itemNameCache_.find(id);
  return found == itemNameCache_.end()
             ? L"物品" + std::to_wstring(id)
             : found->second;
}

std::wstring Win32Business::consumableName(uint16_t id) const {
  const auto profile = this->profile();
  const auto recordCount = profile.limit(
      "item_record_count", profile.limit("item_count", 255));
  if (id >= recordCount)
    return L"空闲";
  if (itemNameCache_.empty())
    loadItemNames();
  const auto found = itemNameCache_.find(id);
  if (found == itemNameCache_.end())
    return L"空闲";
  // loadItemNames fills missing rows with "物品N"; those are empty slots for
  // the consumable list, matching Python's "空闲" marker.
  if (found->second.rfind(L"物品", 0) == 0)
    return L"空闲";
  return found->second;
}

void Win32Business::loadPersonNames() const {
  personNameCache_.clear();
  auto session = this->session();
  if (!session)
    return;
  const auto profile = this->profile();
  const auto count =
      std::min<uint32_t>(profile.limit("person_count", 1024), 1024);
  uint32_t pointer = 0;
  try {
    pointer = session->u(profile.address("person_pointer", 0x004CEA00), 4);
  } catch (...) {
  }
  if (!pointer) {
    for (uint32_t i = 0; i < count; ++i)
      personNameCache_[uint16_t(i)] = L"人物" + std::to_wstring(i);
    return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    std::wstring name;
    try {
      name = gameText(
          session,
          checkedAddress(pointer, uint64_t(i) * 0x48 + 8, 8), 8);
    } catch (...) {
    }
    if (name.empty() || name == L"非法字符")
      name = L"人物" + std::to_wstring(i);
    personNameCache_[uint16_t(i)] = name;
  }
}

void Win32Business::loadItemNames() const {
  itemNameCache_.clear();
  auto session = this->session();
  if (!session)
    return;
  const auto profile = this->profile();
  const auto itemCount =
      std::min<uint32_t>(profile.limit("item_count", 255), 512);
  const auto recordCount =
      std::min<uint32_t>(profile.limit("item_record_count", itemCount), 512);
  const auto consumableNameCount = std::min<uint32_t>(
      profile.limit("consumable_ui_id_max", itemCount) + 1, recordCount);
  const auto nameCount =
      std::min<uint32_t>(std::max(itemCount, consumableNameCount), 512);
  const auto nameSize = profile.limit("item_name_size", 12);
  const auto root = parentPath(session->imagePath);
  Bytes dataFile, starFile;
  if (profile.version == EngineVersion::V64 ||
      profile.version == EngineVersion::V65 ||
      profile.version == EngineVersion::V66) {
    try {
      dataFile = readFile(root + L"\\Data.e5");
    } catch (...) {
    }
    try {
      starFile = readFile(root + L"\\Star.e5");
    } catch (...) {
    }
  }
  constexpr size_t kRowSize = 25;
  constexpr size_t kLowOffset = 33164;
  constexpr uint32_t kLowCount = 104;
  constexpr uint32_t kHighCount = 152;
  constexpr size_t kExtensionOffset = 3800;
  constexpr uint32_t kExtensionCount = 256;
  const auto readRow = [&](uint32_t id, Bytes &row) -> bool {
    const Bytes *source = nullptr;
    size_t offset = 0;
    if (id < kLowCount) {
      source = &dataFile;
      offset = kLowOffset + size_t(id) * kRowSize;
    } else if (id < kLowCount + kHighCount) {
      source = &starFile;
      offset = size_t(id - kLowCount) * kRowSize;
    } else if (id < kLowCount + kHighCount + kExtensionCount) {
      source = &starFile;
      offset = kExtensionOffset +
               size_t(id - kLowCount - kHighCount) * kRowSize;
    } else {
      return false;
    }
    if (offset > source->size() || kRowSize > source->size() - offset)
      return false;
    row.assign(source->begin() + offset, source->begin() + offset + kRowSize);
    return true;
  };
  for (uint32_t i = 0; i < nameCount; ++i) {
    Bytes row;
    if (!readRow(i, row))
      continue;
    auto name = legacyTableText(row, 0, std::min<size_t>(nameSize, 25));
    if (!name.empty() && name != L"非法字符")
      itemNameCache_[uint16_t(i)] = name;
  }
  const auto table = profile.address("item_table", 0);
  const auto stride = profile.limit("item_stride", 25);
  if (table && stride) {
    for (uint32_t i = 0; i < nameCount; ++i) {
      if (itemNameCache_.find(uint16_t(i)) != itemNameCache_.end())
        continue;
      try {
        auto name = gameText(
            session,
            checkedAddress(table, uint64_t(i) * stride, nameSize), nameSize);
        if (!name.empty() && name != L"非法字符")
          itemNameCache_[uint16_t(i)] = name;
      } catch (...) {
      }
    }
  }
  for (uint32_t i = 0; i < nameCount; ++i)
    if (itemNameCache_.find(uint16_t(i)) == itemNameCache_.end())
      itemNameCache_[uint16_t(i)] = L"物品" + std::to_wstring(i);
}

std::vector<std::wstring> Win32Business::jobNames() const {
  if (!jobNamesLoaded_) {
    jobNameCache_ = readJobNames(session(), profile());
    jobNamesLoaded_ = true;
  }
  return jobNameCache_;
}

void Win32Business::populateCatalogs() {
  auto session = this->session();
  if (!session)
    return;
  const auto profile = this->profile();
  loadPersonNames();
  loadItemNames();

  const auto personCount =
      std::min<uint32_t>(profile.limit("person_count", 1024), 1024);
  window_.clearControl(L"listview_data");
  for (uint32_t i = 0; i < personCount; ++i)
    window_.addList(L"listview_data",
                    std::to_wstring(i) + L"：" + personName(uint16_t(i)), i);
  if (window_.listCount(L"listview_data") > 0)
    SendMessageW(window_.control(L"listview_data"), LB_SETCURSEL, 0, 0);

  const bool extendedEffects = profile.limit("effect_stride", 8) >= 16;
  const wchar_t *personCombos[] = {
      L"war_input_1",     L"power_input_1_1", L"power_input_1_2",
      L"power_input_1_3", L"power_input_2_1", L"power_input_2_4",
      L"mk_input_1_1",    L"mk_input_1_3",    L"mk_input_1_5",
      L"mk_input_1_7",    L"mk_input_1_9"};
  for (const wchar_t *name : personCombos) {
    window_.clearControl(name);
    for (uint32_t i = 0; i < personCount; ++i)
      window_.addCombo(name,
                       std::to_wstring(i) + L"：" + personName(uint16_t(i)),
                       i);
    if (wcscmp(name, L"war_input_1") != 0)
      window_.addCombo(name, L"空", personCount);
  }
  if (extendedEffects) {
    // 6.6 扩展布局里 power_input_1_4 是第 4 个角色槽，不是兵种。
    window_.clearControl(L"power_input_1_4");
    for (uint32_t i = 0; i < personCount; ++i)
      window_.addCombo(L"power_input_1_4",
                       std::to_wstring(i) + L"：" + personName(uint16_t(i)),
                       i);
    window_.addCombo(L"power_input_1_4", L"空", personCount);
  }

  const auto itemCount =
      std::min<uint32_t>(profile.limit("item_count", 255), 255);
  const auto equipmentCount = std::min<uint32_t>(
      profile.limit("equipment_count", itemCount), 255);
  const wchar_t *equipmentCombos[] = {
      L"data_input_32",   L"data_input_35",   L"data_input_38",
      L"power_input_2_2", L"power_input_2_5", L"power_input_3_1",
      L"power_input_3_2", L"power_input_3_3", L"power_input_3_5",
      L"power_input_3_6", L"power_input_3_7"};
  for (const wchar_t *name : equipmentCombos) {
    window_.clearControl(name);
    for (uint32_t i = 0; i < equipmentCount; ++i)
      window_.addCombo(name,
                       std::to_wstring(i) + L"：" + itemName(uint16_t(i)), i);
    window_.addCombo(name, L"空", 0xff);
  }

  window_.clearControl(L"item_input_1");
  for (uint32_t i = 0; i < itemCount; ++i)
    window_.addCombo(L"item_input_1",
                     std::to_wstring(i) + L"：" + itemName(uint16_t(i)), i);
  window_.addCombo(L"item_input_1", L"空", 0xff);
  window_.setComboIndex(L"item_input_1", int(itemCount));

  const auto jobs = jobNames();
  window_.clearControl(L"data_input_31");
  for (size_t i = 0; i < jobs.size(); ++i)
    window_.addCombo(L"data_input_31", std::to_wstring(i) + L"：" + jobs[i],
                     i);
  // 与 Python 一致：人物页兵种下拉不追加“空”项。

  for (const wchar_t *name : {L"power_input_1_9", L"power_input_1_11"}) {
    window_.clearControl(name);
    for (size_t i = 0; i < jobs.size(); ++i)
      window_.addCombo(name, std::to_wstring(i) + L"：" + jobs[i], i);
    window_.addCombo(name, L"空", 0xff);
  }
  if (!extendedEffects) {
    // 旧版天赋页使用 power_input_1_4 作为兵种下拉。
    window_.clearControl(L"power_input_1_4");
    for (size_t i = 0; i < jobs.size(); ++i)
      window_.addCombo(L"power_input_1_4", std::to_wstring(i) + L"：" + jobs[i],
                       i);
    window_.addCombo(L"power_input_1_4", L"空", 0xff);
  }
  updateEffectLayout();
}

void Win32Business::refreshPeople() {
  auto session = this->session();
  if (!session)
    return;
  if (window_.listCount(L"listview_data") == 0) {
    const auto count = profile().limit("person_count", 1024);
    for (uint32_t id = 0; id < count && id < kPersonCount; ++id) {
      window_.addList(
          L"listview_data",
          std::to_wstring(id) + L"：" + personName(uint16_t(id)), id);
    }
    if (window_.listSelection(L"listview_data") < 0 &&
        window_.listCount(L"listview_data") > 0)
      SendMessageW(window_.control(L"listview_data"), LB_SETCURSEL, 0, 0);
  }
  loadPerson();
}

void Win32Business::loadPerson() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_data");
  if (!session || row < 0)
    return;
  const auto id = uint16_t(window_.listData(L"listview_data", row));
  const auto record = PersonService(session, profile()).read(id);
  const std::array<uint64_t, 38> values = {
      record.r,      record.s,          record.face,       record.strength,
      record.defense, record.intelligence, record.agility, record.luck,
      record.hp,     record.mp,         0,                 record.level,
      record.exp,    record.baseStats[0], record.baseStats[1],
      record.baseStats[2], record.baseStats[3], record.baseStats[4],
      record.appearance, record.retreat, record.merits[0], record.merits[1],
      record.merits[2], record.merits[3], record.merits[4], record.field28,
      record.field06, record.field44, record.field46, record.kills, 0, 0,
      record.weaponLevel, record.weaponExp, 0, record.armorLevel,
      record.armorExp, 0};
  for (size_t i = 0; i < values.size(); ++i) {
    const int index = int(i + 1);
    if (index == 11 || index == 31 || index == 32 || index == 35 ||
        index == 38)
      continue;
    window_.setText((L"data_input_" + std::to_wstring(index)).c_str(),
                    values[i]);
  }
  window_.setChecked(L"data_input_11", record.ours == 0);
  const auto select = [&](const wchar_t *name, uint64_t value) {
    if (!window_.selectComboData(name, value))
      window_.setComboIndex(name, -1);
  };
  select(L"data_input_31", record.job);
  select(L"data_input_32", record.weapon);
  select(L"data_input_35", record.armor);
  select(L"data_input_38", record.accessory);
  const bool meritAvailable = id < profile().limit("merit_count", 102);
  for (wchar_t suffix : {'1', '2', '3', '4', '5'}) {
    const std::wstring name = std::wstring(L"data_input_2") + suffix;
    window_.setEnabled(name.c_str(), meritAvailable);
    if (!meritAvailable)
      window_.setText(name.c_str(), L"");
  }
}

void Win32Business::savePerson() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_data");
  if (!session || row < 0)
    throw Error("未选择人物");
  const auto id = uint16_t(window_.listData(L"listview_data", row));
  auto record = PersonService(session, profile()).read(id);
  const auto get = [&](int index, uint64_t maximum) {
    return window_.number((L"data_input_" + std::to_wstring(index)).c_str(),
                          maximum, "人物字段");
  };
  record.r = uint16_t(get(1, 0xffff));
  record.s = uint16_t(get(2, 0xffff));
  record.face = uint16_t(get(3, 0xffff));
  record.strength = uint16_t(get(4, 0xffff));
  record.defense = uint16_t(get(5, 0xffff));
  record.intelligence = uint16_t(get(6, 0xffff));
  record.agility = uint16_t(get(7, 0xffff));
  record.luck = uint16_t(get(8, 0xffff));
  record.hp = uint32_t(get(9, UINT32_MAX));
  const bool expanded = profile().is66() ||
                        profile().version == EngineVersion::V64 ||
                        profile().version == EngineVersion::V65 ||
                        profile().version == EngineVersion::V63MP;
  record.mp = uint16_t(get(10, expanded ? 0xffff : 0xff));
  record.ours = mergeOursFlag(record.ours,
                              window_.checked(L"data_input_11"));
  record.level = uint8_t(get(12, 0xff));
  record.exp = uint8_t(get(13, 0xff));
  for (size_t i = 0; i < record.baseStats.size(); ++i)
    record.baseStats[i] = uint8_t(get(14 + int(i), 0xff));
  record.appearance = uint8_t(get(19, 0xff));
  record.retreat = uint8_t(get(20, 0xff));
  if (id < profile().limit("merit_count", 102))
    for (size_t i = 0; i < record.merits.size(); ++i)
      record.merits[i] = uint16_t(get(21 + int(i), 0xffff));
  record.field28 = uint8_t(get(26, 0xff));
  record.field06 = uint16_t(get(27, 0xffff));
  record.field44 = uint16_t(get(28, 0xffff));
  record.field46 = uint16_t(get(29, 0xffff));
  record.kills = uint16_t(get(30, 0xffff));
  record.weaponLevel = uint8_t(get(33, 0xff));
  record.weaponExp = uint8_t(get(34, 0xff));
  record.armorLevel = uint8_t(get(36, 0xff));
  record.armorExp = uint8_t(get(37, 0xff));
  const auto comboOrKeep = [&](const wchar_t *name, uint8_t current) {
    const auto value = window_.comboData(name, 0xffff);
    return value > 0xff ? current : uint8_t(value);
  };
  record.job = comboOrKeep(L"data_input_31", record.job);
  record.weapon = comboOrKeep(L"data_input_32", record.weapon);
  record.armor = comboOrKeep(L"data_input_35", record.armor);
  record.accessory = comboOrKeep(L"data_input_38", record.accessory);

  if (profile().version == EngineVersion::V64 ||
      profile().version == EngineVersion::V65 ||
      profile().version == EngineVersion::V66) {
    const auto equipmentEnd = profile().limit("equipment_count", 150) - 1;
    const auto validate = [&](uint8_t item, uint32_t first, uint32_t last,
                              const char *label) {
      if (item != 0xff && (item < first || item > last))
        throw Error(std::string(label) + "不能使用消耗品或其他类别物品");
    };
    validate(record.weapon, 0, std::min<uint32_t>(69, equipmentEnd), "武器");
    validate(record.armor, 70, std::min<uint32_t>(108, equipmentEnd), "防具");
    validate(record.accessory, 109, equipmentEnd, "辅助");
  }
  PersonService(session, profile()).write(id, record);
  loadPerson();
  window_.setStatus(L"人物已保存");
}

void Win32Business::recalculatePerson() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_data");
  if (!session || row < 0)
    throw Error("未选择人物");
  const auto id = window_.listData(L"listview_data", row);
  auto profileValue = profile();
  const auto base =
      session->u(profileValue.address("person_pointer", 0x004CEA00), 4);
  const auto address = checkedAddress(base, uint64_t(id) * 0x48, 0x48);
  const auto before = session->read(address, 0x48);
  const auto meritBase = profileValue.address("merit", 0x00508000);
  const auto meritCount = profileValue.limit("merit_count", 102);
  const auto meritAddress = checkedAddress(meritBase, uint64_t(id) * 10, 10);
  const bool hasMerit = id < meritCount;
  const auto meritBefore =
      hasMerit ? session->read(meritAddress, 10) : Bytes();
  RemoteServices(session, profileValue).recalculate(address);
  const auto after = session->read(address, 0x48);
  std::vector<std::string> changed;
  const struct Range {
    size_t begin, end;
    const char *label;
  } ranges[] = {{0x1B, 0x21, "HP/MP"},
                {0x21, 0x26, "基础五维"},
                {0x2B, 0x2C, "兵种"},
                {0x2C, 0x2D, "等级"}};
  for (const auto &range : ranges)
    if (!std::equal(before.begin() + range.begin, before.begin() + range.end,
                    after.begin() + range.begin))
      changed.push_back(range.label);
  if (before[0x2D] != after[0x2D] &&
      !(before[0x2C] >= 60 && after[0x2D] == 0xff))
    changed.push_back("经验");
  if (hasMerit && session->read(meritAddress, 10) != meritBefore)
    changed.push_back("功勋");
  loadPerson();
  if (!changed.empty()) {
    std::string message = "人物能力重算意外修改了";
    for (size_t i = 0; i < changed.size(); ++i) {
      if (i)
        message += "、";
      message += changed[i];
    }
    throw Error(message);
  }
  window_.setStatus(L"人物能力已重新计算");
}


namespace {
size_t selectedSlot(const Win32MainWindow &window, const wchar_t *listName) {
  const int row = window.listSelection(listName);
  return row < 0 ? SIZE_MAX : size_t(window.listData(listName, row));
}

bool expandedHealth(const std::shared_ptr<MemorySession> &session,
                    const EngineProfile &profile) {
  return profile.is66() ||
         ((profile.version == EngineVersion::V64 ||
           profile.version == EngineVersion::V65) &&
          session->u(0x004240CA, 1, false) == 0xfc);
}
}  // namespace

void Win32Business::refreshBattle(bool full) {
  auto session = this->session();
  if (!session)
    return;
  (void)full;
  const auto profile = this->profile();
  const auto ours = profile.limit("battle_ours", 20);
  const auto friends = profile.limit("battle_friends", 40);
  const auto enemies = profile.limit("battle_enemies", 190);
  const bool showOurs = window_.checked(L"war_kind_1");
  const bool showFriends = window_.checked(L"war_kind_2");
  const bool showEnemies = window_.checked(L"war_kind_3");
  const size_t selected = selectedSlot(window_, L"listview_war");
  window_.clearControl(L"listview_war");
  BattleService battle(session, profile);
  int restoreRow = -1;
  const uint32_t total = std::min<uint32_t>(ours + friends + enemies, kBattleCount);
  for (uint32_t slot = 0; slot < total; ++slot) {
    const auto record = battle.read(slot);
    if (record.dataId == 0xffff)
      continue;
    // Python filters by the unit's faction byte, not by the slot range.
    if (!((showOurs && record.faction == 0) ||
          (showFriends && record.faction == 1) ||
          (showEnemies && record.faction >= 2)))
      continue;
    const int row = window_.addList(L"listview_war",
                                    std::to_wstring(record.displaySlot) + L"/" +
                                        std::to_wstring(record.dataId) + L"：" +
                                        personName(record.dataId),
                                    slot);
    if (slot == selected)
      restoreRow = row;
  }
  if (window_.listCount(L"listview_war") > 0)
    SendMessageW(window_.control(L"listview_war"), LB_SETCURSEL,
                 WPARAM(restoreRow >= 0 ? restoreRow : 0), 0);
  loadBattle();
}

void Win32Business::refreshBattleStrategy() {
  const bool ours = window_.checked(L"war_kind_1");
  const int strategy = window_.comboIndex(L"war_input_11");
  const bool target = strategy == 3 || strategy == 5;
  for (const wchar_t *name : {L"war_11", L"war_input_11", L"war_13",
                              L"war_input_13", L"war_14", L"war_input_14",
                              L"war_36", L"war_input_36", L"war_37",
                              L"war_input_37"})
    window_.setVisible(name, !ours);
  window_.setVisible(L"war_12", !ours && target);
  window_.setVisible(L"war_input_12", !ours && target);
}

void Win32Business::loadBattle() {
  auto session = this->session();
  const size_t slot = selectedSlot(window_, L"listview_war");
  if (!session || slot == SIZE_MAX)
    return;
  const auto profile = this->profile();
  const auto total = profile.limit("battle_ours", 20) +
                     profile.limit("battle_friends", 40) +
                     profile.limit("battle_enemies", 190);
  BattleService battle(session, profile);
  const auto record = battle.read(slot);
  window_.selectComboData(L"war_input_1", record.dataId);
  window_.setText(L"war_input_2", record.hp);
  window_.setText(L"war_input_3", record.mp);
  window_.setText(L"war_input_4", record.sp);
  const bool expanded = expandedHealth(session, profile);
  for (int i = 0; i < 4; ++i) {
    const std::wstring digit = L"war_input_" + std::to_wstring(51 + i);
    const std::wstring box = L"war_input_" + std::to_wstring(5 + i);
    window_.setVisible(digit.c_str(), expanded);
    window_.setVisible(box.c_str(), !expanded);
    if (expanded)
      window_.setText(digit.c_str(), (record.health >> (i * 2)) & 3);
    else
      window_.setChecked(box.c_str(), (record.health & (2u << i)) != 0);
  }
  window_.setText(L"war_input_9", record.x);
  window_.setText(L"war_input_10", record.y);
  window_.setChecked(L"war_input_15", (record.action & 6) != 0);
  window_.setComboIndex(L"war_input_16", 0);
  const wchar_t *buffCombos[] = {L"war_input_17", L"war_input_18",
                                 L"war_input_19", L"war_input_20",
                                 L"war_input_21", L"war_input_22"};
  for (size_t i = 0; i < 6; ++i)
    window_.setComboIndex(buffCombos[i],
                          record.buffs[i] < 3 ? 0 : (record.buffs[i] == 3 ? 1 : 2));
  window_.setComboIndex(L"war_input_23", 0);

  int strategy = 0;
  if (record.ai == 1) strategy = 1;
  else if (record.ai == 2) strategy = 2;
  else if (record.ai == 0) strategy = record.targetSlot == 0xff ? 4 : 3;
  else if (record.ai == 4) strategy = record.targetSlot == 0xff ? 6 : 5;
  window_.setComboIndex(L"war_input_11", strategy);
  window_.setText(L"war_input_13", record.strategyX);
  window_.setText(L"war_input_14", record.strategyY);
  window_.setText(L"war_input_36", record.targetX);
  window_.setText(L"war_input_37", record.targetY);

  window_.clearControl(L"war_input_12");
  int targetIndex = -1;
  for (uint32_t i = 0; i < total; ++i) {
    const auto candidate = battle.read(i);
    if (candidate.dataId == 0xffff)
      continue;
    const int row = window_.addCombo(
        L"war_input_12",
        std::to_wstring(candidate.displaySlot) + L"：" +
            personName(candidate.dataId),
        i);
    if (i == record.targetSlot)
      targetIndex = row;
  }
  window_.setComboIndex(L"war_input_12", targetIndex >= 0 ? targetIndex : 0);
  refreshBattleStrategy();
  window_.setText(L"war_input_38", record.field22);
  window_.setText(L"war_input_39", record.field23);
  const wchar_t *expandedEdits[] = {L"war_input_40", L"war_input_44",
                                    L"war_input_41", L"war_input_45",
                                    L"war_input_42", L"war_input_43"};
  const auto stride = profile.limit("battle_stride", profile.is66() ? 0x30 : 0x24);
  for (size_t i = 0; i < 6; ++i) {
    window_.setText(expandedEdits[i], record.expanded[i]);
    window_.setEnabled(expandedEdits[i], stride > 0x24 + i * 2);
  }
  window_.setChecked(L"war_input_46", record.ai == 7);

  const auto state = BattleStateService(session, profile).read();
  window_.setText(L"war_input_24", state.turnLimit);
  window_.setText(L"war_input_25", state.currentTurn);
  window_.setText(L"war_input_26", state.nextScenario);
  window_.setComboIndex(L"war_input_27", state.weather);
  const bool revivable = record.dataId != 0xffff && record.hp == 0 &&
                         record.visibility == 3;
  window_.setEnabled(L"war_life", revivable);
  window_.setEnabled(L"war_input_9", revivable);
  window_.setEnabled(L"war_input_10", revivable);
  const bool friendFaction = window_.checked(L"war_kind_2");
  window_.setVisible(L"war_46", friendFaction);
  window_.setVisible(L"war_input_46", friendFaction);
}

void Win32Business::saveBattle() {
  auto session = this->session();
  const size_t slot = selectedSlot(window_, L"listview_war");
  if (!session || slot == SIZE_MAX)
    throw Error("未选择战场单位");
  const auto profile = this->profile();
  auto service = BattleService(session, profile);
  const bool fullSave =
      (session->u(checkedAddress(profile.address("save_state", 0x004B0770), 6, 1),
                  1) &
       1) != 0;
  auto record = service.read(slot);
  const bool directionRequested = window_.comboIndex(L"war_input_16") > 0;
  if (window_.comboIndex(L"war_input_1") >= 0)
    record.dataId =
        uint16_t(window_.comboData(L"war_input_1", record.dataId));
  record.hp = uint32_t(window_.number(L"war_input_2", UINT32_MAX, "当前HP"));
  record.mp = uint32_t(window_.number(L"war_input_3", UINT32_MAX, "当前MP"));
  record.sp = uint8_t(window_.number(L"war_input_4", 0xff, "当前SP"));
  record.x = uint8_t(window_.number(L"war_input_9", 0xff, "X坐标"));
  record.y = uint8_t(window_.number(L"war_input_10", 0xff, "Y坐标"));
  record.action = mergeActionFlag(record.action,
                                  window_.checked(L"war_input_15"));
  if (window_.comboIndex(L"war_input_16") > 0)
    record.direction = uint8_t(window_.comboIndex(L"war_input_16") - 1);

  const bool expanded = expandedHealth(session, profile);
  if (expanded) {
    record.health = 0;
    for (int i = 0; i < 4; ++i) {
      const std::wstring digit = L"war_input_" + std::to_wstring(51 + i);
      record.health |= uint8_t((window_.number(digit.c_str(), 3, "健康状态") & 3)
                               << (i * 2));
    }
  } else {
    record.health = mergeLegacyHealth(
        record.health, window_.checked(L"war_input_5"),
        window_.checked(L"war_input_6"), window_.checked(L"war_input_7"),
        window_.checked(L"war_input_8"));
  }
  const wchar_t *buffCombos[] = {L"war_input_17", L"war_input_18",
                                 L"war_input_19", L"war_input_20",
                                 L"war_input_21", L"war_input_22"};
  static const uint8_t buffValues[] = {1, 3, 6};
  for (size_t i = 0; i < 6; ++i)
    record.buffs[i] =
        buffValues[std::clamp(window_.comboIndex(buffCombos[i]), 0, 2)];
  if (window_.comboIndex(L"war_input_23") > 0) {
    const auto all = buffValues[std::clamp(
        window_.comboIndex(L"war_input_23") - 1, 0, 2)];
    record.buffs.fill(all);
  }
  if (!window_.checked(L"war_kind_1")) {
    record.strategyX = uint8_t(window_.number(L"war_input_13", 0xff, "方针X"));
    record.strategyY = uint8_t(window_.number(L"war_input_14", 0xff, "方针Y"));
    record.targetX = uint8_t(window_.number(L"war_input_36", 0xff, "目标X"));
    record.targetY = uint8_t(window_.number(L"war_input_37", 0xff, "目标Y"));
    static const uint8_t aiValues[] = {3, 1, 2, 0, 0, 4, 4};
    const int strategy = std::clamp(window_.comboIndex(L"war_input_11"), 0, 6);
    record.ai = aiValues[strategy];
    if (strategy == 3 || strategy == 5) {
      if (window_.comboIndex(L"war_input_12") >= 0)
        record.targetSlot = uint8_t(window_.comboData(L"war_input_12", 0));
    } else if (strategy == 4 || strategy == 6) {
      record.targetSlot = 0xff;
    }
    if (window_.checked(L"war_kind_2") && window_.checked(L"war_input_46"))
      record.ai = 7;
  }
  record.field22 = uint8_t(window_.number(L"war_input_38", 0xff, "字段22"));
  record.field23 = uint8_t(window_.number(L"war_input_39", 0xff, "字段23"));
  const wchar_t *expandedEdits[] = {L"war_input_40", L"war_input_44",
                                    L"war_input_41", L"war_input_45",
                                    L"war_input_42", L"war_input_43"};
  for (size_t i = 0; i < 6; ++i) {
    const HWND handle = window_.control(expandedEdits[i]);
    if (IsWindowEnabled(handle))
      record.expanded[i] =
          uint8_t(window_.number(expandedEdits[i], 0xff, "战场扩展字段"));
  }
  auto state = BattleStateService(session, profile).read();
  state.turnLimit = uint8_t(window_.number(L"war_input_24", 0xff, "回合上限"));
  state.currentTurn = uint8_t(window_.number(L"war_input_25", 0xff, "当前回合"));
  state.nextScenario = uint8_t(window_.number(L"war_input_26", 128, "下一关"));
  state.weather = uint8_t(std::clamp(window_.comboIndex(L"war_input_27"), 0, 4));

  if (!fullSave) {
    service.write(slot, record);
    refreshBattle(true);
    window_.refreshAttachedWindow();
    window_.setStatus(
        L"当前非完整战场状态，仅保存 HP/MP；其余字段未写入");
    return;
  }
  service.writePage(slot, record, state);
  if (directionRequested) {
    try {
      RemoteServices(session, profile).changeDirection(record.direction,
                                                       record.dataId);
    } catch (const std::exception &error) {
      // Python onTurn falls back to writing the direction byte when the
      // verified turn-refresh entry is unavailable.  The data page is already
      // committed, so do not report the whole save as failed.
      BattleService(session, profile).writeDirection(slot, record.direction);
      window_.setStatus(L"战场已保存；转向入口不可用，已仅写入方向字段：" +
                        wide(error.what()));
    }
  }

  // 记录本次意图，延迟复核：游戏可能在下一帧把 HP/状态写回。
  battleVerifyPending_ = true;
  battleVerifyPass_ = 1;
  battleVerifySlot_ = slot;
  battleVerifyRecord_ = record;
  battleVerifyState_ = state;
  applyGroupBuffs();
  refreshBattle(true);
  window_.refreshAttachedWindow();
  window_.setStatus(L"战场记录已保存，正在复核…");
  SetTimer(window_.handle(), 5, 800, nullptr);
}

void Win32Business::verifyBattleAfterSave() {
  if (!battleVerifyPending_)
    return;
  if (battleVerifyPass_ == 1) {
    // 第一次复核只等待，第二次才判定；游戏可能在 1-2 秒内回写。
    battleVerifyPass_ = 2;
    SetTimer(window_.handle(), 5, 1600, nullptr);
    return;
  }
  battleVerifyPending_ = false;
  battleVerifyPass_ = 0;
  auto session = this->session();
  if (!session)
    return;
  std::vector<std::wstring> reverted;
  const auto note = [&](bool same, const wchar_t *label) {
    if (!same)
      reverted.push_back(label);
  };
  try {
    BattleService service(session, profile());
    const auto after = service.read(battleVerifySlot_);
    note(after.dataId == battleVerifyRecord_.dataId, L"角色");
    note(after.hp == battleVerifyRecord_.hp, L"HP");
    note(after.mp == battleVerifyRecord_.mp, L"MP");
    note(after.sp == battleVerifyRecord_.sp, L"SP");
    note(after.health == battleVerifyRecord_.health, L"健康");
    note(after.action == battleVerifyRecord_.action, L"行动");
    note(after.ai == battleVerifyRecord_.ai, L"AI");
    note(after.direction == battleVerifyRecord_.direction, L"方向");
    const auto afterState = BattleStateService(session, profile()).read();
    note(afterState.turnLimit == battleVerifyState_.turnLimit, L"回合上限");
    note(afterState.currentTurn == battleVerifyState_.currentTurn, L"当前回合");
    note(afterState.weather == battleVerifyState_.weather, L"天气");
    note(afterState.nextScenario == battleVerifyState_.nextScenario, L"下一关");
    // 复核阶段不再刷新页面，避免把用户在等待期间的新编辑覆盖掉。
    window_.refreshAttachedWindow();
  } catch (const std::exception &error) {
    window_.setStatus(L"战场保存复核失败：" + wide(error.what()));
    return;
  }
  std::wstring message = L"战场记录已保存并复核一致";
  if (!reverted.empty()) {
    message = L"已写入，但游戏回写：";
    for (size_t i = 0; i < reverted.size(); ++i) {
      if (i)
        message += L"、";
      message += reverted[i];
    }
  }
  message += L"；永久属性请到人物页";
  window_.setStatus(message);
}

void Win32Business::applyGroupBuffs() {
  auto session = this->session();
  if (!session)
    return;
  const auto profile = this->profile();
  const int faction = std::clamp(window_.comboIndex(L"war_input_28"), 0, 2);
  const auto ours = profile.limit("battle_ours", 20);
  const auto friends = profile.limit("battle_friends", 40);
  const auto enemies = profile.limit("battle_enemies", 190);
  const uint32_t first =
      faction == 0 ? 0 : (faction == 1 ? ours : ours + friends);
  const uint32_t last =
      faction == 0 ? ours
                   : (faction == 1 ? ours + friends : ours + friends + enemies);
  const wchar_t *combos[] = {L"war_input_29", L"war_input_30",
                             L"war_input_31", L"war_input_32",
                             L"war_input_33", L"war_input_34"};
  BattleStateService service(session, profile);
  const int all = window_.comboIndex(L"war_input_35");
  for (size_t i = 0; i < 6; ++i) {
    const int choice = all > 0 ? all : window_.comboIndex(combos[i]);
    if (choice > 0)
      service.applyGroupBuff(first, last, i, 2 * choice - 1);
    window_.setComboIndex(combos[i], 0);
  }
  window_.setComboIndex(L"war_input_35", 0);
}

void Win32Business::reviveBattleUnit() {
  auto session = this->session();
  const size_t slot = selectedSlot(window_, L"listview_war");
  if (!session || slot == SIZE_MAX)
    throw Error("未选择战场单位");
  auto profileValue = profile();
  auto service = BattleService(session, profileValue);
  auto record = service.read(slot);
  if (record.dataId == 0xffff || record.hp || record.visibility != 3)
    throw Error("当前单位不可复活");
  const int directionIndex = window_.comboIndex(L"war_input_16");
  const uint8_t direction =
      directionIndex == 0 ? record.direction : uint8_t(directionIndex - 1);
  const auto x = uint32_t(window_.number(L"war_input_9", 0xff, "复活X坐标"));
  const auto y = uint32_t(window_.number(L"war_input_10", 0xff, "复活Y坐标"));
  if (direction > 3)
    throw Error("复活方向必须在 0..3 范围内");
  const auto beforeId = record.dataId;
  // Python disables the button only while the remote call is in flight and
  // restores its previous state in a finally block.
  const bool wasEnabled = window_.enabled(L"war_life");
  window_.setEnabled(L"war_life", false);
  try {
    RemoteServices(session, profileValue)
        .revive(direction, x, y, record.dataId);
    const auto after = BattleService(session, profileValue).read(slot);
    if (after.dataId != beforeId)
      throw Error("复活后 Data ID 发生变化");
    if (after.hp == 0 && after.visibility == 3)
      throw Error("远程调用完成但槽位仍为死亡状态");
    refreshBattle(true);
  } catch (...) {
    window_.setEnabled(L"war_life", wasEnabled);
    throw;
  }
  window_.setEnabled(L"war_life", wasEnabled);
  window_.setStatus(L"战场单位已复活");
}

void Win32Business::killBattleArea() {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  const auto x1 = window_.number(L"war_input_47", 0xff, "区域X1");
  const auto y1 = window_.number(L"war_input_48", 0xff, "区域Y1");
  const auto x2 = window_.number(L"war_input_49", 0xff, "区域X2");
  const auto y2 = window_.number(L"war_input_50", 0xff, "区域Y2");
  if (x1 > x2 || y1 > y2)
    throw Error("区域坐标必须从小到大");
  auto profileValue = profile();
  const auto first = profileValue.limit("battle_ours", 20) +
                     profileValue.limit("battle_friends", 40);
  const auto last = first + profileValue.limit("battle_enemies", 190);
  BattleService service(session, profileValue);
  std::vector<std::pair<size_t, BattleRecord>> rows;
  for (size_t slot = first; slot < last && slot < kBattleCount; ++slot) {
    auto record = service.read(slot);
    if (record.dataId == 0xffff || record.visibility < 2 ||
        record.faction < 2)
      continue;
    if (record.x >= x1 && record.x <= x2 && record.y >= y1 && record.y <= y2) {
      record.hp = 0;
      rows.emplace_back(slot, record);
    }
  }
  service.writeRows(rows);
  refreshBattle(true);
  window_.setStatus(L"区域灭敌完成");
}

void Win32Business::connectBattlePerson() {
  auto session = this->session();
  const size_t slot = selectedSlot(window_, L"listview_war");
  if (!session || slot == SIZE_MAX)
    throw Error("未选择战场单位");
  const auto record = BattleService(session, profile()).read(slot);
  if (record.dataId == 0xffff)
    throw Error("当前战场单位没有关联人物");
  const auto count = window_.listCount(L"listview_data");
  for (int row = 0; row < count; ++row) {
    if (window_.listData(L"listview_data", row) == record.dataId) {
      SendMessageW(window_.control(L"listview_data"), LB_SETCURSEL, WPARAM(row), 0);
      window_.showPage(1);
      window_.setStatus(L"已连接人物 " + std::to_wstring(record.dataId));
      return;
    }
  }
  throw Error("人物列表中没有找到该编号");
}

void Win32Business::addBattleLock() {
  auto session = this->session();
  const size_t slot = selectedSlot(window_, L"listview_war");
  if (!session || slot == SIZE_MAX)
    throw Error("未选择战场单位");
  if (std::any_of(locked_.begin(), locked_.end(),
                  [slot](const LockedBattleUnit &item) {
                    return item.slot == slot;
                  }))
    return;
  auto profileValue = profile();
  const auto record = BattleService(session, profileValue).read(slot);
  if (record.dataId == 0xffff)
    throw Error("当前槽位为空，不能锁定");
  locked_.push_back({slot, record.dataId, record.hp, record.mp});
  const int row = window_.addList(
      L"listview_war_2",
      L"槽" + std::to_wstring(slot) + L" " + personName(record.dataId) +
          L" HP=" + std::to_wstring(record.hp) + L" MP=" +
          std::to_wstring(record.mp),
      slot);
  if (row >= 0)
    window_.setListData(L"listview_war_2", row, slot);
  SetTimer(window_.handle(), 3, 1000, nullptr);
  window_.setStatus(L"已增加锁定");
}

void Win32Business::removeBattleLock() {
  const int row = window_.listSelection(L"listview_war_2");
  if (row < 0)
    return;
  const size_t slot = size_t(window_.listData(L"listview_war_2", row));
  locked_.erase(std::remove_if(locked_.begin(), locked_.end(),
                               [slot](const LockedBattleUnit &item) {
                                 return item.slot == slot;
                               }),
                locked_.end());
  SendMessageW(window_.control(L"listview_war_2"), LB_DELETESTRING, WPARAM(row), 0);
  window_.setStatus(L"已移除锁定");
}

void Win32Business::runBattleLocks() {
  auto session = this->session();
  if (!session || !session->alive()) {
    return;
  }
  auto profileValue = profile();
  const auto base = profileValue.address("battle_units", 0x004A7B20);
  const auto stride =
      profileValue.limit("battle_stride", profileValue.is66() ? 0x30 : 0x24);
  std::vector<CompareWriteEntry> entries;
  for (auto it = locked_.begin(); it != locked_.end();) {
    const auto record = BattleService(session, profileValue).read(it->slot);
    if (record.dataId != it->dataId) {
      it = locked_.erase(it);
      continue;
    }
    const auto address =
        checkedAddress(base, uint64_t(it->slot) * stride, stride);
    auto original = session->read(address, stride);
    auto replacement = original;
    putNumber(replacement, 0x10, 4, it->hp);
    putNumber(replacement, 0x14, 4, it->mp);
    if (replacement != original)
      entries.push_back({address, std::move(original), std::move(replacement),
                         false, false});
    ++it;
  }
  if (!entries.empty())
    session->guardedCompareExchangeTransaction(entries);
  for (int row = window_.listCount(L"listview_war_2") - 1; row >= 0; --row) {
    const size_t slot = size_t(window_.listData(L"listview_war_2", row));
    if (std::none_of(locked_.begin(), locked_.end(),
                     [slot](const LockedBattleUnit &item) {
                       return item.slot == slot;
                     }))
      SendMessageW(window_.control(L"listview_war_2"), LB_DELETESTRING,
                   WPARAM(row), 0);
  }
  if (locked_.empty())
    return;
}

void Win32Business::runAutoRevive() {
  auto session = this->session();
  if (!session || !session->alive()) {
    KillTimer(window_.handle(), 4);
    window_.setChecked(L"checkBox_9", false);
    return;
  }
  auto profileValue = profile();
  BattleService battle(session, profileValue);
  const auto now = std::chrono::steady_clock::now();
  for (auto it = autoReviveAttempts_.begin();
       it != autoReviveAttempts_.end();) {
    if (now - it->second > std::chrono::seconds(2))
      it = autoReviveAttempts_.erase(it);
    else
      ++it;
  }
  const auto ours = profileValue.limit("battle_ours", 20);
  for (uint32_t slot = 0; slot < ours && slot < kBattleCount; ++slot) {
    const auto record = battle.read(slot);
    for (auto it = autoReviveAttempts_.begin();
         it != autoReviveAttempts_.end();) {
      if (it->first.first == slot && it->first.second != record.dataId)
        it = autoReviveAttempts_.erase(it);
      else
        ++it;
    }
    const auto key = std::make_pair(size_t(slot), record.dataId);
    if (record.dataId == 0xffff || record.hp != 0 || record.visibility != 3) {
      autoReviveAttempts_.erase(key);
      continue;
    }
    if (autoReviveAttempts_.find(key) != autoReviveAttempts_.end())
      continue;
    autoReviveAttempts_[key] = now;
    RemoteServices(session, profileValue)
        .revive(record.direction, record.x, record.y, record.dataId);
    const auto after = battle.read(slot);
    if (after.dataId != record.dataId)
      throw Error("自动复活后 Data ID 发生变化");
    if (after.hp == 0 && after.visibility == 3)
      throw Error("自动复活调用完成但槽位仍为死亡状态");
    window_.setStatus(L"自动复活成功：槽位 " + std::to_wstring(slot) +
                      L" Data ID=" + std::to_wstring(record.dataId));
  }
}

void Win32Business::resetRuntimeState() {
  locked_.clear();
  autoReviveAttempts_.clear();
  jobNameCache_.clear();
  jobNamesLoaded_ = false;
  fatalRaw_.fill(0xffff);
  fatalShown_.fill(0xffff);
  fatalLoaded_ = false;
  battleVerifyPending_ = false;
  battleVerifyPass_ = 0;
}


void Win32Business::refreshWarehouse() {
  auto session = this->session();
  if (!session)
    return;
  auto profileValue = profile();
  WarehouseService service(session, profileValue);
  const auto itemCount = profileValue.limit("item_count", 255);
  const int oldWarehouse = window_.listSelection(L"listview_item");
  const int oldConsumable = window_.listSelection(L"listview_item_2");
  const auto records = service.readRecords(200);
  window_.clearControl(L"listview_item");
  for (size_t slot = 0; slot < records.size(); ++slot) {
    const auto &record = records[slot];
    window_.addList(L"listview_item",
                    warehouseRowText(record.item, itemCount,
                                     nativeItemName(record.item)),
                    slot);
  }
  if (window_.listCount(L"listview_item") > 0)
    SendMessageW(window_.control(L"listview_item"), LB_SETCURSEL,
                 WPARAM(std::clamp(oldWarehouse, 0,
                                   window_.listCount(L"listview_item") - 1)),
                 0);
  window_.clearControl(L"listview_item_2");
  for (size_t i = 0; i < service.consumableCount(); ++i) {
    const auto id = service.consumableItemId(i);
    window_.addList(L"listview_item_2",
                    std::to_wstring(id) + L"：" + consumableName(id), i);
  }
  if (service.consumableCount() == 0)
    window_.setText(L"item_input_4", L"");
  if (window_.listCount(L"listview_item_2") > 0)
    SendMessageW(window_.control(L"listview_item_2"), LB_SETCURSEL,
                 WPARAM(std::clamp(oldConsumable, 0,
                                   window_.listCount(L"listview_item_2") - 1)),
                 0);
  refreshWarehouseDetails();
}

void Win32Business::refreshWarehouseDetails() {
  loadWarehouseRecord();
  loadConsumable();
  loadWarehouseGlobals();
}

void Win32Business::loadWarehouseGlobals() {
  auto session = this->session();
  if (!session)
    return;
  const auto profileValue = profile();
  try {
    window_.setText(L"item_input_5",
                    session->u(profileValue.address("money", 0x004B077C), 4));
    window_.setText(
        L"item_input_6",
        session->u(profileValue.address("alignment", 0x004B0782), 1));
    window_.setText(
        L"item_input_7",
        session->u(profileValue.address("merit_pool", 0x00505F40), 4));
  } catch (...) {
  }
}

void Win32Business::loadWarehouseRecord() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_item");
  if (!session || row < 0)
    return;
  const size_t slot = size_t(window_.listData(L"listview_item", row));
  auto profileValue = profile();
  const auto record = WarehouseService(session, profileValue).readRecord(slot);
  window_.selectComboData(L"item_input_1", record.item);
  window_.setText(L"item_input_2", record.level);
  window_.setText(L"item_input_3", record.experience);
}

void Win32Business::loadConsumable() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_item_2");
  if (!session || row < 0)
    return;
  const size_t index = size_t(window_.listData(L"listview_item_2", row));
  const auto value = WarehouseService(session, profile()).readConsumable(index);
  window_.setText(L"item_input_4", value);
}

void Win32Business::saveWarehouse() {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  const int row = window_.listSelection(L"listview_item");
  auto profileValue = profile();
  const auto itemCount =
      std::min<uint32_t>(profileValue.limit("item_count", 255), 255);
  const auto equipmentCount = std::min<uint32_t>(
      profileValue.limit("equipment_count", itemCount), 255);
  WarehousePageEdit edit;
  WarehouseService service(session, profileValue);
  if (row >= 0) {
    const size_t slot = size_t(window_.listData(L"listview_item", row));
    const auto current = service.readRecord(slot);
    edit.index = slot;
    edit.record.item = uint8_t(window_.comboData(L"item_input_1", 0xff));
    if (window_.comboIndex(L"item_input_1") < 0) {
      // 非常规编号不在下拉中：保持原记录，不静默改成 0 号道具。
      edit.record = current;
    } else if (edit.record.item == 0xff) {
      // 与 Python 一致：选“空”时只清空物品编号，保留原等级/经验；
      // 原槽位已是无效编号时不改写。
      if (current.item >= itemCount)
        edit.record.item = current.item;
      edit.record.level = current.level;
      edit.record.experience = current.experience;
    } else if (edit.record.item < equipmentCount) {
      edit.record.level =
          uint8_t(window_.number(L"item_input_2", 255, "装备等级"));
      edit.record.experience =
          uint8_t(window_.number(L"item_input_3", 255, "装备经验"));
    } else if (edit.record.item == current.item) {
      // 允许原样保存已存在的非常规编号，但不允许新写入消耗品。
      edit.record.level = current.level;
      edit.record.experience = current.experience;
    } else {
      throw Error("消耗品不能放入装备仓库");
    }
    edit.writeRecord = edit.record.item != current.item ||
                       edit.record.level != current.level ||
                       edit.record.experience != current.experience;
  }
  const int consumable = window_.listSelection(L"listview_item_2");
  if (consumable >= 0) {
    const size_t index =
        size_t(window_.listData(L"listview_item_2", consumable));
    const auto value =
        uint8_t(window_.number(L"item_input_4", 0xff, "道具数量"));
    if (service.readConsumable(index) != value) {
      edit.writeConsumable = true;
      edit.consumableIndex = index;
      edit.consumableValue = value;
    }
  }
  edit.writeGlobals = true;
  edit.money = uint32_t(window_.number(L"item_input_5", UINT32_MAX, "金钱"));
  edit.alignment = uint8_t(window_.number(L"item_input_6", 255, "忠奸度"));
  edit.meritPool = uint32_t(window_.number(L"item_input_7", UINT32_MAX, "功勋池"));
  service.writePage(edit);
  refreshWarehouse();
  window_.setStatus(L"仓库已保存");
}

void Win32Business::warehouseBulk(int action) {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  WarehouseService service(session, profile());
  if (action == 1) {
    const auto level = uint8_t(std::min<uint64_t>(
        window_.number(L"item_input_2", 255, "宝物等级"), 9));
    const auto experience =
        uint8_t(window_.number(L"item_input_3", 255, "宝物经验"));
    const auto count = service.addAllTreasures(level, experience);
    window_.setStatus(
        count ? std::wstring(L"已写入 ") + std::to_wstring(count) + L" 件宝物"
              : std::wstring(L"仓库没有空位，未放入宝物"));
  } else if (action == 2) {
    if (service.consumableCount() == 0)
      throw Error("当前画像没有可用的消耗品映射");
    service.setAllConsumables(0xff);
    window_.setStatus(L"所有道具数量已设为 255");
  } else {
    if (service.consumableCount() == 0)
      throw Error("清空仓库需要可用的消耗品映射");
    service.clearWarehouse();
    service.clearConsumables();
    window_.setStatus(L"仓库和道具已清空");
  }
  refreshWarehouse();
}

void Win32Business::updateEffectLayout() {
  const bool extended = session() &&
                        profile().limit("effect_stride", 8) >= 16;
  const wchar_t *extendedOnly[] = {
      L"power_label_1_2", L"power_label_1_3", L"power_label_1_4",
      L"power_label_1_5", L"power_label_1_6", L"power_input_1_6",
      L"power_input_1_7", L"power_input_1_8", L"power_input_1_9",
      L"power_input_1_10", L"power_input_1_11", L"power_input_1_12"};
  for (const wchar_t *name : extendedOnly)
    window_.setVisible(name, extended);
  if (extended) {
    window_.setRect(L"power_1", 185, 15, 136, 20);
    window_.setText(L"power_1", L"天赋·角色1 / 值");
    window_.setRect(L"power_input_1_1", 185, 40, 96, 25);
    window_.setRect(L"power_input_1_2", 355, 40, 96, 25);
    window_.setRect(L"power_input_1_3", 525, 40, 96, 25);
    window_.setRect(L"power_input_1_4", 185, 80, 96, 25);
    window_.setRect(L"power_input_1_9", 355, 80, 96, 25);
    window_.setRect(L"power_input_1_11", 525, 80, 96, 25);
    window_.setRect(L"power_input_1_5", 285, 40, 36, 25);
    window_.setRect(L"power_input_1_6", 455, 40, 36, 25);
    window_.setRect(L"power_input_1_7", 625, 40, 36, 25);
    window_.setRect(L"power_input_1_8", 285, 80, 36, 25);
    window_.setRect(L"power_input_1_10", 455, 80, 36, 25);
    window_.setRect(L"power_input_1_12", 625, 80, 36, 25);
  } else {
    window_.setRect(L"power_1", 185, 15, 31, 20);
    window_.setText(L"power_1", L"天赋");
    window_.setRect(L"power_input_1_1", 185, 40, 136, 25);
    window_.setRect(L"power_input_1_2", 355, 40, 136, 25);
    window_.setRect(L"power_input_1_3", 525, 40, 136, 25);
    window_.setRect(L"power_input_1_4", 185, 80, 136, 25);
    window_.setRect(L"power_input_1_5", 355, 80, 136, 25);
  }
}

void Win32Business::refreshEffects() {
  auto session = this->session();
  if (!session)
    return;
  auto profileValue = profile();
  const auto effectCount = profileValue.limit("effect_count", 80);
  const auto count = std::min<uint32_t>(
      profileValue.limit("effect_record_count", effectCount), effectCount);
  const auto names = profileValue.address("effect_names", 0);
  const auto nameStride = profileValue.limit("effect_name_stride", 16);
  const auto nameSize = profileValue.limit("effect_name_size", 15);
  const int previous = window_.listSelection(L"listview_item_3");
  window_.clearControl(L"listview_item_3");
  for (uint32_t id = 0; id < count; ++id) {
    std::wstring name;
    if (names) {
      try {
        name = gameText(
            session,
            checkedAddress(names, uint64_t(id) * nameStride, nameSize),
            nameSize);
      } catch (...) {
      }
    }
    if (name.empty() || name == L"非法字符")
      name = L"特效" + std::to_wstring(id);
    window_.addList(L"listview_item_3",
                    std::to_wstring(id) + L"：" + name, id);
  }
  if (window_.listCount(L"listview_item_3") > 0)
    SendMessageW(window_.control(L"listview_item_3"), LB_SETCURSEL,
                 WPARAM(std::clamp(previous, 0,
                                   window_.listCount(L"listview_item_3") - 1)),
                 0);
  updateEffectLayout();
  loadEffect();
}

void Win32Business::loadEffect() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_item_3");
  if (!session || row < 0)
    return;
  const auto id = size_t(window_.listData(L"listview_item_3", row));
  const auto record = EffectService(session, profile()).read(id);
  if (profile().limit("effect_stride", 8) >= 16) {
    const wchar_t *characters[] = {L"power_input_1_1", L"power_input_1_2",
                                   L"power_input_1_3", L"power_input_1_4"};
    const wchar_t *values[] = {L"power_input_1_5", L"power_input_1_6",
                               L"power_input_1_7", L"power_input_1_8"};
    for (size_t i = 0; i < 4; ++i) {
      window_.selectComboData(characters[i], record.characters[i]);
      window_.setText(values[i], record.characterValues[i]);
    }
    window_.selectComboData(L"power_input_1_9", record.jobs[0]);
    window_.selectComboData(L"power_input_1_11", record.jobs[1]);
    window_.setText(L"power_input_1_10", record.jobValues[0]);
    window_.setText(L"power_input_1_12", record.jobValues[1]);
  } else {
    window_.selectComboData(L"power_input_1_1", record.characters[0]);
    window_.selectComboData(L"power_input_1_2", record.characters[1]);
    window_.selectComboData(L"power_input_1_3", record.characters[2]);
    window_.selectComboData(L"power_input_1_4", record.jobs[0]);
    window_.setText(L"power_input_1_5", record.jobValues[0]);
  }
  auto profileValue = profile();
  const auto personCount = profileValue.limit("person_count", 1024);
  const auto exclusive = ExclusiveEffectService(session, profileValue).read(id);
  const wchar_t *persons[] = {L"power_input_2_1", L"power_input_2_4"};
  const wchar_t *personItems[] = {L"power_input_2_2", L"power_input_2_5"};
  const wchar_t *personValues[] = {L"power_input_2_3", L"power_input_2_6"};
  for (size_t i = 0; i < 2; ++i) {
    window_.selectComboData(persons[i], exclusive.personValues[i]
                                             ? exclusive.persons[i]
                                             : personCount);
    window_.selectComboData(personItems[i], exclusive.personValues[i]
                                                ? exclusive.personItems[i]
                                                : 0xff);
    window_.setText(personValues[i], exclusive.personValues[i]);
  }
  const wchar_t *setItems[2][3] = {
      {L"power_input_3_1", L"power_input_3_2", L"power_input_3_3"},
      {L"power_input_3_5", L"power_input_3_6", L"power_input_3_7"}};
  const wchar_t *setValues[] = {L"power_input_3_4", L"power_input_3_8"};
  for (size_t i = 0; i < 2; ++i) {
    for (size_t j = 0; j < 3; ++j)
      window_.selectComboData(
          setItems[i][j],
          exclusive.setValues[i] ? exclusive.setItems[i][j] : 0xff);
    window_.setText(setValues[i], exclusive.setValues[i]);
  }
}

void Win32Business::saveEffect() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_item_3");
  if (!session || row < 0)
    throw Error("未选择天赋记录");
  const auto id = size_t(window_.listData(L"listview_item_3", row));
  auto profileValue = profile();
  const bool extended = profileValue.limit("effect_stride", 8) >= 16;
  // 以内存原值为底稿：未命中的组合框保持原编号，避免静默写成 0/255。
  EffectRecord record = EffectService(session, profileValue).read(id);
  const auto comboOrKeep16 = [&](const wchar_t *name, uint16_t current) {
    return window_.comboIndex(name) < 0
               ? current
               : uint16_t(window_.comboData(name, current));
  };
  const auto comboOrKeep8 = [&](const wchar_t *name, uint8_t current) {
    return window_.comboIndex(name) < 0
               ? current
               : uint8_t(window_.comboData(name, current));
  };
  if (extended) {
    const wchar_t *characters[] = {L"power_input_1_1", L"power_input_1_2",
                                   L"power_input_1_3", L"power_input_1_4"};
    const wchar_t *values[] = {L"power_input_1_5", L"power_input_1_6",
                               L"power_input_1_7", L"power_input_1_8"};
    for (size_t i = 0; i < 4; ++i) {
      record.characters[i] = comboOrKeep16(characters[i], record.characters[i]);
      record.characterValues[i] =
          uint8_t(window_.number(values[i], 0xff, "天赋值"));
    }
    record.jobs[0] = comboOrKeep8(L"power_input_1_9", record.jobs[0]);
    record.jobs[1] = comboOrKeep8(L"power_input_1_11", record.jobs[1]);
    record.jobValues[0] =
        uint8_t(window_.number(L"power_input_1_10", 0xff, "兵种天赋值"));
    record.jobValues[1] =
        uint8_t(window_.number(L"power_input_1_12", 0xff, "兵种天赋值"));
  } else {
    record.characters[0] =
        comboOrKeep16(L"power_input_1_1", record.characters[0]);
    record.characters[1] =
        comboOrKeep16(L"power_input_1_2", record.characters[1]);
    record.characters[2] =
        comboOrKeep16(L"power_input_1_3", record.characters[2]);
    record.jobs[0] = comboOrKeep8(L"power_input_1_4", record.jobs[0]);
    record.jobValues[0] =
        uint8_t(window_.number(L"power_input_1_5", 0xff, "天赋值"));
  }
  ExclusiveEffectRecord exclusive =
      ExclusiveEffectService(session, profileValue).read(id);
  const wchar_t *persons[] = {L"power_input_2_1", L"power_input_2_4"};
  const wchar_t *personItems[] = {L"power_input_2_2", L"power_input_2_5"};
  const wchar_t *personValues[] = {L"power_input_2_3", L"power_input_2_6"};
  for (size_t i = 0; i < 2; ++i) {
    exclusive.personValues[i] =
        uint8_t(window_.number(personValues[i], 0xff, "专属特效值"));
    if (!exclusive.personValues[i]) {
      exclusive.persons[i] = 0;
      exclusive.personItems[i] = 0;
    } else {
      exclusive.persons[i] =
          comboOrKeep16(persons[i], exclusive.persons[i]);
      exclusive.personItems[i] =
          comboOrKeep8(personItems[i], exclusive.personItems[i]);
    }
  }
  const wchar_t *setItems[2][3] = {
      {L"power_input_3_1", L"power_input_3_2", L"power_input_3_3"},
      {L"power_input_3_5", L"power_input_3_6", L"power_input_3_7"}};
  const wchar_t *setValues[] = {L"power_input_3_4", L"power_input_3_8"};
  for (size_t i = 0; i < 2; ++i) {
    exclusive.setValues[i] =
        uint8_t(window_.number(setValues[i], 0xff, "套装特效值"));
    if (!exclusive.setValues[i]) {
      exclusive.setItems[i].fill(0);
    } else {
      for (size_t j = 0; j < 3; ++j)
        exclusive.setItems[i][j] =
            comboOrKeep8(setItems[i][j], exclusive.setItems[i][j]);
    }
  }
  // Python commits the effect row and the exclusive/set row in one guarded
  // transaction so a failure cannot leave half of the page written.
  std::vector<CompareWriteEntry> entries;
  entries.push_back(EffectService(session, profileValue).entry(id, record));
  entries.push_back(
      ExclusiveEffectService(session, profileValue).entry(id, exclusive));
  session->guardedCompareExchangeTransaction(entries);
  loadEffect();
  window_.setStatus(L"天赋、专属和套装已保存");
}


void Win32Business::refreshVariables(int kindFilter) {
  auto session = this->session();
  if (!session)
    return;
  VariableService service(session, profile());
  const wchar_t *lists[] = {L"listview_var_1", L"listview_var_2",
                            L"listview_var_3"};
  const wchar_t *starts[] = {L"var_input_1", L"var_input_2", L"var_input_3"};
  for (int kind = 0; kind < 3; ++kind) {
    if (kindFilter >= 0 && kind != kindFilter)
      continue;
    const auto kindValue = VariableKind(kind);
    const auto maximum = service.browseCount(kindValue);
    const auto start = size_t(window_.number(
        starts[kind], maximum ? uint32_t(maximum - 1) : 0, "变量起始索引"));
    const auto cells = service.readPage(
        kindValue, start, std::min<size_t>(100, maximum - start));
    window_.clearControl(lists[kind]);
    const auto profileValue = profile();
    const auto layout = kind == 0
                            ? profileValue.boolVariables
                            : (kind == 1 ? profileValue.intVariables
                                         : profileValue.ptrVariables);
    for (const auto &cell : cells) {
      std::wstring value;
      if (kind == 0)
        value = cell.value ? L"True" : L"False";
      else if (kind == 1)
        value = std::to_wstring(int32_t(cell.value));
      else
        value = std::to_wstring(cell.value);
      std::wstring address = hex6(cell.address);
      if (kind == 0 && layout.storage == VariableStorage::Bitset) {
        try {
          const auto actual = session->actual(cell.address);
          const auto bit = layout.msb0 ? 7 - (cell.index % 8) : cell.index % 8;
          address = hex6(actual) + L"." + std::to_wstring(bit);
        } catch (...) {
        }
      }
      window_.addRow(lists[kind], {std::to_wstring(cell.index), value, address},
                     cell.index);
    }
    if (!cells.empty()) {
      const HWND list = window_.control(lists[kind]);
      ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED,
                            LVIS_SELECTED | LVIS_FOCUSED);
    }
  }
}

void Win32Business::saveVariable(int kind) {
  auto session = this->session();
  if (!session || kind < 0 || kind >= 3)
    throw Error("尚未附加游戏");
  const wchar_t *lists[] = {L"listview_var_1", L"listview_var_2",
                            L"listview_var_3"};
  const int row = window_.listSelection(lists[kind]);
  if (row < 0)
    throw Error("未选择变量");
  const size_t index = size_t(window_.listData(lists[kind], row));
  std::wstring text = window_.tableCellText(lists[kind], row, 1);
  const auto begin = text.find_first_not_of(L" \t\r\n");
  const auto end = text.find_last_not_of(L" \t\r\n");
  text = begin == std::wstring::npos ? L"" : text.substr(begin, end - begin + 1);
  VariableService service(session, profile());
  if (kind == 0) {
    std::wstring lowered = text;
    for (auto &ch : lowered)
      ch = wchar_t(towlower(ch));
    if (lowered != L"true" && lowered != L"1" && lowered != L"false" &&
        lowered != L"0")
      throw Error("布尔值仅接受 True/False/1/0");
    service.writeBool(index, lowered == L"true" || lowered == L"1");
  } else if (kind == 1) {
    if (text.empty())
      throw Error("整数变量不能为空");
    size_t used = 0;
    int64_t parsed = 0;
    try {
      parsed = std::stoll(text, &used, 0);
    } catch (...) {
      throw Error("整数变量数值无效");
    }
    if (used != text.size())
      throw Error("整数变量数值无效");
    if (parsed < INT32_MIN || parsed > INT32_MAX)
      throw Error("整数变量数值越界");
    service.writeInt(index, int32_t(parsed));
  } else {
    if (text.empty())
      throw Error("指针变量不能为空");
    size_t used = 0;
    uint64_t parsed = 0;
    try {
      parsed = std::stoull(text, &used, 0);
    } catch (...) {
      throw Error("指针变量数值无效");
    }
    if (used != text.size() || parsed > UINT32_MAX)
      throw Error("指针变量数值越界");
    service.writePointer(index, uint32_t(parsed));
  }
  refreshVariables();
  window_.setStatus(L"变量已保存");
}

void Win32Business::saveBooleanPage() {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  VariableService service(session, profile());
  const HWND list = window_.control(L"listview_var_1");
  const int count = int(SendMessageW(list, LVM_GETITEMCOUNT, 0, 0));
  const auto writable = service.writableCount(VariableKind::Boolean);
  std::vector<std::pair<size_t, bool>> changes;
  for (int row = 0; row < count; ++row) {
    const std::wstring value = window_.tableCellText(L"listview_var_1", row, 1);
    const bool on = value == L"True" || value == L"true" || value == L"1";
    const size_t index = size_t(window_.listData(L"listview_var_1", row));
    const bool current = service.readBool(index);
    if (index >= writable) {
      // Read-only tail rows (6.6 1536..2047) may share a page with editable
      // rows; unchanged rows are skipped, edited rows are rejected.
      if (current != on)
        throw Error("布尔编号 " + std::to_string(index) +
                    " 只读：仅允许保存 0.." +
                    std::to_string(writable ? writable - 1 : 0));
      continue;
    }
    if (current != on)
      changes.emplace_back(index, on);
  }
  service.writeBools(changes);
  refreshVariables();
  window_.setStatus(L"已保存 " + std::to_wstring(changes.size()) +
                    L" 项布尔变量");
}

void Win32Business::exportBooleanArchive() {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  VariableService service(session, profile());
  const auto count = service.writableCount(VariableKind::Boolean);
  if (!count)
    throw Error("当前画像没有可写的布尔变量域");
  std::vector<bool> values;
  values.reserve(count);
  for (size_t index = 0; index < count; ++index)
    values.push_back(service.readBool(index));
  const auto archive = encodeBooleanArchive(values, count);
  wchar_t path[MAX_PATH] = {};
  wcscpy_s(path, L"布尔变量.cczbool");
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window_.handle();
  dialog.lpstrFile = path;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrFilter = L"布尔归档\0*.cczbool\0所有文件\0*.*\0\0";
  dialog.nFilterIndex = 1;
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
  if (!GetSaveFileNameW(&dialog))
    return;
  writeFile(path, archive);
  window_.setStatus(L"已全量导出 " + std::to_wstring(count) + L" 项布尔变量");
}

void Win32Business::importBooleanArchive() {
  auto session = this->session();
  if (!session)
    throw Error("尚未附加游戏");
  VariableService service(session, profile());
  const auto count = service.writableCount(VariableKind::Boolean);
  if (!count)
    throw Error("当前画像没有可写的布尔变量域");
  wchar_t path[MAX_PATH] = {};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window_.handle();
  dialog.lpstrFile = path;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrFilter = L"布尔归档\0*.cczbool\0所有文件\0*.*\0\0";
  dialog.nFilterIndex = 1;
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (!GetOpenFileNameW(&dialog))
    return;
  const auto values = decodeBooleanArchive(readFile(path), count);
  std::vector<std::pair<size_t, bool>> changed;
  for (size_t index = 0; index < count && index < values.size(); ++index)
    if (service.readBool(index) != values[index])
      changed.emplace_back(index, values[index]);
  service.writeBools(changed);
  refreshVariables();
  window_.setStatus(L"已全量导入，实际修改 " +
                    std::to_wstring(changed.size()) + L" 项");
}

namespace {
constexpr int kMenuSaveRow = 1;
constexpr int kMenuSavePage = 2;
constexpr int kMenuExport = 3;
constexpr int kMenuImport = 4;
}  // namespace

void Win32Business::showBooleanMenu(HWND source, POINT point) {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kMenuSaveRow, L"保存选中行");
  AppendMenuW(menu, MF_STRING, kMenuSavePage, L"保存本页全部修改");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kMenuExport, L"全量导出…");
  AppendMenuW(menu, MF_STRING, kMenuImport, L"全量导入并保存…");
  HWND owner = GetAncestor(source, GA_ROOT);
  if (!owner)
    owner = source;
  if (owner)
    SetForegroundWindow(owner);
  const int command = int(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, point.x, point.y, 0,
      owner, nullptr));
  DestroyMenu(menu);
  if (owner)
    PostMessageW(owner, WM_NULL, 0, 0);
  if (command == kMenuSaveRow)
    saveVariable(0);
  else if (command == kMenuSavePage)
    saveBooleanPage();
  else if (command == kMenuExport)
    exportBooleanArchive();
  else if (command == kMenuImport)
    importBooleanArchive();
}

void Win32Business::refreshFatal() {
  auto session = this->session();
  if (!session)
    return;
  auto profileValue = profile();
  const auto count = profileValue.limit("fatal_count", 80);
  const auto names = profileValue.address("fatal_names", 0);
  Bytes dataFile;
  if (profileValue.version == EngineVersion::V66) {
    try {
      const auto path = parentPath(session->imagePath) + L"\\Data.e5";
      dataFile = readFile(path);
      constexpr size_t offset = 59540;
      if (dataFile.size() < offset + size_t(count) * 16)
        dataFile.clear();
    } catch (...) {
      dataFile.clear();
    }
  }
  const int previous = window_.listSelection(L"listview_mk");
  window_.clearControl(L"listview_mk");
  const size_t nameWidth = profileValue.version == EngineVersion::V66 ? 11 : 15;
  for (uint32_t id = 0; id < count; ++id) {
    std::wstring name;
    if (!dataFile.empty()) {
      name = legacyTableText(dataFile, 59540 + size_t(id) * 16, nameWidth);
    } else if (names) {
      try {
        name = gameText(
            session, checkedAddress(names, uint64_t(id) * 16, nameWidth),
            nameWidth);
      } catch (...) {
      }
    }
    if (name.empty() || name == L"非法字符")
      name = L"必杀" + std::to_wstring(id);
    window_.addList(L"listview_mk",
                    std::to_wstring(id) + L"：" + name, id);
  }
  if (window_.listCount(L"listview_mk") > 0)
    SendMessageW(window_.control(L"listview_mk"), LB_SETCURSEL,
                 WPARAM(std::clamp(previous, 0,
                                   window_.listCount(L"listview_mk") - 1)),
                 0);
  loadFatal();
}

void Win32Business::loadFatal() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_mk");
  if (!session || row < 0)
    return;
  const auto id = size_t(window_.listData(L"listview_mk", row));
  const auto record = FatalService(session, profile()).read(id);
  const wchar_t *persons[] = {L"mk_input_1_1", L"mk_input_1_3",
                              L"mk_input_1_5", L"mk_input_1_7",
                              L"mk_input_1_9"};
  const wchar_t *levels[] = {L"mk_input_1_2", L"mk_input_1_4",
                             L"mk_input_1_6", L"mk_input_1_8",
                             L"mk_input_1_10"};
  const auto personCount = profile().limit("person_count", 1024);
  fatalRaw_ = record.persons;
  for (size_t i = 0; i < 5; ++i) {
    const auto raw = record.persons[i];
    const auto shown = raw < personCount ? raw : uint16_t(personCount);
    fatalShown_[i] = uint16_t(shown);
    if (!window_.selectComboData(persons[i], shown))
      window_.setComboIndex(persons[i], -1);
    window_.setText(levels[i], record.levels[i]);
  }
  fatalLoaded_ = true;
  window_.setText(L"mk_input_1_11", record.value);
}

void Win32Business::saveFatal() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_mk");
  if (!session || row < 0)
    throw Error("未选择必杀记录");
  const auto id = size_t(window_.listData(L"listview_mk", row));
  FatalRecord record{};
  const wchar_t *persons[] = {L"mk_input_1_1", L"mk_input_1_3",
                              L"mk_input_1_5", L"mk_input_1_7",
                              L"mk_input_1_9"};
  const wchar_t *levels[] = {L"mk_input_1_2", L"mk_input_1_4",
                             L"mk_input_1_6", L"mk_input_1_8",
                             L"mk_input_1_10"};
  const auto personCount = profile().limit("person_count", 1024);
  for (size_t i = 0; i < 5; ++i) {
    const auto selected = window_.comboData(persons[i], 0xffff);
    uint16_t value = 0;
    const auto raw = fatalLoaded_ ? fatalRaw_[i] : uint16_t(selected);
    const auto shown = fatalLoaded_ ? fatalShown_[i] : uint16_t(selected);
    if (!resolveFatalPerson(raw, shown, uint16_t(selected),
                            uint16_t(personCount), value))
      throw Error("必杀人物选择无效");
    record.persons[i] = value;
    record.levels[i] = uint8_t(window_.number(levels[i], 0xff, "必杀领悟等级"));
  }
  record.value = uint8_t(window_.number(L"mk_input_1_11", 0xff, "必杀效果值"));
  FatalService(session, profile()).write(id, record);
  loadFatal();
  window_.setStatus(L"必杀记录已保存");
}

void Win32Business::refreshCurrentPage(int page) {
  switch (page) {
  case 1: refreshPeople(); break;
  case 2: refreshBattle(true); break;
  case 3: refreshWarehouse(); break;
  case 4: refreshEffects(); break;
  case 5: refreshVariables(); break;
  case 6: refreshDiy(); break;
  case 7: refreshFatal(); break;
  default: break;
  }
}


void Win32Business::loadDiy() {
  auto &diy = window_.diy();
  if (window_.diyPath().empty()) {
    window_.clearControl(L"diy_input_4");
    window_.clearControl(L"listview_diy");
    return;
  }
  diy.load(window_.diyPath());
  window_.clearControl(L"diy_input_4");
  const auto sections = diy.sectionNames();
  for (const auto &section : sections)
    window_.addCombo(L"diy_input_4", fromUtf8(section), 0);
  if (!sections.empty()) {
    window_.setComboIndex(L"diy_input_4", 0);
    window_.diySection() = 0;
  }
  refreshDiy();
}

void Win32Business::refreshDiy() {
  auto session = this->session();
  auto &diy = window_.diy();
  if (!session || window_.diyPath().empty() || diy.sectionCount() == 0) {
    window_.clearControl(L"listview_diy");
    return;
  }
  window_.diyVisible() =
      diy.expand(window_.diySection(), window_.diyOffset(), 1000);
  window_.clearControl(L"listview_diy");
  const auto profile = this->profile();
  for (auto &item : window_.diyVisible()) {
    std::wstring explanation;
    uint32_t value = 0;
    Bytes raw;
    try {
      raw = session->read(item.address, item.width);
      value = uint32_t(number(raw, 0, item.width));
      if (item.kind == "战场编号") {
        const auto total = profile.limit("battle_ours", 20) +
                           profile.limit("battle_friends", 40) +
                           profile.limit("battle_enemies", 190);
        if (value < total) {
          const auto unit = BattleService(session, profile).read(size_t(value));
          explanation = unit.dataId == 0xffff
                            ? L"空"
                            : personName(unit.dataId);
        } else {
          explanation = L"无效编号";
        }
      } else if (item.kind == "Data编号") {
        explanation = value < profile.limit("person_count", 1024)
                          ? personName(uint16_t(value))
                          : L"无效编号";
      } else if (item.kind == "宝物") {
        explanation = value < profile.limit("item_count", 255)
                          ? nativeItemName(uint16_t(value))
                          : L"无效编号";
      }
    } catch (const std::exception &error) {
      explanation = L"不可读：" + fromUtf8(error.what());
    }
    window_.addRow(L"listview_diy",
                   {fromUtf8(item.label), std::to_wstring(value), explanation,
                    hexAddress(item.address), std::to_wstring(item.width),
                    fromUtf8(item.explanation)},
                   item.address);
    // Keep the raw bytes on the model so saveDiyValue can compare-exchange the
    // exact cell that was displayed (Python stores the same snapshot).
    item.raw = std::move(raw);
  }
}

void Win32Business::saveDiyValue() {
  auto session = this->session();
  const int row = window_.listSelection(L"listview_diy");
  if (!session || row < 0)
    throw Error("未选择自定义变量");
  const auto &items = window_.diyVisible();
  if (size_t(row) >= items.size())
    throw Error("自定义行号越界");
  const auto &item = items[size_t(row)];
  std::wstring text = window_.tableCellText(L"listview_diy", row, 1);
  const auto begin = text.find_first_not_of(L" \t\r\n");
  const auto end = text.find_last_not_of(L" \t\r\n");
  if (begin == std::wstring::npos)
    throw Error("自定义值不能为空");
  text = text.substr(begin, end - begin + 1);
  const uint64_t maximum =
      item.width == 4 ? UINT32_MAX
                      : (uint64_t(1) << (item.width * 8)) - 1;
  uint64_t value = 0;
  size_t used = 0;
  try {
    value = std::stoull(text, &used, 0);
    if (used != text.size())
      throw Error("自定义值无效");
    if (value > maximum)
      throw Error("自定义值越界");
  } catch (const Error &) {
    throw;
  } catch (...) {
    throw Error("自定义值无效");
  }
  if (item.raw.size() != item.width)
    throw Error("自定义读取快照不存在，请刷新");
  Bytes replacement(item.width);
  putNumber(replacement, 0, item.width, value);
  if (replacement != item.raw)
    session->guardedCompareExchangeTransaction(
        {{item.address, item.raw, replacement, false, false}});
  window_.setStatus(L"自定义变量已写入");
  refreshDiy();
}

void Win32Business::openDiy() {
  wchar_t path[MAX_PATH] = {};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window_.handle();
  dialog.lpstrFile = path;
  dialog.nMaxFile = MAX_PATH;
  dialog.lpstrFilter = L"CSV 文件\0*.csv\0所有文件\0*.*\0\0";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
  if (!GetOpenFileNameW(&dialog))
    return;
  window_.diyPath() = path;
  loadDiy();
  window_.setStatus(L"已打开 " + std::wstring(path));
}

void Win32Business::saveDiy() {
  if (window_.diyPath().empty())
    throw Error("尚未加载 DIY.csv");
  window_.diy().save(window_.diyPath());
  window_.setStatus(L"DIY.csv 已保存");
}

void Win32Business::advanceDiyWindow() {
  if (window_.diyVisible().size() < 1000)
    return;
  const auto next = window_.diyOffset() + window_.diyVisible().size();
  if (window_.diy().expand(window_.diySection(), next, 1).empty())
    return;
  window_.diyOffset() = next;
  refreshDiy();
}

}  // namespace banshou
